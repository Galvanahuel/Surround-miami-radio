/* Surround Test - lector minimo de WebM/Matroska: los paquetes de la primera
 * pista de audio Opus, leidos en orden (sirve igual del disco que de la red).
 * RFC 8794 (EBML) y RFC 9559 (Matroska). Es el formato en que YouTube manda el
 * Opus. Todo largo que viene del archivo se controla antes de usarlo.
 */
#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "io.h"

#define WEBM_MAX_ELEM (16u << 20)
#define WEBM_UNKNOWN  UINT64_MAX

typedef struct {
    uint8_t  *b;                /* el paquete actual */
    size_t    n, cap;
    uint8_t   head[64];         /* CodecPrivate: el OpusHead */
    unsigned  head_n;
    uint64_t  track;
    double    seconds;          /* 0 = desconocido */
    char      codec[24];
} webm_t;

static inline void webm_free(webm_t *w) { free(w->b); w->b = NULL; w->n = w->cap = 0; }

/* Un numero EBML. Con 'id' se conserva el bit marcador. Devuelve los bytes, 0 = error. */
static inline int webm_num(const uint8_t *p, size_t n, int id, uint64_t *out) {
    if (!n || !p[0]) return 0;
    int len = 1;
    uint8_t mask = 0x80;
    while (!(p[0] & mask)) mask >>= 1, len++;
    if ((size_t)len > n || (id && len > 4)) return 0;
    uint64_t v = id ? p[0] : (uint64_t)(p[0] & (mask - 1));
    int ones = (p[0] & (mask - 1)) == mask - 1;
    for (int i = 1; i < len; i++) { v = v << 8 | p[i]; ones &= p[i] == 0xFF; }
    *out = !id && ones ? WEBM_UNKNOWN : v;
    return len;
}

/* Lo mismo, leyendo del archivo. */
static inline int webm_ionum(io_t *io, int id, uint64_t *out) {
    uint8_t h[8];
    if (io_read(io, h, 1) != 1 || !h[0]) return 0;
    int len = 1;
    for (uint8_t m = 0x80; !(h[0] & m); m >>= 1) len++;
    if (len > 1 && io_read(io, h + 1, (size_t)len - 1) != (size_t)len - 1) return 0;
    return webm_num(h, (size_t)len, id, out);
}

static inline uint64_t webm_uint(const uint8_t *p, size_t n) {
    uint64_t v = 0;
    for (size_t i = 0; i < n && i < 8; i++) v = v << 8 | p[i];
    return v;
}

static inline double webm_float(const uint8_t *p, size_t n) {
    if (n == 4) { uint32_t u = (uint32_t)webm_uint(p, 4); float f; memcpy(&f, &u, 4); return f; }
    if (n == 8) { uint64_t u = webm_uint(p, 8); double d; memcpy(&d, &u, 8); return d; }
    return 0;
}

/* Recorre los elementos de [p, p+n). */
typedef struct { const uint8_t *p, *end; uint64_t id; const uint8_t *b; size_t bn; } webm_it;
static inline int webm_step(webm_it *it) {
    uint64_t size;
    int a = webm_num(it->p, (size_t)(it->end - it->p), 1, &it->id);
    if (!a) return 0;
    int c = webm_num(it->p + a, (size_t)(it->end - it->p) - (size_t)a, 0, &size);
    if (!c) return 0;
    it->b = it->p + a + c;
    if (size > (uint64_t)(it->end - it->b)) return 0;
    it->bn = (size_t)size;
    it->p = it->b + size;
    return 1;
}

static inline void webm_info(webm_t *w, const uint8_t *b, size_t n) {
    double scale = 1000000, dur = 0;
    webm_it it = { b, b + n, 0, NULL, 0 };
    while (webm_step(&it)) {
        if (it.id == 0x2AD7B1) scale = (double)webm_uint(it.b, it.bn);
        else if (it.id == 0x4489) dur = webm_float(it.b, it.bn);
    }
    const double s = dur * scale / 1e9;
    if (s > 0 && s < 1e7) w->seconds = s;
}

static inline void webm_tracks(webm_t *w, const uint8_t *b, size_t n) {
    webm_it it = { b, b + n, 0, NULL, 0 };
    while (webm_step(&it)) {
        if (it.id != 0xAE) continue;                                /* TrackEntry */
        uint64_t num = 0, type = 0;
        const uint8_t *priv = NULL;
        size_t privn = 0;
        char codec[24] = "";
        webm_it t = { it.b, it.b + it.bn, 0, NULL, 0 };
        while (webm_step(&t)) {
            if (t.id == 0xD7) num = webm_uint(t.b, t.bn);
            else if (t.id == 0x83) type = webm_uint(t.b, t.bn);
            else if (t.id == 0x63A2) { priv = t.b; privn = t.bn; }
            else if (t.id == 0x86) {
                size_t k = t.bn < sizeof codec - 1 ? t.bn : sizeof codec - 1;
                memcpy(codec, t.b, k);
                codec[k] = 0;
            }
        }
        if (type != 2 || w->track) continue;                        /* la primera de audio */
        memcpy(w->codec, codec, sizeof codec);
        if (strcmp(codec, "A_OPUS") != 0 || !priv || privn > sizeof w->head) continue;
        memcpy(w->head, priv, privn);
        w->head_n = (unsigned)privn;
        w->track = num;
    }
}

/* Avanza hasta el siguiente paquete de la pista (o, si 'tracks', hasta haber
 * leido la lista de pistas). 1 = ok, 0 = se termino o esta roto. */
static inline int webm_next(webm_t *w, io_t *io, int tracks) {
    for (;;) {
        uint64_t id, size;
        if (!webm_ionum(io, 1, &id) || !webm_ionum(io, 0, &size)) return 0;
        /* contenedores en los que se entra: Segment, Cluster, BlockGroup */
        if (id == 0x18538067 || id == 0x1F43B675 || id == 0xA0) continue;
        if (size == WEBM_UNKNOWN) return 0;
        const int info = id == 0x1549A966, trk = id == 0x1654AE6B, blk = id == 0xA3 || id == 0xA1;
        if (!info && !trk && !blk) {
            if (size > INT64_MAX / 2 || io_seek(io, (int64_t)size, SEEK_CUR) != 0) return 0;
            continue;
        }
        if (size > WEBM_MAX_ELEM) return 0;
        if (size > w->cap) {
            uint8_t *b = realloc(w->b, (size_t)size);
            if (!b) return 0;
            w->b = b;
            w->cap = (size_t)size;
        }
        if (size && io_read(io, w->b, (size_t)size) != size) return 0;
        if (info) webm_info(w, w->b, (size_t)size);
        else if (trk) { webm_tracks(w, w->b, (size_t)size); if (tracks) return 1; }
        else if (!tracks) {
            uint64_t num;
            const int k = webm_num(w->b, (size_t)size, 0, &num);
            /* pista, 2 bytes de tiempo y banderas (el "lacing" no se usa con Opus) */
            if (!k || num != w->track || size < (uint64_t)k + 4 || (w->b[k + 2] & 0x06)) continue;
            w->n = (size_t)size - (size_t)k - 3;
            memmove(w->b, w->b + k + 3, w->n);
            return 1;
        }
    }
}
