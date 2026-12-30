/* Surround Test - radios de internet y videos de YouTube.
 *
 * Tres partes:
 *  - net/ (C++, libcurl): busca y abre las fuentes; entrega un io_t;
 *  - stream.c: un hilo que decodifica por adelantado a un buffer de varios
 *    segundos, y que se reconecta si una radio se corta;
 *  - audio.c lee ese buffer en lugar de un archivo, asi que la mezcla, las
 *    ganancias, el mapa y el altavoz del mando son los de siempre.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "io.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { OL_NONE, OL_YOUTUBE, OL_RADIO, OL_URL };

typedef struct {
    int  kind;              /* OL_* */
    char ref[700];          /* id del video, o la direccion del audio */
    char title[160];
    char sub[96];           /* canal, o pais y calidad de la radio */
    int  len_s;             /* 0 = no se sabe */
    int  live;              /* YouTube: es una transmision en vivo */
} ol_item_t;

/* ------------------------------------------------ abrir una fuente (net/) */

typedef struct {
    int  (*cancelled)(void *ctx);                   /* 1 = ya no hace falta: volver */
    void (*title)(void *ctx, const char *title);    /* lo que suena ahora, si la fuente lo dice */
    void  *ctx;
    int    plain;                                   /* 1 = sin los formatos 5.1 (el decodificador no pudo) */
} net_ctx_t;

/* Abre la fuente y deja en 'what' de donde sale ("YouTube, itag 251"). En
 * *endless queda 1 si es una transmision (al cortarse hay que reconectar).
 * NULL = error, con el motivo en err. */
io_t *net_open(const ol_item_t *item, const net_ctx_t *ctx, int *endless,
               char *what, size_t whatn, char *err, size_t errn);

void net_start(void);        /* una sola vez, antes que nada de esto */

/* ---------------------------------------------------- busquedas (net/) */

enum { Q_YOUTUBE, Q_RADIO_NAME, Q_RADIO_TAG, Q_RADIO_COUNTRY, Q_RADIO_TOP, Q_LINK };
#define OL_MAX_RESULTS 300

/* YouTube no le da audio a esta conexion por ahora. Es el error de st_status_t:
 * con los otros temas de la lista pasaria lo mismo, asi que no se prueban. */
#define OL_BLOCKED "YouTube frenó esta conexión y pide iniciar sesión. Probá más tarde."

/* Lanza la busqueda en segundo plano (reemplaza a la anterior). */
void ol_search(int what, const char *text, const char *heading);

typedef struct {
    int      busy;
    unsigned gen;           /* cambia cada vez que cambia la lista */
    int      n;
    int      direct;        /* Q_LINK: era una sola cosa, reproducirla ya */
    char     heading[128];
    char     err[160];
} ol_search_t;
/* Copia el estado y, si 'items' no es NULL, los resultados. */
void ol_results(ol_search_t *s, ol_item_t *items, int max);

/* ------------------------------------------------ reproduccion (stream.c) */

enum { ST_IDLE, ST_OPENING, ST_BUFFERING, ST_PLAYING, ST_RECONNECTING, ST_ENDED, ST_ERROR };

typedef struct {
    int       state;        /* ST_* */
    unsigned  gen;          /* numero de pedido: cambia con cada st_play */
    ol_item_t item;
    char      now[160];     /* titulo que manda la radio, si manda */
    char      info[96];     /* "48000 Hz, 2 can., Opus" */
    char      what[64];
    char      err[160];
    double    pos_s, len_s, buffer_s;
    unsigned  cuts;         /* veces que se vacio el buffer */
} st_status_t;

int  st_start(void);                        /* lanza el hilo; 0 = ok */
void st_play(const ol_item_t *item);
void st_stop(void);
void st_get(st_status_t *s);
const char *st_state_name(int state);

/* Para el hilo de audio: nunca espera. Devuelve los frames entregados (de 48
 * kHz) y los canales en *ch; 0 = todavia no hay (cargando, o termino). */
unsigned st_read(float *out, unsigned frames, int *ch);

#ifdef __cplusplus
}
#endif
