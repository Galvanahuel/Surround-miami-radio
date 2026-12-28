/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Estado compartido entre el codigo que corre DENTRO del juego (ingame.c) y el
 * payload que lo instala (main.c). Los dos incluyen este archivo, asi que el
 * layout coincide por construccion (mismo ABI x86-64 SysV).
 *
 * Mapa de nuestro bloque en el juego (RS_BLOCK_SIZE bytes, RWX):
 *   +0x00000  codigo (el hook en +0, despues el hilo de salida)
 *   +0x03000  struct rs_state
 *   +0x04000  anillo de captura: float estereo intercalado, RS_RING frames
 *   +0x14000  bloque de salida: 256 frames x 8 canales float
 *   +0x16000  linea de retardo de los traseros: mid y side, RS_DLY frames
 *   +0x20000  textos de la rueda de radio (wheel.h, los escribe el payload)
 *   +0x3F000  marca "RSURBLK1" + la direccion del bloque
 */
#ifndef RS_STATE_H
#define RS_STATE_H

#define RS_BLOCK_SIZE  0x40000u
#define RS_OFF_CODE    0x00000u
#define RS_CODE_MAX    0x03000u
#define RS_OFF_STATE   0x03000u
#define RS_OFF_RING    0x04000u
#define RS_OFF_OUT     0x14000u
#define RS_OFF_DLY     0x16000u
#define RS_OFF_TXT     0x20000u
#define RS_OFF_TAG     0x3F000u

#define RS_GRAIN       256u          /* frames por tick del mixer y por bloque de salida */
#define RS_RING        8192u         /* frames del anillo de captura (170 ms), potencia de 2 */
#define RS_DLY         4096u         /* frames de la linea de retardo (85 ms), potencia de 2 */
#define RS_NCH         8u
#define RS_FSRC        8u            /* buffers de otros emisores que se recuerdan */

/* Canales logicos (mismo orden que la app Surround Test y que el puerto 8CH) */
enum { RS_FL, RS_FR, RS_C, RS_LFE, RS_SL, RS_SR, RS_BL, RS_BR };

/* Modos */
#define RS_MODE_SUMAR      0u   /* el juego saca los frontales; nosotros centro y traseros */
#define RS_MODE_REEMPLAZAR 1u   /* silenciamos la radio del juego y sacamos los 6 canales */

/* Mezclas (como en la app Surround Test) */
#define RS_MIX_ENVOLVENTE  0u   /* matriz: mid +- side en los traseros */
#define RS_MIX_TODOS       1u   /* L y R tal cual en los laterales y traseros */

/* thr_flag */
#define RS_THR_NONE     0u
#define RS_THR_CREATING 1u
#define RS_THR_OK       2u
#define RS_THR_FAILED   3u

typedef unsigned long long rs_u64;
typedef unsigned int       rs_u32;
typedef int                rs_s32;

struct rs_state {
    /* ---- lo escribe el payload al instalar ---- */
    rs_u64 old;            /* slot 0 anterior (GenerateFrame u otro hook) */
    rs_u64 mixer;          /* VA del global del mixer   ([[mixer]+pool_off] = pool de buffers) */
    rs_u64 mgr;            /* VA del global del radio manager */
    rs_u64 fn_thread;      /* scePthreadCreate (libkernel del juego) */
    rs_u64 fn_usleep;      /* sceKernelUsleep */
    rs_u64 fn_init;        /* sceAudioOutInit */
    rs_u64 fn_open;        /* sceAudioOutOpen */
    rs_u64 fn_output;      /* sceAudioOutOutput */
    rs_u64 fn_close;       /* sceAudioOutClose */
    rs_u64 out_buf;        /* VA de nuestro bloque de salida */
    rs_u32 pool_off;
    rs_u32 off_tuned;      /* radio_mgr + 0xF68: emisora sintonizada (puntero) */
    rs_u32 off_vehicle;    /* radio_mgr + 0xF98: vehiculo actual (puntero) */
    rs_u32 off_radio_on;   /* radio_mgr + 0x1008: radio encendida (sin firma: solo se registra) */
    rs_u32 off_sound_id;   /* wave player + 0x34: sound id de la emisora que reproduce */
    rs_u32 param;          /* formato del puerto (5 = float 8 canales) */
    rs_u32 version;        /* RS_VERSION de quien escribio el codigo */

    /* ---- configuracion (el payload la puede cambiar en vivo) ---- */
    rs_u32 enabled;        /* 0 = el hook solo encadena */
    rs_u32 mode;           /* RS_MODE_* */
    rs_u32 mix;            /* RS_MIX_* */
    rs_u32 chime_ms;       /* tono de prueba por los traseros al abrir el puerto (0 = no) */
    rs_u32 delay;          /* retardo de los traseros, frames */
    rs_u32 latency;        /* frames que se juntan en el anillo antes de sonar */
    rs_u32 need_radio_on;  /* 1 = exigir radio encendida (offset sin firma) */
    rs_u32 active;         /* el payload: en vehiculo y con emisora sintonizada */
    rs_u32 target;         /* el payload: sound id sintonizado (0xFFFF = ninguno) */
    rs_u32 lease;          /* el payload: capturar mientras calls < lease (se renueva cada 20 ms) */
    float  master;
    float  duck;           /* 0..1: cuanto bajo el juego la radio (lo mide el payload, duck.h) */
    float  gain[RS_NCH];   /* por canal logico */
    rs_u32 map[RS_NCH];    /* canal logico -> indice fisico del puerto */

    /* ---- lo escribe el hook (hilo de audio del juego) ---- */
    rs_u32 calls, hits, ticks, foreign;
    rs_u32 owner_seen, switches;
    rs_u64 owner;          /* wave player que es "la radio" (uno solo) */
    rs_u32 nch_seen;       /* canales (wp+0x78) del dueno */
    rs_u32 wpos;           /* frames escritos al anillo */
    rs_u32 src0, src1;     /* buffers del pool donde el dueno deja L y R (sin volumen) */
    rs_u32 fsrc[RS_FSRC];  /* idem, los de los otros emisores de la misma emisora (ultimos) */
    rs_u32 fsrc_n;
    rs_u32 zeroed;         /* ticks en que silenciamos la radio del juego (modo reemplazar) */

    /* ---- el hilo de salida ---- */
    rs_u32 thr_flag;       /* RS_THR_* */
    rs_s32 thr_rc;
    rs_s32 init_rc;
    rs_s32 open_rc;        /* handle (>0) o error */
    rs_u32 running;        /* 1 mientras el hilo vive */
    rs_u32 quit;           /* el payload pide cerrar el puerto y salir */
    rs_u32 rpos;           /* frames leidos del anillo */
    rs_u32 playing;        /* 1 = sonando, 0 = esperando que se llene el anillo */
    rs_u32 blocks, out_err, under, over, primes;
    rs_s32 last_out_rc;
    rs_u32 dly_w;
    float  rfrac;          /* parte fraccionaria de la lectura del anillo */
    float  err_avg;        /* llenado del anillo menos el objetivo, promediado (frames) */
    float  step;           /* velocidad de lectura actual (1 = normal) */
    float  integ;          /* parte integral del control de velocidad */
    float  fade;           /* 0..1 */
    float  vol;            /* volumen aplicado (persigue a master*duck sin saltos) */
    float  last[RS_NCH];   /* ultimo frame enviado (para el fundido al cortarse) */
    float  peak[RS_NCH];   /* pico del ultimo segundo por indice fisico */
    float  peak_in;        /* pico de la captura en el ultimo segundo */
    float  lp1, lp2;       /* paso bajo del LFE */
    float  osc_c, osc_s;   /* oscilador del tono de prueba */
    rs_u32 chime_left;
    rs_u32 bad_in, bad_out;   /* muestras invalidas (NaN, infinito o basura) frenadas al capturar y al sacar */
    rs_u32 rblk;           /* bloques armados */
    rs_u32 lat_extra;      /* margen que se suma solo a `latency` cuando hay microcortes (frames) */
    rs_u32 under_at;       /* bloque del ultimo faltante, y del ultimo cambio de lat_extra */
    rs_u32 lat_at;
    rs_u32 jitters;        /* faltantes cortos (el juego entrego tarde), no pausas */

    /* ---- vibracion del mando (v5) ---- */
    rs_u64 fn_vib;         /* scePadSetVibration (payload) */
    rs_u64 vib_entry;      /* VA de vib_hook, para el GOT del juego (la escribe el codigo) */
    rs_u32 vib_on;         /* payload: 1 = vibrar con la musica */
    float  vib_gain;       /* payload: 0..1 */
    rs_s32 pad_handle;     /* payload: handle del mando 0 del juego (<=0 = todavia no) */
    rs_u32 vthr_flag;      /* RS_THR_* del hilo del mando */
    rs_u32 rumble;         /* 0..255, lo que pide la musica ahora */
    rs_u32 game_vib;       /* lo ultimo que pidio el juego: grande | chico << 8 */
    rs_u32 vib_calls;      /* veces que el juego llamo a scePadSetVibration */
    rs_u32 vib_sent;       /* veces que la mandamos nosotros */
    rs_u32 vib_err;        /* errores seguidos */
    rs_s32 vib_rc;
    float  venv, vavg, vmax;   /* envolvente del grave: rapida, promedio y maximo reciente */
};

#define RS_VERSION 5u
#define RS_TAG "RSURBLK1"

#endif
