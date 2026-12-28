/* Surround Test - motor de audio. Ver audio.h.
 *
 * Fuentes de las firmas y constantes (ver app/README.md, seccion Referencias):
 *  - sceAudioOutInit/Open/Output/Close: ps5-payload-dev/SDL, src/audio/ps5/SDL_ps5audio.h
 *  - SetVolume, GetPortState, formatos 8CH y orden de canales: shadPS4
 *    src/core/libraries/audio/audioout.{h,cpp} y fpPS4 ps4_libsceaudioout.pas
 *  - sceUserServiceGetForegroundUser: ps5-payload-dev/websrv src/ps5/hbldr.c
 * Todas estan en los stubs del SDK (sce_stubs/libSceAudioOut.c, libSceUserService.c).
 */

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <SDL2/SDL_stdinc.h>   /* SDL_sinf: el SDK no trae libm separada */

#include "audio.h"
#include "decode.h"
#include "online.h"

/* ------------------------------------------------------------------ sce */

int32_t sceAudioOutInit(void);
int32_t sceAudioOutOpen(int32_t userId, int32_t type, int32_t index,
                        uint32_t len, uint32_t freq, uint32_t param);
int32_t sceAudioOutOutput(int32_t handle, const void *p);
int32_t sceAudioOutClose(int32_t handle);
int32_t sceAudioOutSetVolume(int32_t handle, int32_t flag, int32_t *vol);
int32_t sceAudioOutGetPortState(int32_t handle, void *state);
/* Varios puertos en una sola llamada, sincronizados (shadPS4 audioout.h:
 * OrbisAudioOutOutputParam { s32 handle; void *ptr; }). */
typedef struct { int32_t handle; const void *ptr; } ao_output_param_t;
int32_t sceAudioOutOutputs(ao_output_param_t *param, uint32_t num);

int sceUserServiceGetForegroundUser(uint32_t *user_id);

#define USER_ID_SYSTEM      0xFF        /* SCE_USER_SERVICE_USER_ID_SYSTEM */
#define PORT_TYPE_MAIN      0
#define PORT_TYPE_PADSPK    4           /* shadPS4 OrbisAudioOutPort::PadSpk */
#define FMT_S16_MONO        0           /* shadPS4 OrbisAudioOutParamFormat::S16Mono */
#define VOL_0DB             32768       /* SCE_AUDIO_VOLUME_0DB: mas alto = INVALID_VOLUME */
#define AO_ERR_ALREADY_INIT ((int32_t)0x8026000E)

/* SceAudioOutPortState: u16 output; u8 channel; u8 rsv; s16 volume;
 * u16 rerouteCounter; u64 flag; u64 rsv[2] = 32 bytes (shadPS4 audioout.h).
 * Se reserva el doble por si el firmware escribe una variante mas larga. */
typedef struct {
    uint16_t output;
    uint8_t  channel;
    uint8_t  reserved8;
    int16_t  volume;
    uint16_t reroute_counter;
    uint64_t flag;
    uint64_t reserved64[2];
} port_state_t;

/* ------------------------------------------------------------------ log */

static pthread_mutex_t g_log_mx = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_log;

int lg_open(const char *path) {
    pthread_mutex_lock(&g_log_mx);
    if (!g_log) g_log = fopen(path, "a");
    int ok = g_log != NULL;
    pthread_mutex_unlock(&g_log_mx);
    return ok ? 0 : -1;
}

/* Milisegundos desde el primer mensaje: cada linea del log lleva su hora. */
static long lg_clock_ms(void) {
    static struct timespec t0;
    static int started;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    if (!started) { t0 = t; started = 1; }
    return (long)(t.tv_sec - t0.tv_sec) * 1000 + (long)(t.tv_nsec - t0.tv_nsec) / 1000000;
}

/* Solo al archivo. Nada de stdout/stderr/printf: el libc.prx de la
 * plantilla (docs/RUNTIME_SHIM.md) es un shim que no exporta __stdoutp ni
 * __stderrp, y la primera linea escrita con printf hacia caer la app
 * (crash.txt de la 0.2: SIGSEGV en el arranque, log vacio). Se arma la
 * linea con vsnprintf y se escribe con fputs + fflush, como OliSe Player. */
void lg(const char *fmt, ...) {
    char line[1024];
    long ms = lg_clock_ms();
    int n = snprintf(line, sizeof line, "[%6ld.%03ld] ", ms / 1000, ms % 1000);
    if (n < 0) n = 0;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
    va_end(ap);
    size_t len = strlen(line);
    line[len] = '\n';
    line[len + 1] = '\0';
    pthread_mutex_lock(&g_log_mx);
    if (g_log) {
        fputs(line, g_log);
        fflush(g_log);
    }
    pthread_mutex_unlock(&g_log_mx);
}

/* --------------------------------------------------------------- nombres */

const char *au_logical_name(int lg_) {
    static const char *n[AU_NCH] = {
        "Frontal izq", "Frontal der", "Centro", "Subwoofer (LFE)",
        "Surround izq", "Surround der", "Trasero izq", "Trasero der",
    };
    return (lg_ >= 0 && lg_ < AU_NCH) ? n[lg_] : "?";
}

/* Orden de canales por formato, segun los dos emuladores (no hay documentacion
 * publica de Sony): S16_8CH es L R C LFE LS RS LE RE (shadPS4 audioout.h,
 * flags de volumen); S16_8CH_STD intercambia los pares 4-5 y 6-7 (shadPS4
 * audioout.cpp, fpPS4 STD_SL=6 STD_SR=7 STD_BL=4 STD_BR=5). Se confirma a
 * oido con la prueba de parlantes. */
const char *au_phys_name(int fmt, int idx) {
    static const char *n8[AU_NCH] = {
        "L  frontal izq", "R  frontal der", "C  centro", "LFE subwoofer",
        "LS surround izq", "RS surround der", "LE extendido izq", "RE extendido der",
    };
    static const char *nstd[AU_NCH] = {
        "FL frontal izq", "FR frontal der", "C  centro", "LFE subwoofer",
        "BL trasero izq", "BR trasero der", "SL lateral izq", "SR lateral der",
    };
    static const char *n2[2] = { "L  izquierdo", "R  derecho" };
    if (idx < 0 || idx >= AU_NCH) return "?";
    if (au_fmt_nch(fmt) == 2) return idx < 2 ? n2[idx] : "-";
    if (au_fmt_is_std(fmt)) return nstd[idx];
    return n8[idx];
}

int au_fmt_valid(int fmt) {
    return fmt == AU_FMT_S16_STEREO || fmt == AU_FMT_S16_8CH || fmt == AU_FMT_S16_8CH_STD ||
           fmt == AU_FMT_FLOAT_STEREO || fmt == AU_FMT_FLOAT_8CH || fmt == AU_FMT_FLOAT_8CH_STD;
}
int au_fmt_nch(int fmt)      { return (fmt == AU_FMT_S16_STEREO || fmt == AU_FMT_FLOAT_STEREO) ? 2 : 8; }
int au_fmt_is_float(int fmt) { return fmt == AU_FMT_FLOAT_STEREO || fmt == AU_FMT_FLOAT_8CH || fmt == AU_FMT_FLOAT_8CH_STD; }
int au_fmt_is_std(int fmt)   { return fmt == AU_FMT_S16_8CH_STD || fmt == AU_FMT_FLOAT_8CH_STD; }

const char *au_fmt_name(int fmt) {
    switch (fmt) {
        case AU_FMT_S16_STEREO:    return "S16 estéreo (param 1)";
        case AU_FMT_S16_8CH:       return "S16 8 canales (param 2)";
        case AU_FMT_S16_8CH_STD:   return "S16 8 canales STD (param 6)";
        case AU_FMT_FLOAT_STEREO:  return "Float estéreo (param 4)";
        case AU_FMT_FLOAT_8CH:     return "Float 8 canales (param 5)";
        case AU_FMT_FLOAT_8CH_STD: return "Float 8 canales STD (param 7)";
    }
    return "?";
}

const char *au_mix_name(int m) {
    switch (m) {
        case MIX_ORIGINAL: return "Original (canales del archivo)";
        case MIX_MATRIX:   return "Upmix matriz (envolvente)";
        case MIX_ALL:      return "Todos los parlantes";
    }
    return "?";
}

const char *au_signal_name(int s) {
    switch (s) {
        case SIG_TONE_440: return "Tono 440 Hz";
        case SIG_TONE_60:  return "Tono 60 Hz (para el subwoofer)";
        case SIG_PINK:     return "Ruido rosa";
        case SIG_TONE_120: return "Tono 120 Hz (graves para parlantes chicos)";
    }
    return "?";
}

const char *au_pad_name(int m) {
    switch (m) {
        case PAD_OFF:      return "Apagado";
        case PAD_MIX:      return "Mezcla mono (toda la música)";
        case PAD_CENTER:   return "Canal central";
        case PAD_SURROUND: return "Surround (izq + der)";
    }
    return "?";
}

const char *au_user_name(int u) {
    return u == USER_FOREGROUND ? "Usuario en primer plano" : "Sistema (0xFF)";
}

/* --------------------------------------------------------------- config */

void au_default_map(int fmt, int map[AU_NCH]) {
    static const int id[AU_NCH]  = { 0, 1, 2, 3, 4, 5, 6, 7 };
    /* STD: SL->6 SR->7 BL->4 BR->5 */
    static const int std[AU_NCH] = { 0, 1, 2, 3, 6, 7, 4, 5 };
    memcpy(map, au_fmt_is_std(fmt) ? std : id, sizeof id);
}

void au_default_cfg(au_cfg_t *c) {
    memset(c, 0, sizeof *c);
    c->fmt = AU_FMT_S16_8CH;     /* el que ya abrio en consola (HALLAZGOS.md) */
    c->user_mode = USER_SYSTEM;  /* lo que usa SDL_ps5audio.c */
    au_default_map(AU_FMT_S16_8CH, c->map8);
    au_default_map(AU_FMT_S16_8CH_STD, c->mapstd);
    static const float g[AU_NCH] = { 1.0f, 1.0f, 0.7f, 0.8f, 0.9f, 0.9f, 0.9f, 0.9f };
    memcpy(c->gain, g, sizeof g);
    c->master = 0.8f;
    c->mix_mode = MIX_MATRIX;
    c->rear_ms = 15;
    c->tone_phys = -1;
    c->tone_auto = 0;
    c->signal = SIG_TONE_440;
    c->pad_mode = PAD_OFF;
    c->pad_gain = 1.0f;
}

const int *au_map_for(const au_cfg_t *c, int fmt) {
    return au_fmt_is_std(fmt) ? c->mapstd : c->map8;
}

/* --------------------------------------------------------------- estado */

static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_t   g_thr;
static int         g_running;
static volatile int g_quit;

static au_cfg_t    g_cfg;
static au_status_t g_st;

/* comandos de la interfaz (bajo g_mx) */
static int  g_req_reopen;
static int  g_req_play = -1;
static int  g_req_next;
static int  g_req_stop;
static int  g_req_online;

static char (*g_tracks)[AU_PATH_MAX];
static int  g_ntracks;
static unsigned g_tracks_gen;      /* cambia con cada au_set_tracks */

void au_get_cfg(au_cfg_t *c)        { pthread_mutex_lock(&g_mx); *c = g_cfg; pthread_mutex_unlock(&g_mx); }
void au_set_cfg(const au_cfg_t *c)  { pthread_mutex_lock(&g_mx); g_cfg = *c; pthread_mutex_unlock(&g_mx); }
void au_play_online(void)           { pthread_mutex_lock(&g_mx); g_req_online = 1; g_req_play = -1; g_req_stop = 0; pthread_mutex_unlock(&g_mx); }

void au_get_status(au_status_t *s) {
    pthread_mutex_lock(&g_mx);
    *s = g_st;
    pthread_mutex_unlock(&g_mx);
    if (!s->online) return;
    st_status_t o;              /* lo que suena lo sabe el otro hilo */
    st_get(&o);
    s->playing = o.state == ST_PLAYING;
    snprintf(s->src, sizeof s->src, "%.159s", o.now[0] ? o.now : o.item.title);
    snprintf(s->info, sizeof s->info, "%s", o.info);
    s->pos_s = o.pos_s;
    s->len_s = o.len_s;
}
void au_request_reopen(void)        { pthread_mutex_lock(&g_mx); g_req_reopen = 1; pthread_mutex_unlock(&g_mx); }
void au_play(int i)                 { pthread_mutex_lock(&g_mx); g_req_play = i; g_req_stop = g_req_online = 0; pthread_mutex_unlock(&g_mx); }
void au_next(int dir)               { pthread_mutex_lock(&g_mx); g_req_next = dir; pthread_mutex_unlock(&g_mx); }
void au_stop(void)                  { pthread_mutex_lock(&g_mx); g_req_stop = 1; g_req_play = -1; g_req_online = 0; pthread_mutex_unlock(&g_mx); }

void au_set_tracks(char (*paths)[AU_PATH_MAX], int n) {
    pthread_mutex_lock(&g_mx);
    if (!g_tracks) g_tracks = calloc(AU_MAX_TRACKS, AU_PATH_MAX);
    if (g_tracks) {
        if (n > AU_MAX_TRACKS) n = AU_MAX_TRACKS;
        memcpy(g_tracks, paths, (size_t)n * AU_PATH_MAX);
        g_ntracks = n;
    } else {
        g_ntracks = 0;
    }
    g_tracks_gen++;
    pthread_mutex_unlock(&g_mx);
}

/* ------------------------------------------------------- hilo: puerto */

/* Todo lo de esta seccion corre solo en el hilo de audio, asi Output y Close
 * nunca se pisan. Los campos de g_st se publican bajo g_mx. */

static int      t_port = -1;
static int      t_nch  = 8;
static int      t_fmt  = 0;     /* formato del puerto abierto */

static void refresh_fg_user(void) {
    uint32_t uid = 0;
    int rc = sceUserServiceGetForegroundUser(&uid);
    pthread_mutex_lock(&g_mx);
    g_st.user_rc = rc;
    g_st.fg_user = rc == 0 ? uid : 0;
    pthread_mutex_unlock(&g_mx);
    lg("sceUserServiceGetForegroundUser -> %#x, uid=%#x", (unsigned)rc, (unsigned)uid);
}

static void port_close(void) {
    if (t_port < 0) return;
    int rc = sceAudioOutClose(t_port);
    lg("sceAudioOutClose(%#x) -> %#x", (unsigned)t_port, (unsigned)rc);
    t_port = -1;
    pthread_mutex_lock(&g_mx);
    g_st.port = -1;
    pthread_mutex_unlock(&g_mx);
}

/* Abre el puerto nuevo ANTES de cerrar el viejo: en el payload, despues de
 * un sceAudioOutClose el proceso no volvio a abrir ninguno (HALLAZGOS.md,
 * "Una sola apertura de puerto por vida del proceso"), mientras que un intento
 * fallido no consumia nada. Si el nuevo no abre, el viejo sigue sonando. */
static void port_open(const au_cfg_t *c) {
    uint32_t user = USER_ID_SYSTEM;
    if (c->user_mode == USER_FOREGROUND) {
        refresh_fg_user();
        pthread_mutex_lock(&g_mx);
        int ok = g_st.user_rc == 0 && g_st.fg_user != 0;
        uint32_t fg = g_st.fg_user;
        pthread_mutex_unlock(&g_mx);
        if (ok) user = fg;
        else lg("  sin usuario en primer plano: abro con el usuario sistema");
    }

    int fmt = c->fmt;
    int nch = au_fmt_nch(fmt);
    int rc  = sceAudioOutOpen((int32_t)user, PORT_TYPE_MAIN, 0, AU_GRAIN, AU_RATE, (uint32_t)fmt);
    lg("sceAudioOutOpen(user=%#x, MAIN, 0, %u, %u, param=%d %s) -> %#x",
       (unsigned)user, AU_GRAIN, AU_RATE, fmt, au_fmt_name(fmt), (unsigned)rc);

    int vrc = 0;
    if (rc >= 1) {   /* SDL_ps5audio.c trata handle < 1 como error */
        int32_t vol[AU_NCH];
        for (int i = 0; i < AU_NCH; i++) vol[i] = VOL_0DB;
        int32_t flag = nch == 2 ? 0x03 : 0xFF;   /* un bit por canal: L=1<<0 ... RE=1<<7 */
        vrc = sceAudioOutSetVolume(rc, flag, vol);
        lg("  sceAudioOutSetVolume(flag=%#x, 0 dB) -> %#x", (unsigned)flag, (unsigned)vrc);
        port_close();                 /* recien ahora, con el nuevo ya abierto */
        t_port = rc;
        t_nch = nch;
        t_fmt = fmt;
    }

    pthread_mutex_lock(&g_mx);
    g_st.open_rc = rc;
    if (rc >= 1) {
        g_st.vol_rc = vrc;
        g_st.port = t_port;
        g_st.fmt_open = fmt;
        g_st.user_open = user;
        g_st.nch = nch;
        g_st.ps_rc = 0; g_st.ps_channel = 0; g_st.ps_output = 0;
        g_st.opens++;
        g_st.err[0] = 0;
    } else if (t_port >= 0) {
        snprintf(g_st.err, sizeof g_st.err,
                 "No abrió (%#x): sigue el puerto anterior. Guardá y reiniciá la app para cambiar.",
                 (unsigned)rc);
    } else {
        snprintf(g_st.err, sizeof g_st.err, "sceAudioOutOpen falló: %#x", (unsigned)rc);
    }
    pthread_mutex_unlock(&g_mx);
}

static void port_poll_state(void) {
    if (t_port < 0) return;
    union { port_state_t s; uint8_t raw[64]; } u;
    memset(&u, 0, sizeof u);
    int rc = sceAudioOutGetPortState(t_port, &u.s);
    pthread_mutex_lock(&g_mx);
    g_st.ps_rc = rc;
    if (rc == 0) {
        g_st.ps_output = u.s.output;
        g_st.ps_channel = u.s.channel;
        g_st.ps_volume = u.s.volume;
    }
    pthread_mutex_unlock(&g_mx);
}

/* Altavoz del mando: puerto PADSPK mono, con el usuario en primer plano (con
 * el usuario sistema da 0x80260011: HALLAZGOS.md, log del payload del
 * 21/12). Se abre una sola vez, la primera vez que hace falta, y no se
 * cierra: despues de un close la consola puede no dejar reabrir. Si falla
 * no se reintenta hasta que se vuelva a pedir (apagado -> encendido). */
static int t_pad = -1;
static int t_pad_tried;

static void pad_open(void) {
    t_pad_tried = 1;
    refresh_fg_user();
    pthread_mutex_lock(&g_mx);
    int ok = g_st.user_rc == 0 && g_st.fg_user != 0;
    uint32_t user = g_st.fg_user;
    pthread_mutex_unlock(&g_mx);
    int rc, vrc = 0;
    if (!ok) {
        rc = -1;
        lg("altavoz del mando: no hay usuario en primer plano");
    } else {
        rc = sceAudioOutOpen((int32_t)user, PORT_TYPE_PADSPK, 0, AU_GRAIN, AU_RATE, FMT_S16_MONO);
        lg("sceAudioOutOpen(user=%#x, PADSPK, 0, %u, %u, S16 mono) -> %#x",
           (unsigned)user, AU_GRAIN, AU_RATE, (unsigned)rc);
        if (rc >= 1) {
            int32_t vol[AU_NCH];
            for (int i = 0; i < AU_NCH; i++) vol[i] = VOL_0DB;
            vrc = sceAudioOutSetVolume(rc, 0x01, vol);
            lg("  sceAudioOutSetVolume(PADSPK, 0 dB) -> %#x", (unsigned)vrc);
            t_pad = rc;
        }
    }
    pthread_mutex_lock(&g_mx);
    g_st.pad_rc = rc;
    g_st.pad_port = t_pad;
    g_st.pad_vol_rc = vrc;
    g_st.pad_user = ok ? user : 0;
    pthread_mutex_unlock(&g_mx);
}

/* ------------------------------------------------------- hilo: fuentes */

#define MAXDELAY (AU_RATE * 60u / 1000u)   /* 60 ms */

static float    t_dmid[MAXDELAY], t_dside[MAXDELAY];
static unsigned t_dw;
static float    t_lp1, t_lp2;          /* paso bajo del LFE */
static float    t_env[AU_NCH + 1];     /* envolvente de la senal de prueba (+ mando) */
static float    t_phase;
static float    t_pk0, t_pk1, t_pk2;   /* filtro de ruido rosa */
static uint32_t t_rng = 0x1234567u;
static unsigned long t_auto_blk;
static int      t_auto_ch;

static dec_t   *t_dec;
static int      t_online;              /* suena lo que entrega stream.c */
static int      t_track = -1;
static char     t_path[AU_PATH_MAX];   /* ruta de la pista actual */
static unsigned t_gen;                 /* generacion de la lista que conoce el hilo */
static int      t_bad;                 /* pistas seguidas que no dieron ni un frame */

/* Recorrido automatico: 1,5 s sonando y 0,5 s de silencio por canal */
#define AUTO_CYCLE_BLK ((2u * AU_RATE) / AU_GRAIN)
#define AUTO_ON_BLK    ((AUTO_CYCLE_BLK * 3u) / 4u)

/* Layout de un archivo multicanal (orden WAVE: FL FR FC LFE BL BR SL SR).
 * Los traseros de un 4.0/5.0/5.1 van al par surround (SL/SR), que es el que
 * existe tanto en 5.1 como en 7.1. -2 = centro trasero (6.1), se reparte. */
static const int8_t k_layout[DEC_MAX_CH + 1][DEC_MAX_CH] = {
    [3] = { LG_FL, LG_FR, LG_C },
    [4] = { LG_FL, LG_FR, LG_SL, LG_SR },
    [5] = { LG_FL, LG_FR, LG_C, LG_SL, LG_SR },
    [6] = { LG_FL, LG_FR, LG_C, LG_LFE, LG_SL, LG_SR },
    [7] = { LG_FL, LG_FR, LG_C, LG_LFE, -2, LG_SL, LG_SR },
    [8] = { LG_FL, LG_FR, LG_C, LG_LFE, LG_BL, LG_BR, LG_SL, LG_SR },
};

static float lfe_lp(float x) {
    /* dos polos de un polo en cascada, fc ~120 Hz: a = 1 - e^(-2*pi*120/48000) */
    const float a = 0.015585f;
    t_lp1 += a * (x - t_lp1);
    t_lp2 += a * (t_lp1 - t_lp2);
    return t_lp2;
}

static void track_close(void) {
    if (t_dec) { dec_close(t_dec); t_dec = NULL; }
    t_track = -1;
    t_path[0] = 0;
    t_online = 0;
    pthread_mutex_lock(&g_mx);
    g_st.playing = 0;
    g_st.online = 0;
    g_st.track = -1;
    g_st.pos_s = g_st.len_s = 0;
    snprintf(g_st.src, sizeof g_st.src, "nada");
    g_st.info[0] = 0;
    pthread_mutex_unlock(&g_mx);
}

/* Abre la pista 'idx' o, si falla, las siguientes. */
static void track_open(int idx) {
    track_close();

    char path[AU_PATH_MAX];
    int n;
    pthread_mutex_lock(&g_mx);
    n = g_ntracks;
    pthread_mutex_unlock(&g_mx);
    if (n <= 0) return;

    for (int tries = 0; tries < n && tries < 16; tries++) {
        int i = ((idx % n) + n) % n;
        pthread_mutex_lock(&g_mx);
        snprintf(path, sizeof path, "%s", g_tracks[i]);
        pthread_mutex_unlock(&g_mx);

        char err[128] = "";
        dec_t *d = dec_open(path, err, sizeof err);
        if (d) {
            t_dec = d;
            t_track = i;
            snprintf(t_path, sizeof t_path, "%s", path);
            memset(t_dmid, 0, sizeof t_dmid);
            memset(t_dside, 0, sizeof t_dside);
            lg("reproduciendo [%d] %s (%u Hz, %d can., %s)", i, path,
               dec_rate(d), dec_channels(d), dec_kind(d));
            pthread_mutex_lock(&g_mx);
            g_st.playing = 1;
            g_st.track = i;
            const char *base = strrchr(path, '/');
            snprintf(g_st.src, sizeof g_st.src, "%s", base ? base + 1 : path);
            snprintf(g_st.info, sizeof g_st.info, "%u Hz, %d can., %s",
                     dec_rate(d), dec_channels(d), dec_kind(d));
            g_st.len_s = dec_total_frames(d) ? (double)dec_total_frames(d) / dec_rate(d) : 0;
            g_st.pos_s = 0;
            g_st.err[0] = 0;
            pthread_mutex_unlock(&g_mx);
            return;
        }
        lg("no se pudo abrir %s: %s", path, err);
        pthread_mutex_lock(&g_mx);
        snprintf(g_st.err, sizeof g_st.err, "%s: %s", strrchr(path, '/') ? strrchr(path, '/') + 1 : path, err);
        pthread_mutex_unlock(&g_mx);
        idx = i + 1;
    }
}

static void online_open(void) {
    track_close();
    memset(t_dmid, 0, sizeof t_dmid);
    memset(t_dside, 0, sizeof t_dside);
    t_online = 1;
    pthread_mutex_lock(&g_mx);
    g_st.online = 1;
    g_st.err[0] = 0;
    pthread_mutex_unlock(&g_mx);
}

/* Llena lgb[canal_logico][frame] con el archivo, o con lo que llego de la red
 * (lo que falta queda en silencio). Devuelve 0 si el archivo termino. */
static int mix_file(const au_cfg_t *c, float lgb[AU_NCH][AU_GRAIN]) {
    static float in[AU_GRAIN * DEC_MAX_CH];
    int ch;
    unsigned got;
    if (t_online) got = st_read(in, AU_GRAIN, &ch);
    else {
        ch = dec_channels(t_dec);
        got = dec_read48k(t_dec, in, AU_GRAIN);
    }
    if (got < AU_GRAIN) memset(in + (size_t)got * ch, 0, sizeof(float) * (AU_GRAIN - got) * (size_t)ch);

    int mode = ch > 2 ? MIX_ORIGINAL : c->mix_mode;
    unsigned d1 = (unsigned)c->rear_ms * AU_RATE / 1000u;
    unsigned d2 = d1 + AU_RATE * 10u / 1000u;          /* los de atras, 10 ms mas */
    if (d1 >= MAXDELAY) d1 = MAXDELAY - 1;
    if (d2 >= MAXDELAY) d2 = MAXDELAY - 1;

    for (unsigned i = 0; i < AU_GRAIN; i++) {
        const float *f = in + (size_t)i * ch;
        for (int k = 0; k < AU_NCH; k++) lgb[k][i] = 0.0f;

        if (ch > 2) {                                    /* multicanal: tal cual */
            for (int k = 0; k < ch; k++) {
                int dst = k_layout[ch][k];
                if (dst == -2) { lgb[LG_BL][i] += f[k] * 0.7071f; lgb[LG_BR][i] += f[k] * 0.7071f; }
                else lgb[dst][i] += f[k];
            }
            continue;
        }

        float L = f[0], R = ch == 2 ? f[1] : f[0];
        float mid = (L + R) * 0.5f, side = (L - R) * 0.5f;

        /* linea de retardo para los traseros (Haas) */
        t_dmid[t_dw] = mid;
        t_dside[t_dw] = side;
        unsigned r1 = (t_dw + MAXDELAY - d1) % MAXDELAY;
        unsigned r2 = (t_dw + MAXDELAY - d2) % MAXDELAY;
        t_dw = (t_dw + 1) % MAXDELAY;
        float lp = lfe_lp(mid);

        switch (mode) {
            case MIX_ORIGINAL:
                lgb[LG_FL][i] = L;
                lgb[LG_FR][i] = R;
                break;
            case MIX_MATRIX:
                /* mid retardado +- side: el side en contrafase abre la imagen */
                lgb[LG_FL][i]  = L;
                lgb[LG_FR][i]  = R;
                lgb[LG_C][i]   = mid;
                lgb[LG_LFE][i] = lp;
                lgb[LG_SL][i]  = 0.6f * t_dmid[r1] + 0.8f * t_dside[r1];
                lgb[LG_SR][i]  = 0.6f * t_dmid[r1] - 0.8f * t_dside[r1];
                lgb[LG_BL][i]  = 0.6f * t_dmid[r2] + 0.8f * t_dside[r2];
                lgb[LG_BR][i]  = 0.6f * t_dmid[r2] - 0.8f * t_dside[r2];
                break;
            case MIX_ALL:
                lgb[LG_FL][i]  = L;
                lgb[LG_FR][i]  = R;
                lgb[LG_C][i]   = mid;
                lgb[LG_LFE][i] = lp;
                lgb[LG_SL][i]  = L;
                lgb[LG_SR][i]  = R;
                lgb[LG_BL][i]  = L;
                lgb[LG_BR][i]  = R;
                break;
        }
    }
    return t_online || got == AU_GRAIN;
}

static float next_signal_sample(int sig) {
    if (sig == SIG_PINK) {
        /* ruido rosa, filtro "economy" de Paul Kellet */
        t_rng ^= t_rng << 13; t_rng ^= t_rng >> 17; t_rng ^= t_rng << 5;
        float white = (float)(int32_t)t_rng * (1.0f / 2147483648.0f);
        t_pk0 = 0.99765f * t_pk0 + white * 0.0990460f;
        t_pk1 = 0.96300f * t_pk1 + white * 0.2965164f;
        t_pk2 = 0.57000f * t_pk2 + white * 1.0526913f;
        return (t_pk0 + t_pk1 + t_pk2 + white * 0.1848f) * 0.12f;
    }
    float hz = sig == SIG_TONE_60 ? 60.0f : sig == SIG_TONE_120 ? 120.0f : 440.0f;
    float amp = sig == SIG_TONE_60 ? 0.5f : sig == SIG_TONE_120 ? 0.4f : 0.3f;
    float v = SDL_sinf(t_phase) * amp;
    t_phase += 2.0f * 3.14159265f * hz / (float)AU_RATE;
    if (t_phase > 2.0f * 3.14159265f) t_phase -= 2.0f * 3.14159265f;
    return v;
}

/* Senal de prueba directa a un indice FISICO, sin pasar por el mapa: es lo
 * que permite descubrir que parlante es cada indice. */
/* active = 0: no hay prueba pedida, solo se deja caer la envolvente a cero
 * (sin esto, cortar la prueba hace un clic). */
static void mix_test(const au_cfg_t *c, int nch, float ph[AU_NCH][AU_GRAIN], float padb[AU_GRAIN],
                     int *now, int active) {
    int target = -1;
    if (active && c->tone_auto) {
        if (t_auto_ch >= nch) t_auto_ch = 0;
        unsigned long cyc = t_auto_blk % AUTO_CYCLE_BLK;
        if (cyc == 0 && t_auto_blk) t_auto_ch = (t_auto_ch + 1) % nch;
        t_auto_blk++;
        target = cyc < AUTO_ON_BLK ? t_auto_ch : -1;
        *now = t_auto_ch;
    } else {
        t_auto_blk = 0;
        t_auto_ch = 0;
        if (active) target = c->tone_phys;
        if (target >= nch && target != AU_PAD) target = -1;
        *now = target;
    }

    const float step = 1.0f / 480.0f;   /* rampa de 10 ms: sin clics */
    for (unsigned i = 0; i < AU_GRAIN; i++) {
        float s = next_signal_sample(c->signal);
        for (int k = 0; k <= AU_PAD; k++) {
            float goal = k == target ? 1.0f : 0.0f;
            if (t_env[k] < goal) { t_env[k] += step; if (t_env[k] > goal) t_env[k] = goal; }
            else if (t_env[k] > goal) { t_env[k] -= step; if (t_env[k] < goal) t_env[k] = goal; }
            if (k == AU_PAD) padb[i] = s * t_env[k] * c->master * c->pad_gain;
            else ph[k][i] = s * t_env[k] * c->master;
        }
    }
}

/* Limitador suave: identidad hasta 0,8 y luego se acerca a 1 sin pasarlo,
 * con derivada continua. Evita la saturacion dura del downmix estereo. */
static float soft_limit(float v) {
    float a = v < 0 ? -v : v;
    if (a <= 0.8f) return v;
    float over = a - 0.8f;
    float r = 0.8f + 0.2f * over / (over + 0.2f);
    return v < 0 ? -r : r;
}

static int16_t to_s16(float v) {
    return (int16_t)(soft_limit(v) * 32767.0f);
}

/* ------------------------------------------------------------ el hilo */

static void *audio_thread(void *arg) {
    (void)arg;
    static int16_t out[AU_GRAIN * AU_NCH] __attribute__((aligned(64)));
    static int16_t padout[AU_GRAIN] __attribute__((aligned(64)));
    static float padb[AU_GRAIN];
    static float   outf[AU_GRAIN * AU_NCH] __attribute__((aligned(64)));
    static float lgb[AU_NCH][AU_GRAIN];
    static float ph[AU_NCH][AU_GRAIN];
    au_cfg_t c;

    pthread_mutex_lock(&g_mx);
    c = g_cfg;
    pthread_mutex_unlock(&g_mx);
    port_open(&c);

    unsigned long blk = 0;
    while (!g_quit) {
        int reopen, play, next, stop, online;
        pthread_mutex_lock(&g_mx);
        c = g_cfg;
        reopen = g_req_reopen; g_req_reopen = 0;
        play = g_req_play;     g_req_play = -1;
        next = g_req_next;     g_req_next = 0;
        stop = g_req_stop;     g_req_stop = 0;
        online = g_req_online; g_req_online = 0;
        pthread_mutex_unlock(&g_mx);

        if (reopen) port_open(&c);
        if (stop) track_close();
        if (online) online_open();
        if (play >= 0) { t_bad = 0; track_open(play); }
        if (next && t_track >= 0) { t_bad = 0; track_open(t_track + next); }

        /* Se reescaneo la lista: ubicar la pista actual en el orden nuevo. */
        pthread_mutex_lock(&g_mx);
        if (t_gen != g_tracks_gen) {
            t_gen = g_tracks_gen;
            if (t_dec && t_path[0]) {
                int found = -1;
                for (int i = 0; i < g_ntracks; i++)
                    if (!strcmp(g_tracks[i], t_path)) { found = i; break; }
                t_track = found;
                g_st.track = found;
            }
        }
        pthread_mutex_unlock(&g_mx);

        int fmt_now = t_port >= 0 ? t_fmt : c.fmt;
        int nch = au_fmt_nch(fmt_now);
        int testing = c.tone_phys >= 0 || c.tone_auto;
        int fading = 0;
        for (int k = 0; k <= AU_PAD; k++) if (t_env[k] > 0.0f) fading = 1;

        /* El puerto del mando se abre la primera vez que se lo usa. */
        int pad_need = c.pad_mode != PAD_OFF || c.tone_phys == AU_PAD;
        static int pad_need_prev;
        if (pad_need && !pad_need_prev && t_pad < 0) t_pad_tried = 0;   /* pedido de nuevo: reintentar */
        pad_need_prev = pad_need;
        if (pad_need && t_pad < 0 && !t_pad_tried) pad_open();
        int tone_now = -1;
        int ended = 0;

        memset(ph, 0, sizeof ph);
        memset(padb, 0, sizeof padb);
        if (testing || fading) {
            /* La musica se pausa (no se decodifica) mientras dura la prueba. */
            mix_test(&c, nch, ph, padb, &tone_now, testing);
        } else {
            if (t_dec || t_online) {
                ended = !mix_file(&c, lgb);
                if (c.pad_mode != PAD_OFF) {
                    /* Altavoz del mando: se toma la mezcla logica antes de las
                     * ganancias por canal; tiene su propia ganancia. */
                    float g = c.pad_gain * c.master;
                    for (unsigned i = 0; i < AU_GRAIN; i++) {
                        float v;
                        if (c.pad_mode == PAD_CENTER) v = lgb[LG_C][i];
                        else if (c.pad_mode == PAD_SURROUND) v = 0.5f * (lgb[LG_SL][i] + lgb[LG_SR][i]);
                        else v = 0.5f * (lgb[LG_FL][i] + lgb[LG_FR][i]) + 0.5f * lgb[LG_C][i];
                        padb[i] = v * g;
                    }
                }
                const int *map = au_map_for(&c, fmt_now);
                for (int k = 0; k < AU_NCH; k++) {
                    float g = c.mute[k] ? 0.0f : c.gain[k] * c.master;
                    if (g == 0.0f) continue;
                    if (nch == 2) {
                        /* Puerto estereo: downmix ITU (0,707 para C y surround);
                         * el LFE se descarta. El mapa no aplica. */
                        static const float wl[AU_NCH] = { 1, 0, 0.7071f, 0, 0.7071f, 0, 0.7071f, 0 };
                        static const float wr[AU_NCH] = { 0, 1, 0.7071f, 0, 0, 0.7071f, 0, 0.7071f };
                        for (unsigned i = 0; i < AU_GRAIN; i++) {
                            ph[0][i] += lgb[k][i] * g * wl[k];
                            ph[1][i] += lgb[k][i] * g * wr[k];
                        }
                    } else {
                        int p = map[k];
                        if (p < 0 || p >= AU_NCH) continue;
                        for (unsigned i = 0; i < AU_GRAIN; i++) ph[p][i] += lgb[k][i] * g;
                    }
                }
            }
        }

        float pk[AU_NCH] = { 0 };
        int is_float = au_fmt_is_float(fmt_now);
        for (unsigned i = 0; i < AU_GRAIN; i++) {
            for (int k = 0; k < nch; k++) {
                float v = ph[k][i];
                float a = v < 0 ? -v : v;
                if (a > pk[k]) pk[k] = a;
                if (is_float) outf[(size_t)i * nch + k] = soft_limit(v);
                else          out[(size_t)i * nch + k] = to_s16(v);
            }
        }

        float padpk = 0.0f;
        int pad_rc = 0;
        if (t_pad >= 0) {
            for (unsigned i = 0; i < AU_GRAIN; i++) {
                float a = padb[i] < 0 ? -padb[i] : padb[i];
                if (a > padpk) padpk = a;
                padout[i] = to_s16(padb[i]);
            }
        }

        int rc = 0;
        if (t_port >= 0 && t_pad >= 0) {
            /* los dos puertos juntos, al ritmo del reloj de audio */
            ao_output_param_t op[2] = {
                { t_port, is_float ? (const void *)outf : (const void *)out },
                { t_pad, padout },
            };
            rc = sceAudioOutOutputs(op, 2);
            pad_rc = rc;
        } else if (t_port >= 0) {
            /* bloquea al ritmo del reloj de audio */
            rc = sceAudioOutOutput(t_port, is_float ? (const void *)outf : (const void *)out);
        } else if (t_pad >= 0) {
            pad_rc = rc = sceAudioOutOutput(t_pad, padout);
        } else {
            usleep(AU_GRAIN * 1000000u / AU_RATE);  /* sin puerto: mantener el ritmo */
        }

        blk++;
        if (t_port >= 0 && (blk % (AU_RATE / AU_GRAIN / 2u)) == 0) port_poll_state();   /* ~2 por segundo */

        pthread_mutex_lock(&g_mx);
        g_st.blocks = blk;
        g_st.last_out_rc = rc;
        if (t_port >= 0 && rc < 0) g_st.out_err++;
        unsigned long nerr = g_st.out_err;
        memcpy(g_st.peak, pk, sizeof pk);
        g_st.pad_peak = padpk;
        if (t_pad >= 0 && pad_rc < 0) g_st.pad_err++;
        g_st.tone_now = testing ? tone_now : -1;
        if (t_dec) g_st.pos_s = (double)dec_out_frames(t_dec) / AU_RATE;
        pthread_mutex_unlock(&g_mx);

        if (t_port >= 0 && rc < 0 && (nerr < 5 || nerr % 1000 == 0))
            lg("sceAudioOutOutput -> %#x (fallos: %lu)", (unsigned)rc, nerr);

        if (ended) {
            /* Fin de pista: la siguiente. Si las pistas abren pero no dan ni un
             * frame (WAV vacio, FLAC truncado) se corta, en vez de reabrir en
             * bucle cada bloque. */
            if (dec_out_frames(t_dec) == 0) t_bad++; else t_bad = 0;
            pthread_mutex_lock(&g_mx);
            int n = g_ntracks;
            pthread_mutex_unlock(&g_mx);
            int limit = n < 16 ? n : 16;
            if (limit < 1) limit = 1;
            if (t_bad >= limit) {
                lg("ninguna pista entrega audio: detengo la reproduccion");
                track_close();
                pthread_mutex_lock(&g_mx);
                snprintf(g_st.err, sizeof g_st.err, "Las pistas abren pero no tienen audio.");
                pthread_mutex_unlock(&g_mx);
                t_bad = 0;
            } else {
                track_open(t_track >= 0 ? t_track + 1 : 0);
            }
        }
    }

    track_close();
    port_close();
    if (t_pad >= 0) { sceAudioOutClose(t_pad); t_pad = -1; }
    return NULL;
}

int au_start(const au_cfg_t *c) {
    memset(&g_st, 0, sizeof g_st);
    g_st.port = -1;
    g_st.pad_port = -1;
    g_st.track = -1;
    g_st.tone_now = -1;
    snprintf(g_st.src, sizeof g_st.src, "nada");
    g_cfg = *c;

    int rc = sceAudioOutInit();
    lg("sceAudioOutInit -> %#x", (unsigned)rc);
    g_st.init_rc = rc;
    if (rc != 0 && rc != AO_ERR_ALREADY_INIT)
        snprintf(g_st.err, sizeof g_st.err, "sceAudioOutInit fallo: %#x", (unsigned)rc);

    refresh_fg_user();

    g_quit = 0;
    /* Pila explicita: los decodificadores de Opus, Vorbis y AAC usan decenas de
     * KB de pila, y el tamano por defecto de la consola no esta documentado. */
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 1024 * 1024);
    int prc = pthread_create(&g_thr, &at, audio_thread, NULL);
    pthread_attr_destroy(&at);
    if (prc != 0) {
        lg("pthread_create fallo: %d", prc);
        return -1;
    }
    g_running = 1;
    return 0;
}

void au_shutdown(void) {
    if (!g_running) return;
    g_quit = 1;
    pthread_join(g_thr, NULL);
    g_running = 0;
}
