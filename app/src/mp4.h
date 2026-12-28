/* Surround Test - lector minimo de MP4/M4A: ubica los paquetes AAC de la
 * primera pista de audio. ISO/IEC 14496-12 (cajas) y 14496-14 (esds).
 *
 * Sirve para los M4A comunes (moov al principio o al final) y para los
 * fragmentados (moof), que es como los manda YouTube. De la red (io->net) los
 * fragmentos se leen de a uno, a medida que hacen falta (mp4_more).
 * Todo lo que se lee del archivo se controla contra el largo de su caja.
 */
#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "io.h"

typedef struct { uint64_t off; uint32_t size; } mp4_sample;

typedef struct {
    mp4_sample *s;
    uint32_t    n, cap;
    uint8_t     asc[64];        /* AudioSpecificConfig, para el decodificador */
    unsigned    asc_n;
    double      seconds;        /* 0 = desconocido */
    uint32_t    track_id, trex_size;
    char        codec[5];
    uint64_t    at;             /* la proxima caja sin leer */
    int         found;          /* ya aparecio la pista de audio */
} mp4_t;

#define MP4_MAX_BOX     (64u << 20)     /* un moov o moof mas grande no es musica */
#define MP4_MAX_SAMPLES 4000000u        /* mas de 20 horas de AAC */

static inline uint32_t mp4_u32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static inline uint64_t mp4_u64(const uint8_t *p) { return (uint64_t)mp4_u32(p) << 32 | mp4_u32(p + 4); }

static inline void mp4_free(mp4_t *m) { free(m->s); m->s = NULL; m->n = m->cap = 0; }

static inline int mp4_add(mp4_t *m, uint64_t off, uint32_t size) {
    if (m->n == m->cap) {
        if (m->n >= MP4_MAX_SAMPLES) return -1;
        uint32_t cap = m->cap ? m->cap * 2 : 4096;
        mp4_sample *s = realloc(m->s, sizeof *s * cap);
        if (!s) return -1;
        m->s = s, m->cap = cap;
    }
    m->s[m->n].off = off;
    m->s[m->n++].size = size;
    return 0;
}

/* Recorre las cajas de [p, end). Devuelve 1 y deja el contenido en *b, *bn. */
typedef struct { const uint8_t *p, *end; char type[5]; const uint8_t *b; size_t bn; } mp4_it;
static inline int mp4_step(mp4_it *it) {
    size_t left = (size_t)(it->end - it->p), head = 8;
    if (left < 8) return 0;
    uint64_t size = mp4_u32(it->p);
    memcpy(it->type, it->p + 4, 4);
    it->type[4] = 0;
    if (size == 1) {
        if (left < 16) return 0;
        size = mp4_u64(it->p + 8);
        head = 16;
    } else if (size == 0) size = left;
    if (size < head || size > left) return 0;
    it->b = it->p + head;
    it->bn = (size_t)size - head;
    it->p += size;
    return 1;
}
static inline const uint8_t *mp4_find(const uint8_t *p, size_t n, const char *type, size_t *bn) {
    mp4_it it = { p, p + n, "", NULL, 0 };
    while (mp4_step(&it)) if (!memcmp(it.type, type, 4)) { *bn = it.bn; return it.b; }
    *bn = 0;
    return NULL;
}

/* Un descriptor de esds: etiqueta y largo de 7 bits por byte. */
static inline const uint8_t *mp4_desc(const uint8_t **p, const uint8_t *end, int *tag, size_t *n) {
    if (end - *p < 2) return NULL;
    *tag = *(*p)++;
    size_t len = 0;
    for (int i = 0; i < 4 && *p < end; i++) {
        uint8_t c = *(*p)++;
        len = len << 7 | (c & 0x7F);
        if (!(c & 0x80)) break;
    }
    if (len > (size_t)(end - *p)) len = (size_t)(end - *p);
    const uint8_t *b = *p;
    *n = len;
    *p += len;
    return b;
}

static inline void mp4_esds(mp4_t *m, const uint8_t *b, size_t bn) {
    if (bn < 4) return;
    const uint8_t *p = b + 4, *end = b + bn;
    int tag;
    size_t n;
    const uint8_t *es = mp4_desc(&p, end, &tag, &n);
    if (!es || tag != 3 || n < 3) return;
    const uint8_t *q = es + 3, *qe = es + n;
    const uint8_t fl = es[2];
    if (fl & 0x80) q += 2;
    if (fl & 0x40) { if (q >= qe) return; q += 1 + *q; }
    if (fl & 0x20) q += 2;
    if (q >= qe) return;
    const uint8_t *dc = mp4_desc(&q, qe, &tag, &n);
    if (!dc || tag != 4 || n < 13) return;
    if (dc[0] != 0x40 && dc[0] != 0x66 && dc[0] != 0x67 && dc[0] != 0x68) return;   /* no es AAC */
    q = dc + 13, qe = dc + n;
    const uint8_t *asc = mp4_desc(&q, qe, &tag, &n);
    if (!asc || tag != 5 || n < 2) return;
    m->asc_n = n < sizeof m->asc ? (unsigned)n : (unsigned)sizeof m->asc;
    memcpy(m->asc, asc, m->asc_n);
}

/* stsd: el codec y, si es AAC, su configuracion. */
static inline void mp4_stsd(mp4_t *m, const uint8_t *b, size_t bn) {
    if (bn < 8) return;
    mp4_it it = { b + 8, b + bn, "", NULL, 0 };
    if (!mp4_step(&it)) return;
    memcpy(m->codec, it.type, 5);
    if (memcmp(it.type, "mp4a", 4) != 0 || it.bn < 28) return;
    /* SoundDescription de QuickTime: las versiones 1 y 2 traen mas campos */
    const unsigned ver = (unsigned)it.b[8] << 8 | it.b[9];
    size_t head = 28 + (ver == 1 ? 16u : ver == 2 ? 36u : 0u), n;
    if (it.bn < head) return;
    const uint8_t *e = mp4_find(it.b + head, it.bn - head, "esds", &n);
    if (!e) {
        const uint8_t *w = mp4_find(it.b + head, it.bn - head, "wave", &n);
        if (w) e = mp4_find(w, n, "esds", &n);
    }
    if (e) mp4_esds(m, e, n);
}

/* stbl: con stsc, stsz y stco/co64 se arma la lista de paquetes. */
static inline int mp4_stbl(mp4_t *m, const uint8_t *b, size_t bn) {
    size_t nsc, nsz, nco;
    const uint8_t *sc = mp4_find(b, bn, "stsc", &nsc), *sz = mp4_find(b, bn, "stsz", &nsz);
    const uint8_t *co = mp4_find(b, bn, "stco", &nco);
    unsigned w = 4;
    if (!co) { co = mp4_find(b, bn, "co64", &nco); w = 8; }
    if (!sc || !sz || !co || nsc < 8 || nsz < 12 || nco < 8) return 0;    /* fragmentado: sin tablas */
    uint32_t runs = mp4_u32(sc + 4), chunks = mp4_u32(co + 4);
    const uint32_t fixed = mp4_u32(sz + 4);
    uint32_t total = mp4_u32(sz + 8);
    if (runs > (nsc - 8) / 12) runs = (uint32_t)((nsc - 8) / 12);
    if (chunks > (nco - 8) / w) chunks = (uint32_t)((nco - 8) / w);
    if (!fixed && total > (nsz - 12) / 4) total = (uint32_t)((nsz - 12) / 4);
    uint32_t i = 0, r = 0;
    for (uint32_t c = 0; c < chunks && i < total && runs; c++) {
        while (r + 1 < runs && mp4_u32(sc + 8 + 12 * (size_t)(r + 1)) <= c + 1) r++;
        const uint32_t per = mp4_u32(sc + 8 + 12 * (size_t)r + 4);
        uint64_t off = w == 8 ? mp4_u64(co + 8 + 8 * (size_t)c) : mp4_u32(co + 8 + 4 * (size_t)c);
        for (uint32_t k = 0; k < per && i < total; k++, i++) {
            const uint32_t size = fixed ? fixed : mp4_u32(sz + 12 + 4 * (size_t)i);
            if (mp4_add(m, off, size) != 0) return -1;
            off += size;
        }
    }
    return 0;
}

/* Devuelve 1 si la pista es de audio (y la carga), 0 si no, -1 sin memoria. */
static inline int mp4_trak(mp4_t *m, const uint8_t *b, size_t bn) {
    size_t n, nmd, nmi, nst;
    const uint8_t *mdia = mp4_find(b, bn, "mdia", &nmd);
    if (!mdia) return 0;
    const uint8_t *h = mp4_find(mdia, nmd, "hdlr", &n);
    if (!h || n < 12 || memcmp(h + 8, "soun", 4) != 0) return 0;
    const uint8_t *minf = mp4_find(mdia, nmd, "minf", &nmi);
    const uint8_t *stbl = minf ? mp4_find(minf, nmi, "stbl", &nst) : NULL;
    if (!stbl) return 0;
    h = mp4_find(b, bn, "tkhd", &n);
    if (h && n >= 24) m->track_id = mp4_u32(h + (h[0] == 1 ? 20 : 12));
    h = mp4_find(mdia, nmd, "mdhd", &n);
    if (h && n >= 20) {
        const int v1 = h[0] == 1 && n >= 32;
        const uint32_t ts = mp4_u32(h + (v1 ? 20 : 12));
        const uint64_t dur = v1 ? mp4_u64(h + 24) : mp4_u32(h + 16);
        if (ts && dur != UINT32_MAX && dur != UINT64_MAX) m->seconds = (double)dur / ts;
    }
    h = mp4_find(stbl, nst, "stsd", &n);
    if (h) mp4_stsd(m, h, n);
    return mp4_stbl(m, stbl, nst) != 0 ? -1 : 1;
}

/* moof: los paquetes de un fragmento. 'at' es la posicion de la caja moof. */
static inline int mp4_moof(mp4_t *m, const uint8_t *b, size_t bn, uint64_t at) {
    mp4_it it = { b, b + bn, "", NULL, 0 };
    while (mp4_step(&it)) {
        if (memcmp(it.type, "traf", 4) != 0) continue;
        size_t n;
        const uint8_t *h = mp4_find(it.b, it.bn, "tfhd", &n);
        if (!h || n < 8 || mp4_u32(h + 4) != m->track_id) continue;
        const uint32_t fl = mp4_u32(h) & 0xFFFFFF;
        size_t o = 8;
        uint64_t base = at;
        uint32_t def = m->trex_size;
        if (fl & 1) { if (n < o + 8) continue; base = mp4_u64(h + o); o += 8; }
        if (fl & 2) o += 4;
        if (fl & 8) o += 4;
        if (fl & 0x10) { if (n < o + 4) continue; def = mp4_u32(h + o); }
        uint64_t off = base;
        mp4_it tr = { it.b, it.b + it.bn, "", NULL, 0 };
        while (mp4_step(&tr)) {
            if (memcmp(tr.type, "trun", 4) != 0 || tr.bn < 8) continue;
            const uint32_t tf = mp4_u32(tr.b) & 0xFFFFFF, cnt = mp4_u32(tr.b + 4);
            size_t q = 8;
            if (tf & 1) { if (tr.bn < q + 4) break; off = base + (uint64_t)(int64_t)(int32_t)mp4_u32(tr.b + q); q += 4; }
            if (tf & 4) q += 4;
            const size_t rec = 4u * (!!(tf & 0x100) + !!(tf & 0x200) + !!(tf & 0x400) + !!(tf & 0x800));
            for (uint32_t i = 0; i < cnt; i++, q += rec) {
                if (tr.bn < q + rec) break;
                const uint32_t size = tf & 0x200 ? mp4_u32(tr.b + q + (tf & 0x100 ? 4 : 0)) : def;
                if (mp4_add(m, off, size) != 0) return -1;
                off += size;
            }
        }
    }
    return 0;
}

/* Lee cajas desde m->at y agrega sus paquetes. Con 'one' vuelve apenas hay
 * alguno; sin 'one', recorre todo el archivo. 0 = ok (aunque no haya mas).
 * Antes de volver deja m->at pasando el mdat: despues de leer los paquetes ya
 * no se puede ir a buscar su comienzo, si es una transmision. */
static inline int mp4_scan(mp4_t *m, io_t *io, int one) {
    for (;;) {
        const int ready = one && m->n;
        uint8_t h[16];
        const uint64_t at = m->at;
        if (io_seek(io, (int64_t)at, SEEK_SET) != 0 || io_read(io, h, 8) != 8) break;
        uint64_t size = mp4_u32(h), head = 8;
        if (size == 1) {
            if (io_read(io, h + 8, 8) != 8) break;
            size = mp4_u64(h + 8);
            head = 16;
        }
        if (size < head || at + size < at) break;   /* 0 = hasta el final: siempre es el mdat */
        if (ready) {
            if (!memcmp(h + 4, "mdat", 4)) m->at = at + size;
            break;
        }
        const int moov = !memcmp(h + 4, "moov", 4), moof = !memcmp(h + 4, "moof", 4);
        if ((moov && !m->found) || (moof && m->found)) {
            if (size > MP4_MAX_BOX) break;
            const size_t bn = (size_t)(size - head);
            uint8_t *b = malloc(bn ? bn : 1);
            if (!b || io_read(io, b, bn) != bn) { free(b); break; }
            int rc = 0;
            if (moov) {
                mp4_it it = { b, b + bn, "", NULL, 0 };
                while (!m->found && mp4_step(&it))
                    if (!memcmp(it.type, "trak", 4)) {
                        rc = mp4_trak(m, it.b, it.bn);
                        if (rc < 0) break;
                        m->found = rc;
                    }
                size_t n, nx;
                const uint8_t *mvex = mp4_find(b, bn, "mvex", &n);
                mp4_it x = { mvex, mvex ? mvex + n : NULL, "", NULL, 0 };
                while (mvex && mp4_step(&x))
                    if (!memcmp(x.type, "trex", 4) && x.bn >= 24 && mp4_u32(x.b + 4) == m->track_id)
                        m->trex_size = mp4_u32(x.b + 16);
                const uint8_t *mehd = mvex ? mp4_find(mvex, n, "mehd", &nx) : NULL;
                const uint8_t *mvhd = mp4_find(b, bn, "mvhd", &n);
                if (m->found && m->seconds <= 0 && mehd && nx >= 8 && mvhd && n >= 24) {
                    const uint32_t ts = mp4_u32(mvhd + (mvhd[0] == 1 ? 20 : 12));
                    const uint64_t dur = mehd[0] == 1 && nx >= 12 ? mp4_u64(mehd + 4) : mp4_u32(mehd + 4);
                    if (ts) m->seconds = (double)dur / ts;
                }
            } else {
                rc = mp4_moof(m, b, bn, at);
            }
            free(b);
            if (rc < 0) return -1;
        }
        m->at = at + size;
    }
    return 0;
}

/* El siguiente fragmento, cuando se acabaron los paquetes. 0 = no hay mas. */
static inline int mp4_more(mp4_t *m, io_t *io) {
    m->n = 0;
    return mp4_scan(m, io, 1) == 0 && m->n > 0;
}

static inline int mp4_open(mp4_t *m, io_t *io, char *err, int errlen) {
    memset(m, 0, sizeof *m);
    if (mp4_scan(m, io, io->net) != 0) { snprintf(err, (size_t)errlen, "sin memoria para el indice del M4A"); return -1; }
    if (!m->found) { snprintf(err, (size_t)errlen, "el MP4/M4A no tiene una pista de audio que se pueda leer"); return -1; }
    if (!memcmp(m->codec, "alac", 4)) {
        snprintf(err, (size_t)errlen, "es un M4A sin perdida (ALAC), no soportado: convertilo a FLAC");
        return -1;
    }
    if (!memcmp(m->codec, "enca", 4) || !memcmp(m->codec, "drms", 4)) {
        snprintf(err, (size_t)errlen, "es un M4A protegido (DRM): no se puede reproducir");
        return -1;
    }
    if (!m->asc_n || !m->n) {
        snprintf(err, (size_t)errlen, "M4A con un codec no soportado (%s)", m->codec);
        return -1;
    }
    return 0;
}
