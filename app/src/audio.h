/* Surround Test - motor de audio.
 *
 * Un hilo propio queda bloqueado en sceAudioOutOutput (bloquea hasta que el
 * sistema consume el bloque: ver SDL_ps5audio.c de ps5-payload-dev/SDL, que
 * declara WaitDevice como NOP por ese motivo). El hilo de la interfaz solo
 * cambia la configuracion y lee el estado, siempre bajo el mutex.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Frames por bloque: validos 256..2048 de a 256 (SDL_ps5audio.c, shadPS4).
 * 1024 (21 ms) deja margen para decodificar y leer del USB en el mismo hilo. */
#define AU_GRAIN   1024u
#define AU_RATE    48000u      /* unica frecuencia que usan SDL-PS5 y los samples */
#define AU_NCH     8           /* canales logicos y fisicos maximos */

/* sceAudioOutOpen param (formato). Valores de fpPS4 ps4_libsceaudioout.pas
 * y shadPS4 audioout.h (OrbisAudioOutParamFormat). */
#define AU_FMT_S16_STEREO     1
#define AU_FMT_S16_8CH        2
#define AU_FMT_FLOAT_STEREO   4
#define AU_FMT_FLOAT_8CH      5
#define AU_FMT_S16_8CH_STD    6
#define AU_FMT_FLOAT_8CH_STD  7

int au_fmt_valid(int fmt);
int au_fmt_nch(int fmt);        /* 2 u 8 */
int au_fmt_is_float(int fmt);
int au_fmt_is_std(int fmt);     /* orden STD: pares 4-5 y 6-7 intercambiados */

/* Canales logicos (lo que significa la senal, no a donde va). */
enum { LG_FL, LG_FR, LG_C, LG_LFE, LG_SL, LG_SR, LG_BL, LG_BR };

enum { MIX_ORIGINAL, MIX_MATRIX, MIX_ALL, MIX_COUNT };
/* SIG_TONE_120 va al final para que un config.txt viejo siga valiendo lo mismo. */
enum { SIG_TONE_440, SIG_TONE_60, SIG_PINK, SIG_TONE_120, SIG_COUNT };
/* Que recibe el altavoz del mando (puerto PADSPK, mono) con la musica. */
enum { PAD_OFF, PAD_MIX, PAD_CENTER, PAD_SURROUND, PAD_COUNT };

/* Indice de la prueba de parlantes para el altavoz del mando (despues de los 8). */
#define AU_PAD     AU_NCH
enum { USER_SYSTEM, USER_FOREGROUND, USER_COUNT };

typedef struct {
    int   fmt;              /* AU_FMT_* con el que se abre el puerto */
    int   user_mode;        /* USER_* */
    int   map8[AU_NCH];     /* logico -> fisico para 8CH     (-1 = apagado) */
    int   mapstd[AU_NCH];   /* logico -> fisico para 8CH_STD (-1 = apagado) */
    float gain[AU_NCH];     /* por canal logico, 0..2 */
    int   mute[AU_NCH];
    float master;           /* 0..1 */
    int   mix_mode;         /* MIX_* */
    int   rear_ms;          /* retardo de los traseros en el upmix, 0..40 */

    int   pad_mode;         /* PAD_* */
    float pad_gain;         /* 0..2 */

    int   tone_phys;        /* -1 = sin senal de prueba; 0..7 = indice fisico; AU_PAD = mando */
    int   tone_auto;        /* 1 = recorre los canales fisicos solo */
    int   signal;           /* SIG_* */
} au_cfg_t;

typedef struct {
    /* puerto */
    int      init_rc;
    int      user_rc;       /* rc de sceUserServiceGetForegroundUser */
    uint32_t fg_user;       /* usuario en primer plano (si user_rc == 0) */
    int      open_rc;       /* handle (>0) o error de sceAudioOutOpen */
    int      vol_rc;
    int      port;          /* -1 = sin puerto */
    int      fmt_open;      /* formato con el que quedo abierto */
    uint32_t user_open;     /* userId con el que se abrio */
    int      nch;           /* canales del puerto abierto: 2 u 8 */
    int      opens;         /* aperturas exitosas en esta vida del proceso */

    /* sceAudioOutGetPortState */
    int      ps_rc;
    unsigned ps_output;     /* 0x01 primaria, 0x02 secundaria, 0x40 auricular... */
    unsigned ps_channel;    /* canales de la salida real: 0, 1, 2, 6, 8 */
    int      ps_volume;

    unsigned long blocks;
    unsigned long out_err;
    int      last_out_rc;

    float    peak[AU_NCH];  /* pico por canal FISICO del ultimo bloque */

    /* altavoz del mando (PADSPK) */
    int      pad_rc;        /* handle (>0), error de sceAudioOutOpen, o 0 si no se intento */
    int      pad_port;      /* -1 = cerrado */
    int      pad_vol_rc;
    uint32_t pad_user;
    float    pad_peak;
    unsigned long pad_err;  /* fallos de sceAudioOutOutputs */
    int      tone_now;      /* canal fisico que esta sonando en la prueba, -1 */

    /* archivo */
    int      playing;
    int      online;        /* 1 = suena una fuente en linea (stream.c) */
    int      track;         /* indice en la lista, -1 */
    char     src[160];      /* descripcion de lo que suena */
    char     info[96];      /* "44100 Hz, 2 can., MP3" */
    double   pos_s, len_s;  /* len_s = 0 si no se conoce */
    char     err[160];      /* ultimo error legible */
} au_status_t;

void au_default_cfg(au_cfg_t *c);
void au_default_map(int fmt, int map[AU_NCH]);
const int *au_map_for(const au_cfg_t *c, int fmt);   /* map8 o mapstd segun fmt */

int  au_start(const au_cfg_t *c);     /* inicializa y lanza el hilo; 0 = ok */
void au_shutdown(void);               /* para el hilo y cierra el puerto */

void au_get_cfg(au_cfg_t *c);
void au_set_cfg(const au_cfg_t *c);
void au_get_status(au_status_t *s);

void au_request_reopen(void);         /* cierra y reabre con la config actual */

/* Lista de reproduccion: la interfaz la arma y el hilo la consume. */
#define AU_MAX_TRACKS 2000
#define AU_PATH_MAX   512
void au_set_tracks(char (*paths)[AU_PATH_MAX], int n);
void au_play(int index);
void au_next(int dir);                /* +1 / -1 */
void au_stop(void);
void au_play_online(void);            /* lo que se pidio con st_play (online.h) */

/* Nombres para mostrar */
const char *au_logical_name(int lg);
const char *au_phys_name(int fmt, int idx);
const char *au_fmt_name(int fmt);
const char *au_mix_name(int m);
const char *au_signal_name(int s);
const char *au_user_name(int u);
const char *au_pad_name(int m);

/* Log solo al archivo abierto con lg_open (0 si lo pudo abrir); nunca a stdout. */
void lg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int  lg_open(const char *path);

#ifdef __cplusplus
}
#endif
