// radio-surround: saca audio por los 8 canales del puerto de audio de la PS5,
// para que la musica te rodee en vez de salir solo por los frontales.
//
// Trae un MENU WEB: entra desde el navegador del celular o la PC a
//   http://IP_DE_LA_PS5:8080
// y cambia modo, ganancias y orden de canales EN VIVO, sin recompilar ni
// editar archivos a mano.
//
// Modos:
//   idle   Silencio. El menu sigue disponible.
//   probe  Tono por el canal que elijas, para identificar que parlante es cual.
//   wav    WAV propios (48 kHz, 16 bit, estereo) con upmix a surround.
//   game   EXPERIMENTAL. Lee la radio del juego del mixer y la re-renderiza.
//          El mixer produce un bloque cada 5.33 ms y un proceso externo no
//          puede seguir ese ritmo con precision: esperar cortes.
//
// Solo lee memoria del juego. No parchea codigo, no usa ptrace.

#include <sys/types.h>
#include <sys/proc.h>
#include <sys/user.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <errno.h>
#include <dirent.h>
#include <dlfcn.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#include "http.h"

// ---------------------------------------------------------------- constantes

#define TITLE      "PPSA38500"

#define DIR_       "/data/radio-surround"
#define LOG_       DIR_ "/surround.log"
#define CFG_       DIR_ "/surround.txt"

#define LOCK_PORT  47994
#define WEB_PORT   8080

// Sello de compilacion. Sirve para saber si el menu que tenes abierto lo sirve
// el .elf que acabas de cargar o una instancia vieja que quedo viva.
#define RS_BUILD   __DATE__ " " __TIME__

// RVAs del build 01.002.001, confirmados por la medicion del 20/12/2026.
#define RVA_WP_VTABLE   0xA395598u
#define RVA_MIXER       0xDD42B98u
#define OFF_MIXER_POOL  0x28
#define OFF_WP_CH       0x78
#define OFF_WP_STATION  0x34
#define OFF_WP_CHTAB    0x08
#define POOL_STRIDE     0x400u

#define GRAIN      256u
#define RATE       48000u
#define NCH        8u
#define STATION_NONE 0xFFFFu

#define MAX_WP     32
#define MAXDELAY   (RATE / 10)
#define MAX_TRACKS 256

enum { FL, FR, CEN, LFE, RL, RR, SL, SR, NLOG };
enum { M_IDLE, M_PROBE, M_WAV, M_GAME };

// ------------------------------------------------------------------- estado

static FILE    *g_log;
static FILE    *g_log_usb;          // copia en el USB, si hay uno escribible
static char     g_usb[64];

static int      g_mode = M_PROBE;
static int      g_map[NLOG] = { 0, 1, 2, 3, 4, 5, 6, 7 };

static double   g_g_front     = 1.00;
static double   g_g_center    = 0.00;
static double   g_g_lfe       = 0.00;
static double   g_g_rear_mid  = 0.50;
static double   g_g_rear_side = 0.45;
static double   g_g_side      = 0.00;
static double   g_master      = 0.90;
static unsigned g_rear_ms     = 18;

static int      g_tone_ch     = -1;     // -1 = sin tono
static unsigned g_tone_hz     = 440;

static unsigned long g_scan_back = 256ul << 20;
static unsigned long g_scan_fwd  = 256ul << 20;

// Telemetria para el menu
static unsigned long g_blocks;
static char     g_src[96] = "nada";
static double   g_peak_l, g_peak_r;
static int      g_nch_real = 8;

// libSceAudioOut resuelta en runtime
static int (*ao_init)(void);
static int (*ao_open)(int, int, int, uint32_t, uint32_t, uint32_t);
static int (*ao_output)(int, const void *);
static int (*ao_close)(int);
static int (*ao_setvol)(int, int, const int *);
static int (*ao_cfgout)(int, int, int, int, int);
static int   g_port = -1;

// libSceUserService: 0xFF es el usuario SISTEMA. Un puerto del usuario sistema
// puede abrirse y clockearse sin que nadie lo mezcle hacia el HDMI. Para probar
// con el usuario real logueado hace falta su id.
static int (*us_init)(const void *);
static int (*us_getuser)(int *);
static int   g_user_initial = -1;

// Combinacion del puerto, cambiable desde el menu para barrer el espacio.
// type:  0 MAIN, 1 BGM, 2 VOICE, 3 PERSONAL, 4 PADSPK (altavoz del mando)
// param: 0 S16 mono, 1 S16 estereo, 2 S16 8ch, 6 S16 8ch STD
static int   g_p_type  = 0;
static int   g_p_user  = 0xFF;
static int   g_p_param = 2;

// Medido en consola: tras un sceAudioOutClose, este proceso NO vuelve a abrir
// ningun puerto (0x80260011 en todas las combinaciones, incluida la que acababa
// de funcionar). O sea: una sola apertura exitosa por vida del proceso. Por eso
// la combinacion se ELIGE PARA EL PROXIMO ARRANQUE y no se reabre en caliente.
static int   g_next_type  = -1;        // -1 = sin preferencia guardada
static int   g_next_user  = -1;
static int   g_next_param = -1;

// Diagnostico de la salida: sin esto, un fallo de sceAudioOut es silencioso
// y no hay forma de distinguirlo de "el puerto anda pero no se oye".
#define RC_NOINTENTADO 0x7FFFFFFF    // no puede ser ni handle ni error
static int      g_open_rc  = RC_NOINTENTADO;   // rc del intento de 8 canales
static int      g_vol_rc   = RC_NOINTENTADO;
static int      g_cfg_rc   = RC_NOINTENTADO;
static int      g_out_rc   = RC_NOINTENTADO;   // rc del ultimo sceAudioOutOutput
static unsigned long g_out_err;                // bloques que fallaron

static float    g_dl_mid[MAXDELAY], g_dl_side[MAXDELAY];
static unsigned g_dl_w;
static double   g_tone_ph;

static int      g_srv = -1;             // socket del menu web

// juego
static pid_t    g_pid;
static intptr_t g_base, g_pool, g_vtable_va, g_wp_cur;
static uint16_t g_bi[2];
static intptr_t g_wp[MAX_WP];
static int      g_nwp;

// wav
static char     g_tracks[MAX_TRACKS][256];
static int      g_ntracks, g_track;
static FILE    *g_wav;
static uint32_t g_wav_left;

// -------------------------------------------------------------------- utiles

static void L(const char *fmt, ...) {
    va_list ap;
    if (g_log) {
        va_start(ap, fmt);
        vfprintf(g_log, fmt, ap); fputc('\n', g_log); fflush(g_log);
        va_end(ap);
    }
    // El log del USB se escribe en paralelo, no se "copia al final": el payload
    // no termina nunca, asi que una copia al salir no llegaba a existir.
    if (g_log_usb) {
        va_start(ap, fmt);
        vfprintf(g_log_usb, fmt, ap); fputc('\n', g_log_usb); fflush(g_log_usb);
        va_end(ap);
    }
}

// Seno y valor absoluto propios: el SDK no trae libm separada y enlazar -lm
// falla. Para un tono de prueba y para medir picos, esto sobra.
// Bhaskara I: error maximo ~0.0016, inaudible en un tono.
static double rs_abs(double x) { return x < 0 ? -x : x; }

static double rs_sin(double x) {
    while (x >  M_PI) x -= 2.0 * M_PI;
    while (x < -M_PI) x += 2.0 * M_PI;
    int neg = x < 0;
    if (neg) x = -x;                       // sin(-x) = -sin(x)
    double t = x * (M_PI - x);
    double v = (16.0 * t) / (5.0 * M_PI * M_PI - 4.0 * t);
    return neg ? -v : v;
}

static double clampd(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// Devuelve 1 si tomamos el lock, 0 si ya hay otra instancia viva.
// Quitar el USB no mata el proceso: el .elf ya esta en memoria. Suspender la
// consola tampoco. Asi que una instancia vieja sobrevive y se queda con el
// puerto de audio Y con el menu web, y la nueva no llega ni a arrancar.
static int g_lock = -1;

static int take_lock(void) {
    if (g_lock >= 0) return 1;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 1;                       // sin socket no podemos arbitrar
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port   = htons(LOCK_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) { close(s); return 0; }
    listen(s, 1);
    g_lock = s;                                // queda abierto a proposito
    return 1;
}

// Le pide por HTTP a la instancia vieja que se cierre sola.
static int ask_old_to_quit(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
    struct timeval tv = { 2, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port   = htons(WEB_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) { close(s); return 0; }

    static const char req[] =
        "GET /api/quit HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    if (send(s, req, sizeof req - 1, 0) <= 0) { close(s); return 0; }

    char buf[256];
    ssize_t n = recv(s, buf, sizeof buf - 1, 0);
    close(s);
    if (n <= 0) return 0;
    buf[n] = 0;
    return strstr(buf, "\"quit\"") != NULL;   // un build viejo no conoce /api/quit
}

static void find_usb(void) {
    const char *pats[] = { "/mnt/usb%d", "/mnt/ext%d", "/mnt/usb_%d" };
    g_usb[0] = 0;
    for (size_t p = 0; p < sizeof pats / sizeof pats[0]; p++)
        for (int i = 0; i < 8; i++) {
            char dir[64], probe[128];
            snprintf(dir, sizeof dir, pats[p], i);
            snprintf(probe, sizeof probe, "%s/.rs-probe", dir);
            FILE *f = fopen(probe, "w");
            if (f) { fclose(f); remove(probe); snprintf(g_usb, sizeof g_usb, "%s", dir); return; }
        }
}

static const char *mode_name(int m) {
    switch (m) {
        case M_IDLE:  return "idle";
        case M_PROBE: return "probe";
        case M_WAV:   return "wav";
        case M_GAME:  return "game";
    }
    return "?";
}

// ---------------------------------------------------------------- salida 8ch

static unsigned param_nch(int param) {
    switch (param) {
        case 0: case 3: return 1;          // mono
        case 1: case 4: return 2;          // estereo
        default:        return 8;          // 2, 5, 6, 7 -> 8 canales
    }
}

static const char *type_name(int t) {
    switch (t) {
        case 0: return "MAIN";
        case 1: return "BGM";
        case 2: return "VOICE";
        case 3: return "PERSONAL";
        case 4: return "PADSPK";
    }
    return "?";
}

// Abre (o reabre) el puerto con una combinacion concreta. Devuelve 1 si abrio.
static int audio_open_with(int type, int user, int param) {
    if (!ao_open) return 0;

    // Ojo: aca NO se cierra un puerto previo. Cerrarlo deja al proceso sin poder
    // abrir ninguno otra vez. audio_open_with solo se llama en el arranque,
    // cuando todavia no hay puerto, o despues de un intento fallido (que no
    // consume el cupo).
    if (g_port >= 0) {
        L("!! audio_open_with con un puerto ya abierto (%d): no lo toco", g_port);
        return 1;
    }

    unsigned nch = param_nch(param);
    g_open_rc = ao_open(user, type, 0, GRAIN, RATE, (uint32_t)param);
    L("sceAudioOutOpen(user=%#x, type=%d %s, param=%d, %u ch) -> %d (%#x)",
      (unsigned)user, type, type_name(type), param, nch, g_open_rc, (unsigned)g_open_rc);
    if (g_open_rc < 0) return 0;

    g_port     = g_open_rc;
    g_p_type   = type;
    g_p_user   = user;
    g_p_param  = param;
    g_nch_real = (int)nch;

    if (ao_setvol) {
        int vol[8];
        for (unsigned i = 0; i < 8; i++) vol[i] = 32768;      // 0 dB
        int flag = (int)((1u << nch) - 1u);                   // un bit por canal
        g_vol_rc = ao_setvol(g_port, flag, vol);
        L("  sceAudioOutSetVolume(flag=%#x, 0dB) -> %d (%#x)", flag, g_vol_rc, (unsigned)g_vol_rc);
    }

    g_cfg_rc = RC_NOINTENTADO;
    if (nch == 8 && ao_cfgout) {
        g_cfg_rc = ao_cfgout(0, 0, 6, 1, 0);
        L("  sceAudioOutExConfigureOutput(0,0,6,1,0) -> %d (%#x)", g_cfg_rc, (unsigned)g_cfg_rc);
    }
    return 1;
}

static int audio_open(void) {
    void *h = dlopen("libSceAudioOut.sprx", RTLD_LAZY | RTLD_GLOBAL);
    if (!h) { L("!! dlopen(libSceAudioOut.sprx) fallo"); return 0; }

    ao_init   = (int (*)(void))dlsym(h, "sceAudioOutInit");
    ao_open   = (int (*)(int,int,int,uint32_t,uint32_t,uint32_t))dlsym(h, "sceAudioOutOpen");
    ao_output = (int (*)(int, const void *))dlsym(h, "sceAudioOutOutput");
    ao_close  = (int (*)(int))dlsym(h, "sceAudioOutClose");
    ao_setvol = (int (*)(int, int, const int *))dlsym(h, "sceAudioOutSetVolume");
    ao_cfgout = (int (*)(int,int,int,int,int))dlsym(h, "sceAudioOutExConfigureOutput");
    if (!ao_open || !ao_output) { L("!! no se resolvieron sceAudioOutOpen/Output"); return 0; }

    L("simbolos: Init=%s SetVolume=%s ExConfigureOutput=%s",
      ao_init ? "si" : "NO", ao_setvol ? "si" : "NO", ao_cfgout ? "si" : "NO");

    if (ao_init) {
        int rc = ao_init();
        L("sceAudioOutInit -> %d (%#x)", rc, (unsigned)rc);
    }

    // El id del usuario logueado. 0xFF (sistema) abre el puerto igual, pero
    // puede quedar en un sink que nadie mezcla hacia la salida.
    void *u = dlopen("libSceUserService.sprx", RTLD_LAZY | RTLD_GLOBAL);
    if (u) {
        us_init    = (int (*)(const void *))dlsym(u, "sceUserServiceInitialize");
        us_getuser = (int (*)(int *))dlsym(u, "sceUserServiceGetInitialUser");

        // El parametro es una struct con la prioridad del hilo interno. Pasarle
        // NULL no inicializa nada, y por eso GetInitialUser devolvia 0x80940004.
        if (us_init) {
            struct { int32_t priority; } prm = { 700 };   // SCE_KERNEL_PRIO_FIFO_DEFAULT
            int rc = us_init(&prm);
            L("sceUserServiceInitialize(prio=700) -> %d (%#x)", rc, (unsigned)rc);
            if (rc != 0) {
                rc = us_init(NULL);
                L("sceUserServiceInitialize(NULL) -> %d (%#x)", rc, (unsigned)rc);
            }
        } else L("!! sin sceUserServiceInitialize");

        if (us_getuser) {
            int uid = -1;
            int rc = us_getuser(&uid);
            if (rc == 0 && uid > 0) { g_user_initial = uid; L("usuario logueado: %#x", (unsigned)uid); }
            else L("sceUserServiceGetInitialUser -> %d (%#x), uid=%#x", rc, (unsigned)rc, (unsigned)uid);
        } else L("!! sin sceUserServiceGetInitialUser");
    } else L("!! dlopen(libSceUserService.sprx) fallo");

    int user = g_user_initial > 0 ? g_user_initial : 0xFF;

    // 1) La combinacion elegida desde el menu en la corrida anterior. Un intento
    //    fallido no consume el cupo, asi que probarla primero no cuesta nada.
    if (g_next_type >= 0) {
        int u = g_next_user == 0 ? user : g_next_user;
        L("probando la combinacion elegida en el menu: type=%d user=%#x param=%d",
          g_next_type, (unsigned)u, g_next_param);
        if (audio_open_with(g_next_type, u, g_next_param))
            return g_nch_real == 8 ? 1 : 2;
        L("  no abrio; sigo con la escalera por defecto");
    }

    // 2) Escalera por defecto, de mas a menos canales.
    if (audio_open_with(0, 0xFF, 2)) return 1;                  // MAIN 8ch sistema
    if (user != 0xFF && audio_open_with(0, user, 2)) return 1;   // MAIN 8ch usuario
    if (audio_open_with(0, 0xFF, 6)) return 1;                  // MAIN 8ch STD
    if (audio_open_with(0, 0xFF, 1)) return 2;                  // MAIN estereo sistema
    if (user != 0xFF && audio_open_with(0, user, 1)) return 2;   // MAIN estereo usuario
    L("!! no se pudo abrir ningun puerto de audio");
    return 0;
}

// --------------------------------------------------------------------- upmix

static void upmix_block(const float *l, const float *r, int16_t *out, unsigned n) {
    unsigned d = (g_rear_ms * RATE) / 1000u;
    if (d >= MAXDELAY) d = MAXDELAY - 1;

    double pl = 0, pr = 0;

    for (unsigned i = 0; i < n; i++) {
        double L_ = l[i], R_ = r[i];
        if (rs_abs(L_) > pl) pl = rs_abs(L_);
        if (rs_abs(R_) > pr) pr = rs_abs(R_);

        double mid = (L_ + R_) * 0.5, side = (L_ - R_) * 0.5;

        g_dl_mid[g_dl_w]  = (float)mid;
        g_dl_side[g_dl_w] = (float)side;
        unsigned rp = (g_dl_w + MAXDELAY - d) % MAXDELAY;
        double dmid = g_dl_mid[rp], dside = g_dl_side[rp];
        g_dl_w = (g_dl_w + 1) % MAXDELAY;

        double ch[NLOG];
        ch[FL]  = L_ * g_g_front;
        ch[FR]  = R_ * g_g_front;
        ch[CEN] = mid * g_g_center;
        ch[LFE] = mid * g_g_lfe;
        ch[RL]  = dmid * g_g_rear_mid + dside * g_g_rear_side;
        ch[RR]  = dmid * g_g_rear_mid - dside * g_g_rear_side;
        ch[SL]  = ch[RL] * g_g_side;
        ch[SR]  = ch[RR] * g_g_side;

        int16_t *f = out + (size_t)i * NCH;
        for (unsigned k = 0; k < NCH; k++) f[k] = 0;
        for (int lg = 0; lg < NLOG; lg++) {
            int ph = g_map[lg];
            if (ph < 0 || ph >= (int)NCH) continue;
            f[ph] = (int16_t)(clampd(ch[lg] * g_master, -1.0, 1.0) * 32767.0);
        }
    }
    g_peak_l = pl;
    g_peak_r = pr;
}

// --------------------------------------------------------------- fuentes

static void fill_silence(int16_t *out) {
    memset(out, 0, (size_t)GRAIN * NCH * sizeof(int16_t));
    g_peak_l = g_peak_r = 0;
    snprintf(g_src, sizeof g_src, "silencio");
}

static void fill_tone(int16_t *out) {
    int c = g_tone_ch;
    if (c < 0 || c >= (int)NCH) { fill_silence(out); snprintf(g_src, sizeof g_src, "sonda en pausa"); return; }

    // Con el puerto en estereo, la compactacion de abajo solo mira los fisicos
    // 0 y 1: un tono en el canal 4 se perderia y pareceria que no anda nada.
    if (g_nch_real == 2) {
        double st = 2.0 * M_PI * (double)g_tone_hz / (double)RATE;
        for (unsigned i = 0; i < GRAIN; i++) {
            int16_t v = (int16_t)(rs_sin(g_tone_ph) * 0.35 * 32767.0);
            g_tone_ph += st;
            if (g_tone_ph > 2.0 * M_PI) g_tone_ph -= 2.0 * M_PI;
            int16_t *f = out + (size_t)i * NCH;
            for (unsigned k = 0; k < NCH; k++) f[k] = 0;
            f[g_map[FL] >= 0 ? g_map[FL] : 0] = v;
            f[g_map[FR] >= 0 ? g_map[FR] : 1] = v;
        }
        g_peak_l = g_peak_r = 0.35;
        snprintf(g_src, sizeof g_src, "tono %u Hz (puerto en ESTEREO: sale por los dos frontales)", g_tone_hz);
        return;
    }

    double step = 2.0 * M_PI * (double)g_tone_hz / (double)RATE;
    for (unsigned i = 0; i < GRAIN; i++) {
        int16_t v = (int16_t)(rs_sin(g_tone_ph) * 0.35 * 32767.0);
        g_tone_ph += step;
        if (g_tone_ph > 2.0 * M_PI) g_tone_ph -= 2.0 * M_PI;
        int16_t *f = out + (size_t)i * NCH;
        for (unsigned k = 0; k < NCH; k++) f[k] = 0;
        f[c] = v;
    }
    g_peak_l = g_peak_r = 0.35;
    snprintf(g_src, sizeof g_src, "tono %u Hz por canal fisico %d", g_tone_hz, c);
}

// --- WAV (48 kHz, 16 bit, estereo, PCM) ---

static void scan_tracks(void) {
    g_ntracks = 0;
    g_track = 0;
    char d1[96];
    const char *roots[2];
    int nr = 0;
    if (g_usb[0]) { snprintf(d1, sizeof d1, "%s/surround", g_usb); roots[nr++] = d1; }
    roots[nr++] = DIR_ "/music";

    for (int r = 0; r < nr && g_ntracks < MAX_TRACKS; r++) {
        DIR *d = opendir(roots[r]);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d)) && g_ntracks < MAX_TRACKS) {
            size_t ln = strlen(e->d_name);
            if (ln < 5 || strcasecmp(e->d_name + ln - 4, ".wav")) continue;
            snprintf(g_tracks[g_ntracks], sizeof g_tracks[0], "%s/%s", roots[r], e->d_name);
            g_ntracks++;
        }
        closedir(d);
    }
    L("WAV encontrados: %d", g_ntracks);
}

static int wav_open_next(void) {
    if (g_wav) { fclose(g_wav); g_wav = NULL; }
    if (g_ntracks == 0) return 0;

    for (int tries = 0; tries < g_ntracks; tries++) {
        const char *path = g_tracks[g_track];
        g_track = (g_track + 1) % g_ntracks;

        FILE *f = fopen(path, "rb");
        if (!f) continue;
        char riff[12];
        if (fread(riff, 1, 12, f) != 12 || memcmp(riff, "RIFF", 4) || memcmp(riff + 8, "WAVE", 4)) {
            fclose(f); continue;
        }
        uint16_t ch = 0, bits = 0; uint32_t rate = 0; int ok = 0;
        for (;;) {
            char id[4]; uint32_t sz;
            if (fread(id, 1, 4, f) != 4 || fread(&sz, 4, 1, f) != 1) break;
            if (!memcmp(id, "fmt ", 4)) {
                uint8_t fmt[16];
                if (sz < 16 || fread(fmt, 1, 16, f) != 16) break;
                memcpy(&ch, fmt + 2, 2); memcpy(&rate, fmt + 4, 4); memcpy(&bits, fmt + 14, 2);
                if (sz > 16) fseek(f, (long)(sz - 16), SEEK_CUR);
            } else if (!memcmp(id, "data", 4)) {
                if (ch == 2 && bits == 16 && rate == RATE) { g_wav_left = sz; ok = 1; }
                else L("  saltado (%u Hz/%u bit/%u ch): %s", rate, bits, ch, path);
                break;
            } else {
                fseek(f, (long)((sz + 1) & ~1u), SEEK_CUR);
            }
        }
        if (ok) { g_wav = f; snprintf(g_src, sizeof g_src, "wav: %s", path); L("reproduciendo %s", path); return 1; }
        fclose(f);
    }
    return 0;
}

static void fill_wav(int16_t *out) {
    static int16_t pcm[GRAIN * 2];
    static float fl[GRAIN], fr[GRAIN];

    if (!g_wav && !wav_open_next()) {
        fill_silence(out);
        snprintf(g_src, sizeof g_src, "sin WAV de 48kHz/16bit/estereo");
        return;
    }

    size_t want = sizeof pcm;
    if (want > g_wav_left) want = g_wav_left;
    size_t got = want ? fread(pcm, 1, want, g_wav) : 0;
    if (got == 0) { fclose(g_wav); g_wav = NULL; fill_silence(out); return; }
    g_wav_left -= (uint32_t)got;

    unsigned frames = (unsigned)(got / 4);
    for (unsigned i = 0; i < frames; i++) {
        fl[i] = pcm[i * 2]     / 32768.0f;
        fr[i] = pcm[i * 2 + 1] / 32768.0f;
    }
    for (unsigned i = frames; i < GRAIN; i++) { fl[i] = 0; fr[i] = 0; }
    upmix_block(fl, fr, out, GRAIN);
}

// --- radio del juego ---

static int rd(intptr_t va, void *dst, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    size_t off = 0;
    while (off < n) {
        intptr_t a = va + off;
        size_t k = n - off, tp = 4096 - (size_t)(a & 4095);
        if (k > tp) k = tp;
        if (mdbg_copyout(g_pid, a, d + off, k) != 0 &&
            kernel_proc_copyout(g_pid, a, d + off, k) != 0) return 0;
        off += k;
    }
    return 1;
}
static int rd64(intptr_t va, uint64_t *o) { return rd(va, o, 8); }
static int rd16(intptr_t va, uint16_t *o) { return rd(va, o, 2); }

int sceKernelGetAppInfo(pid_t pid, void *info);

static int title_of(pid_t pid, char *out) {
    uint8_t info[0x100];
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info) != 0) return 0;
    for (size_t i = 0; i + 9 <= sizeof info; i++) {
        int ok = 1;
        for (int k = 0; k < 4; k++) if (info[i+k] < 'A' || info[i+k] > 'Z') { ok = 0; break; }
        if (!ok) continue;
        for (int k = 4; k < 9; k++) if (info[i+k] < '0' || info[i+k] > '9') { ok = 0; break; }
        if (!ok) continue;
        memcpy(out, info + i, 9); out[9] = 0; return 1;
    }
    return 0;
}

static pid_t find_game(void) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz == 0) return -1;
    uint8_t *buf = malloc(sz);
    if (!buf) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0) != 0) { free(buf); return -1; }
    pid_t found = -1;
    for (size_t off = 0; off < sz; ) {
        struct kinfo_proc *ki = (struct kinfo_proc *)(buf + off);
        if (ki->ki_structsize == 0) break;
        off += ki->ki_structsize;
        if (ki->ki_pid <= 0 || strncmp(ki->ki_comm, "eboot.bin", 9)) continue;
        char tid[16];
        if (title_of(ki->ki_pid, tid) && !strcmp(tid, TITLE)) { found = ki->ki_pid; break; }
    }
    free(buf);
    return found;
}

static int game_setup(void) {
    g_pid = find_game();
    if (g_pid <= 0) { snprintf(g_src, sizeof g_src, "juego no corriendo"); return 0; }

    uint32_t h = 0;
    if (kernel_dynlib_handle(g_pid, "eboot.bin", &h) != 0) return 0;
    g_base = kernel_dynlib_mapbase_addr(g_pid, h);
    if (!g_base) return 0;
    g_vtable_va = g_base + RVA_WP_VTABLE;

    uint64_t mixer = 0, pool = 0;
    if (!rd64(g_base + RVA_MIXER, &mixer) || !mixer) return 0;
    if (!rd64((intptr_t)mixer + OFF_MIXER_POOL, &pool) || !pool) return 0;
    g_pool = (intptr_t)pool;
    return 1;
}

// Busca el wave player de radio: 2 canales y estacion != 0xffff.
static int find_radio_wp(void) {
    intptr_t lo = g_pool > (intptr_t)g_scan_back ? g_pool - (intptr_t)g_scan_back : 0x10000;
    intptr_t hi = g_pool + (intptr_t)g_scan_fwd;

    enum { CHK = 1u << 20 };
    uint8_t *buf = malloc(CHK);
    if (!buf) return 0;
    g_nwp = 0;
    for (intptr_t a = lo; a < hi && g_nwp < MAX_WP; a += CHK) {
        size_t n = (size_t)((hi - a) < (intptr_t)CHK ? (hi - a) : (intptr_t)CHK);
        if (!rd(a, buf, n)) continue;
        for (size_t i = 0; i + 8 <= n; i += 8) {
            uint64_t q; memcpy(&q, buf + i, 8);
            if (q == (uint64_t)g_vtable_va && g_nwp < MAX_WP) g_wp[g_nwp++] = a + (intptr_t)i;
        }
    }
    free(buf);

    for (int i = 0; i < g_nwp; i++) {
        uint16_t ch = 0, st = 0;
        if (!rd16(g_wp[i] + OFF_WP_CH, &ch) || ch != 2) continue;
        if (!rd16(g_wp[i] + OFF_WP_STATION, &st) || st == STATION_NONE) continue;
        if (!rd16(g_wp[i] + OFF_WP_CHTAB, &g_bi[0])) continue;
        if (!rd16(g_wp[i] + OFF_WP_CHTAB + 2, &g_bi[1])) continue;
        g_wp_cur = g_wp[i];
        L("radio @ %#lx: estacion %u, buffers %u/%u",
          (unsigned long)g_wp_cur, st, g_bi[0], g_bi[1]);
        return 1;
    }
    return 0;
}

static void fill_game(int16_t *out) {
    static float fl[GRAIN], fr[GRAIN];
    static unsigned retry;

    if (!g_pool && !game_setup()) { fill_silence(out); return; }

    // Validar que la instancia siga siendo la misma radio (los objetos se reciclan)
    int ok = 0;
    if (g_wp_cur) {
        uint64_t q = 0; uint16_t ch = 0, st = 0;
        ok = rd64(g_wp_cur, &q) && q == (uint64_t)g_vtable_va &&
             rd16(g_wp_cur + OFF_WP_CH, &ch) && ch == 2 &&
             rd16(g_wp_cur + OFF_WP_STATION, &st) && st != STATION_NONE;
        if (ok) snprintf(g_src, sizeof g_src, "radio del juego, estacion %u", st);
    }
    if (!ok) {
        g_wp_cur = 0;
        if (++retry > 100) {            // ~0.5 s entre barridos
            retry = 0;
            if (!game_setup() || !find_radio_wp())
                snprintf(g_src, sizeof g_src, "radio no activa (entra a un vehiculo)");
        }
        fill_silence(out);
        return;
    }

    intptr_t b0 = g_pool + (intptr_t)g_bi[0] * POOL_STRIDE;
    intptr_t b1 = g_pool + (intptr_t)g_bi[1] * POOL_STRIDE;
    if (rd(b0, fl, sizeof fl) && rd(b1, fr, sizeof fr)) upmix_block(fl, fr, out, GRAIN);
    else fill_silence(out);
}

// ------------------------------------------------------------------ config

static void parse_map(const char *v) {
    int tmp[NLOG], n = 0;
    const char *p = v;
    while (*p && n < NLOG) {
        char *end;
        long x = strtol(p, &end, 10);
        if (end == p) break;
        tmp[n++] = (int)x;
        p = end;
        while (*p == ',' || *p == ' ') p++;
    }
    if (n == NLOG) for (int i = 0; i < NLOG; i++) g_map[i] = tmp[i];
}

static void set_key(const char *k, const char *v) {
    if      (!strcmp(k, "mode")) {
        if      (!strcmp(v, "idle"))  g_mode = M_IDLE;
        else if (!strcmp(v, "probe")) g_mode = M_PROBE;
        else if (!strcmp(v, "wav"))   { g_mode = M_WAV; scan_tracks(); }
        else if (!strcmp(v, "game"))  g_mode = M_GAME;
        L("modo -> %s", mode_name(g_mode));
    }
    else if (!strcmp(k, "map"))         parse_map(v);
    else if (!strcmp(k, "g_front"))     g_g_front     = atof(v);
    else if (!strcmp(k, "g_center"))    g_g_center    = atof(v);
    else if (!strcmp(k, "g_lfe"))       g_g_lfe       = atof(v);
    else if (!strcmp(k, "g_rear_mid"))  g_g_rear_mid  = atof(v);
    else if (!strcmp(k, "g_rear_side")) g_g_rear_side = atof(v);
    else if (!strcmp(k, "g_side"))      g_g_side      = atof(v);
    else if (!strcmp(k, "master"))      g_master      = atof(v);
    else if (!strcmp(k, "rear_ms"))     g_rear_ms     = (unsigned)atoi(v);
    else if (!strcmp(k, "tone_hz"))     g_tone_hz     = (unsigned)atoi(v);
    else if (!strcmp(k, "ch"))          g_tone_ch     = atoi(v);
    else if (!strcmp(k, "tone_ch"))     g_tone_ch     = atoi(v);
    else if (!strcmp(k, "port_type"))   g_next_type   = atoi(v);
    else if (!strcmp(k, "port_user"))   g_next_user   = atoi(v);
    else if (!strcmp(k, "port_param"))  g_next_param  = atoi(v);
    else if (!strcmp(k, "scan_back"))   g_scan_back   = strtoul(v, NULL, 0);
    else if (!strcmp(k, "scan_fwd"))    g_scan_fwd    = strtoul(v, NULL, 0);
}

static void save_cfg(void) {
    FILE *f = fopen(CFG_, "w");
    if (!f) return;
    fprintf(f,
      "# radio-surround - guardado desde el menu web\n"
      "mode=%s\n"
      "map=%d,%d,%d,%d,%d,%d,%d,%d\n"
      "g_front=%.2f\ng_center=%.2f\ng_lfe=%.2f\n"
      "g_rear_mid=%.2f\ng_rear_side=%.2f\ng_side=%.2f\n"
      "rear_ms=%u\nmaster=%.2f\ntone_hz=%u\ntone_ch=%d\n"
      "# Puerto de audio para el PROXIMO arranque (el menu los escribe).\n"
      "# port_user: 0 = usuario logueado, 255 = sistema\n"
      "port_type=%d\nport_user=%d\nport_param=%d\n",
      mode_name(g_mode),
      g_map[0], g_map[1], g_map[2], g_map[3], g_map[4], g_map[5], g_map[6], g_map[7],
      g_g_front, g_g_center, g_g_lfe, g_g_rear_mid, g_g_rear_side, g_g_side,
      g_rear_ms, g_master, g_tone_hz, g_tone_ch,
      g_next_type  >= 0 ? g_next_type  : g_p_type,
      g_next_user  >= 0 ? g_next_user  : g_p_user,
      g_next_param >= 0 ? g_next_param : g_p_param);
    fclose(f);
    L("config guardada en %s", CFG_);
}

static void load_cfg(void) {
    FILE *f = fopen(CFG_, "r");
    if (!f) { save_cfg(); return; }
    char k[64], v[96], line[200];
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "%63[^=]=%95[^\n\r]", k, v) == 2) set_key(k, v);
    }
    fclose(f);
}

// ---------------------------------------------------------------- menu web

static void http_start(void) {
    g_srv = socket(AF_INET, SOCK_STREAM, 0);
    if (g_srv < 0) { L("!! sin socket para el menu web"); return; }
    int on = 1;
    setsockopt(g_srv, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);

    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port   = htons(WEB_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(g_srv, (struct sockaddr *)&a, sizeof a) != 0) {
        L("!! el puerto %d esta ocupado; sin menu web", WEB_PORT);
        close(g_srv); g_srv = -1; return;
    }
    listen(g_srv, 4);
    fcntl(g_srv, F_SETFL, fcntl(g_srv, F_GETFL, 0) | O_NONBLOCK);

    // Averiguar la IP de la consola para no tener que adivinarla. Un socket UDP
    // "conectado" no manda ni un paquete: solo fija la ruta de salida.
    char ip[32] = "<IP-de-la-PS5>";
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    if (u >= 0) {
        struct sockaddr_in r;
        memset(&r, 0, sizeof r);
        r.sin_family = AF_INET;
        r.sin_port   = htons(53);
        r.sin_addr.s_addr = htonl(0x08080808);
        struct sockaddr_in me;
        socklen_t ml = sizeof me;
        if (connect(u, (struct sockaddr *)&r, sizeof r) == 0 &&
            getsockname(u, (struct sockaddr *)&me, &ml) == 0) {
            uint32_t h = ntohl(me.sin_addr.s_addr);
            snprintf(ip, sizeof ip, "%u.%u.%u.%u",
                     (h >> 24) & 0xFF, (h >> 16) & 0xFF, (h >> 8) & 0xFF, h & 0xFF);
        }
        close(u);
    }
    L("menu web en http://%s:%d", ip, WEB_PORT);
}

static void send_all(int c, const char *b, size_t n) {
    size_t s = 0;
    while (s < n) {
        ssize_t w = send(c, b + s, n - s, 0);
        if (w <= 0) break;
        s += (size_t)w;
    }
}

static void respond(int c, const char *ctype, const char *body, size_t n) {
    char h[192];
    int hn = snprintf(h, sizeof h,
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\n\r\n", ctype, n);
    send_all(c, h, (size_t)hn);
    send_all(c, body, n);
}

// Decodifica %XX de la query
static void urldec(char *s) {
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '%' && p[1] && p[2]) {
            char hx[3] = { p[1], p[2], 0 };
            *o++ = (char)strtol(hx, NULL, 16);
            p += 2;
        } else if (*p == '+') *o++ = ' ';
        else *o++ = *p;
    }
    *o = 0;
}

static void handle_query(char *q) {
    char *save = NULL;
    for (char *tok = strtok_r(q, "&", &save); tok; tok = strtok_r(NULL, "&", &save)) {
        char *eq = strchr(tok, '=');
        if (!eq) continue;
        *eq = 0;
        urldec(eq + 1);
        set_key(tok, eq + 1);
    }
}

static void http_poll(void) {
    if (g_srv < 0) return;
    int c = accept(g_srv, NULL, NULL);
    if (c < 0) return;

    // En FreeBSD (y la PS5 lo es) el socket aceptado HEREDA O_NONBLOCK del
    // socket de escucha. Como recv() se llama microsegundos despues del accept,
    // la peticion del cliente todavia no llego, recv() devuelve EAGAIN al
    // instante y se cerraba la conexion SIN CONTESTAR. Y SO_RCVTIMEO no aplica
    // a un socket no bloqueante, asi que los 120 ms de abajo no servian de nada.
    // Sintoma: "Empty reply from server" casi siempre, y el menu que a veces
    // responde y a veces no. Hay que volverlo bloqueante a mano.
    int fl = fcntl(c, F_GETFL, 0);
    if (fl >= 0) fcntl(c, F_SETFL, fl & ~O_NONBLOCK);

    // Acotar cuanto puede frenar al audio una peticion
    struct timeval tv = { 0, 120000 };          // 120 ms
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    char req[1024];
    ssize_t n = recv(c, req, sizeof req - 1, 0);
    if (n <= 0) { close(c); return; }
    req[n] = 0;

    char *sp = strchr(req, ' ');
    if (!sp) { close(c); return; }
    char *path = sp + 1;
    char *sp2 = strchr(path, ' ');
    if (sp2) *sp2 = 0;

    char *q = strchr(path, '?');
    if (q) *q++ = 0;

    if (!strcmp(path, "/api/state")) {
        // Con margen: un JSON truncado no parsea y la pagina se queda en blanco.
        char j[1408];
        int jn = snprintf(j, sizeof j,
            "{\"mode\":\"%s\",\"map\":[%d,%d,%d,%d,%d,%d,%d,%d],"
            "\"g_front\":%.2f,\"g_center\":%.2f,\"g_lfe\":%.2f,"
            "\"g_rear_mid\":%.2f,\"g_rear_side\":%.2f,\"g_side\":%.2f,"
            "\"master\":%.2f,\"rear_ms\":%u,\"tone_hz\":%u,\"tone_ch\":%d,"
            "\"build\":\"%s\","
            "\"p_type\":%d,\"p_user\":%d,\"p_param\":%d,\"uid\":%d,"
            "\"n_type\":%d,\"n_user\":%d,\"n_param\":%d,"
            "\"port\":%d,\"nch\":%d,\"blocks\":%lu,\"src\":\"%s\","
            "\"open_rc\":%d,\"vol_rc\":%d,\"cfg_rc\":%d,"
            "\"out_rc\":%d,\"out_err\":%lu,"
            "\"peak_l\":%.3f,\"peak_r\":%.3f}",
            mode_name(g_mode),
            g_map[0], g_map[1], g_map[2], g_map[3], g_map[4], g_map[5], g_map[6], g_map[7],
            g_g_front, g_g_center, g_g_lfe, g_g_rear_mid, g_g_rear_side, g_g_side,
            g_master, g_rear_ms, g_tone_hz, g_tone_ch,
            RS_BUILD,
            g_p_type, g_p_user, g_p_param, g_user_initial,
            g_next_type, g_next_user, g_next_param,
            g_port, g_nch_real, g_blocks, g_src,
            g_open_rc, g_vol_rc, g_cfg_rc, g_out_rc, g_out_err,
            g_peak_l, g_peak_r);
        if (jn < 0 || (size_t)jn >= sizeof j) {
            L("!! el JSON de /api/state no entro en el buffer (%d bytes)", jn);
            jn = (int)sizeof j - 1;
        }
        respond(c, "application/json", j, (size_t)jn);
    } else if (!strcmp(path, "/api/set") || !strcmp(path, "/api/tone")) {
        if (q) handle_query(q);
        // La sonda se guarda sola: probar una combinacion obliga a recargar, y
        // si el canal no sobrevive la recarga no se oye nada y parece que fallo.
        if (!strcmp(path, "/api/tone")) save_cfg();
        respond(c, "application/json", "{\"ok\":1}", 8);
    } else if (!strcmp(path, "/api/port")) {
        int t = g_p_type, u = g_p_user, pa = g_p_param;   // 0 en user = usuario logueado
        if (q) {
            char *save = NULL;
            for (char *tok = strtok_r(q, "&", &save); tok; tok = strtok_r(NULL, "&", &save)) {
                char *eq = strchr(tok, '=');
                if (!eq) continue;
                *eq = 0;
                int v = (int)strtol(eq + 1, NULL, 0);
                if      (!strcmp(tok, "type"))  t  = v;
                else if (!strcmp(tok, "param")) pa = v;
                else if (!strcmp(tok, "user"))  u  = v;   // 0 = usuario logueado, 0xFF = sistema
            }
        }
        // No se reabre en caliente: cerrar el puerto deja al proceso sin audio
        // para siempre. Se guarda la eleccion y se aplica al volver a cargar.
        g_next_type  = t;
        g_next_user  = u;
        g_next_param = pa;
        save_cfg();
        L("menu: combinacion elegida para el proximo arranque: type=%d user=%#x param=%d",
          t, (unsigned)u, pa);
        char j[192];
        int jn = snprintf(j, sizeof j,
            "{\"ok\":1,\"saved\":1,\"type\":%d,\"user\":%d,\"param\":%d}", t, u, pa);
        respond(c, "application/json", j, (size_t)jn);
    } else if (!strcmp(path, "/api/log")) {
        // Las ultimas lineas del log, para diagnosticar sin USB ni FTP.
        static char lb[16384];
        size_t ln = 0;
        FILE *f = fopen(LOG_, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            long off = sz > (long)sizeof lb - 1 ? sz - ((long)sizeof lb - 1) : 0;
            fseek(f, off, SEEK_SET);
            ln = fread(lb, 1, sizeof lb - 1, f);
            fclose(f);
        }
        lb[ln] = 0;
        if (ln == 0) { snprintf(lb, sizeof lb, "(no se pudo leer %s)\n", LOG_); ln = strlen(lb); }
        respond(c, "text/plain; charset=utf-8", lb, ln);
    } else if (!strcmp(path, "/api/quit")) {
        static const char ok[] = "{\"ok\":1,\"quit\":1}";
        respond(c, "application/json", ok, sizeof ok - 1);
        close(c);
        L("cierre pedido desde el menu web: suelto el puerto de audio y salgo");
        if (ao_close && g_port >= 0) ao_close(g_port);
        if (g_log) fclose(g_log);
        usleep(150000);                 // que termine de salir la respuesta
        _exit(0);
    } else if (!strcmp(path, "/api/save")) {
        save_cfg();
        respond(c, "application/json", "{\"ok\":1}", 8);
    } else {
        respond(c, "text/html; charset=utf-8", RS_PAGE, sizeof RS_PAGE - 1);
    }
    close(c);
}

// --------------------------------------------------------------------- main

int main(void) {
    mkdir(DIR_, 0777);
    mkdir(DIR_ "/music", 0777);

    // El log se abre ANTES del lock y en modo append: si no arrancamos porque
    // habia otra instancia, eso tiene que quedar escrito. Antes se salia sin
    // dejar una sola linea y parecia que el payload no se habia cargado.
    struct stat lst;
    const char *lmode = (stat(LOG_, &lst) == 0 && lst.st_size > (1 << 20)) ? "w" : "a";
    g_log = fopen(LOG_, lmode);
    if (!g_log) return 1;

    L("%s", "");
    L("=== radio-surround === (build %s)", RS_BUILD);
    if (lmode[0] == 'w') L("(el log anterior pasaba 1 MiB: lo empiezo de cero)");

    if (!take_lock()) {
        L("ya hay otra instancia viva: el puerto %d esta ocupado.", LOCK_PORT);
        L("  Suspender la consola o sacar el USB NO mata el proceso anterior.");
        L("  El menu web que ves en el celular lo sirve ESA instancia vieja,");
        L("  con su codigo y su config, no el .elf que acabas de cargar.");

        if (ask_old_to_quit()) L("  le pedi que se cierre; espero a que suelte el puerto");
        else L("  no contesto /api/quit: es un build viejo que no sabe cerrarse solo");

        int got = 0;
        for (int i = 0; i < 50 && !got; i++) { usleep(100000); got = take_lock(); }

        if (!got) {
            L("!! la instancia vieja sigue viva despues de 5 s.");
            L("   Reinicia la consola (apagado completo, no suspension) y carga");
            L("   el payload UNA sola vez. No hay forma de matarla desde aca.");
            fclose(g_log);
            return 1;
        }
        L("  instancia vieja cerrada. Sigo yo.");
    }
    find_usb();
    if (g_usb[0]) {
        char up[128];
        snprintf(up, sizeof up, "%s/radio-surround.log", g_usb);
        g_log_usb = fopen(up, "a");
        L("USB en %s", g_usb);
        L("copia del log en %s %s", up, g_log_usb ? "" : "(NO se pudo abrir)");
    } else {
        L("sin USB escribible: el log queda solo en %s", LOG_);
    }

    load_cfg();
    L("modo inicial: %s", mode_name(g_mode));

    if (!audio_open()) {
        L("!! sin puerto de audio. Nada que hacer.");
        fclose(g_log);
        return 1;
    }
    if (g_nch_real == 2)
        L("OJO: solo estereo. El upmix sale, pero sin canales traseros reales.");

    http_start();
    if (g_mode == M_WAV) scan_tracks();

    static int16_t out[GRAIN * NCH];

    // Un bloque de audio por vuelta, y entre medio se atiende el menu web.
    // A 256 frames / 48 kHz eso son ~187 vueltas por segundo: de sobra para la UI.
    for (;;) {
        http_poll();

        // Un reopen fallido desde el menu deja el puerto cerrado: seguimos
        // atendiendo el menu para que se pueda elegir otra combinacion, pero
        // no se llama a sceAudioOutOutput con un handle invalido.
        if (g_port < 0) { usleep(5000); continue; }

        switch (g_mode) {
            case M_PROBE: fill_tone(out);    break;
            case M_WAV:   fill_wav(out);     break;
            case M_GAME:  fill_game(out);    break;
            default:      fill_silence(out); break;
        }

        // Siempre generamos 8 canales intercalados y recien aca empaquetamos
        // a lo que el puerto realmente abrio.
        if (g_nch_real == 2) {
            static int16_t st[GRAIN * 2];
            int pl = g_map[FL] >= 0 && g_map[FL] < (int)NCH ? g_map[FL] : 0;
            int pr = g_map[FR] >= 0 && g_map[FR] < (int)NCH ? g_map[FR] : 1;
            for (unsigned i = 0; i < GRAIN; i++) {
                st[i * 2]     = out[(size_t)i * NCH + pl];
                st[i * 2 + 1] = out[(size_t)i * NCH + pr];
            }
            g_out_rc = ao_output(g_port, st);
        } else if (g_nch_real == 1) {
            // Mono (altavoz del mando): sumamos los 8 para que la sonda se oiga
            // sea cual sea el canal elegido.
            static int16_t mo[GRAIN];
            for (unsigned i = 0; i < GRAIN; i++) {
                int acc = 0;
                for (unsigned k = 0; k < NCH; k++) acc += out[(size_t)i * NCH + k];
                if (acc >  32767) acc =  32767;
                if (acc < -32768) acc = -32768;
                mo[i] = (int16_t)acc;
            }
            g_out_rc = ao_output(g_port, mo);
        } else {
            g_out_rc = ao_output(g_port, out);
        }
        g_blocks++;

        if (g_out_rc < 0) {
            if (g_out_err == 0 || (g_out_err % 2000) == 0)
                L("!! sceAudioOutOutput fallo: %d (%#x) en el bloque %lu",
                  g_out_rc, (unsigned)g_out_rc, g_blocks);
            g_out_err++;
            usleep(5000);          // si falla al instante, no quemar la CPU
        } else if ((g_blocks % 11250) == 0) {
            L("vivo: %lu bloques (~%lu s), modo %s, fuente %s, fallos %lu",
              g_blocks, g_blocks * GRAIN / RATE, mode_name(g_mode), g_src, g_out_err);
        }
    }

    return 0;
}
