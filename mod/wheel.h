/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Opciones del mod dentro del juego, en la rueda de radio.
 *
 * Con la rueda abierta en un vehiculo:
 *   triangulo            siguiente volumen (Bajo, Normal, Alto, Maximo)
 *   cuadrado             mezcla: todos los parlantes / envolvente
 *   cuadrado, mantenido  vibracion si / no
 * y debajo del nombre de cada emisora se ve como esta cada cosa.
 *
 * Todo se hace desde el payload, sin codigo nuevo en el juego:
 *  - Rueda abierta y botones: solo lecturas (el radio manager y el mando 0).
 *  - Textos: el nombre de una emisora es un objeto {vtable, const char *}. Se le cambia el
 *    puntero (una escritura de 8 bytes) por un texto nuestro que empieza con el nombre
 *    original, y se devuelve al bajar del vehiculo. Los punteros originales quedan
 *    anotados en nuestro bloque: si el payload muere, el siguiente los devuelve.
 *  - Refresco: la rueda arma la etiqueta cuando cambia la seleccion. Para que un cambio se
 *    vea sin moverla, se le repite el aviso "se eligio esta emisora", el que ya eligio.
 *
 * Los datos del juego, la busqueda de textos (text_store.cpp), el refresco
 * (wheel_refresh.cpp) y sus reglas de seguridad son de ZackBeal/radio305-ps5
 * (GPL-3.0-or-later, Copyright (C) 2026 ZackBeal), que los probo en consola con esta
 * version del juego; aca estan pasados a C y adaptados. Los botones y sus simbolos en
 * pantalla, de tepaseointenso/miami-ytradio (GPL-3.0).
 *
 * No toca memoria directamente, asi se prueba en la PC (tests/wheel_test.c). Quien lo
 * incluye define antes:
 *   static int gm_rd(uint64_t va, void *dst, size_t n);        lee memoria del juego
 *   static int gm_wr(uint64_t va, const void *src, size_t n);  escribe EXACTAMENTE n bytes
 *   static void L(const char *fmt, ...);
 */
#ifndef RS_WHEEL_H
#define RS_WHEEL_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* direcciones relativas al modulo (01.002.001, export de firmas de radio305) */
#define WH_RVA_PAD0     0xE063630ull
#define WH_PAD_HELD     0x30u
#define WH_PAD_HANDLE   0x5B0u
#define WH_RVA_CB_VT    0xA2EE5A8ull     /* clase del aviso que registra la rueda abierta */
#define WH_RVA_TEXT_VT  0xA3B7D20ull     /* clase de los textos */
#define WH_RVA_TS_POOL  0xE76B238ull
#define WH_RVA_TS_STRD  0xE76B240ull
#define WH_RVA_TS_CNT   0xE76B244ull
#define WH_RVA_TS_BITS  0xE76B258ull
#define WH_RVA_EVENTS   0xE7688E0ull     /* cola de avisos de los scripts */
/* campos */
#define WH_MGR_LIST     0x40u
#define WH_MGR_WHEEL    0x964u           /* cuantas emisoras muestra la rueda */
#define WH_MGR_CB       0xD88u           /* {u32 cap, u32 n, u64 entradas} */
#define WH_ST_ASSET     0x368u
#define WH_ASSET_HASH   0x8u
#define WH_HIDDEN       0xFD094486u      /* la emisora oculta: es de los otros mods de radio */

#define WH_BTN_TRI      0x10u
#define WH_BTN_SQ       0x80u
#define WH_HOLD_S       0.8

#define WH_MAX          40u              /* emisoras */
#define WH_TXT          0x100u           /* bytes por texto; dos por emisora */
#define WH_OFF_LOG      0x6000u          /* anotaciones, despues de los textos */
#define WH_MAGIC        0x58545352u      /* "RSTX" */
#define WH_STORES       65536u

enum { WH_NONE, WH_VOL, WH_MIX, WH_VIB };

struct wh_queue { uint32_t key, key_hi, cap, count, head, tail; uint64_t ring; };
struct wh_event { uint32_t id, index; uint64_t list; uint32_t zero, arg; };
#define WH_LISTENER  0x2C790E9Cu
#define WH_SELECT    0x984750E7u
#define WH_RADIOLIST 0x25F3C684u

struct wh_station {
    uint64_t station, obj, orig;
    uint32_t hash, gen;          /* gen: version del texto que tiene escrita */
    int      state;              /* 0 buscar, 1 encontrado, 2 no esta */
    int      which;              /* cual de sus dos textos esta en uso */
    char     name[96];
};

struct wh_scan {
    int      running, at;        /* at: emisora que se busca */
    uint32_t next, count, stride;
    uint64_t pool;
    uint8_t  bits[WH_STORES / 8];
};

struct wheel {
    uint64_t base, area;         /* modulo del juego y lugar de los textos en nuestro bloque */
    int      on;                 /* textos puestos */
    struct wh_station s[WH_MAX];
    unsigned n, cur;
    uint64_t list[WH_MAX];
    unsigned nlist;
    char     opts[160];
    uint32_t gen;
    double   next_list, next_miss;
    uint32_t hint[4];            /* donde aparecieron otros nombres */
    unsigned nhint;
    struct wh_scan scan;
    /* botones */
    int      open, armed;
    uint32_t held;
    double   open_t, sq_t;
    int      sq_done;
    /* refresco */
    uint64_t slot, table;
    uint32_t buckets, bucket;
    struct wh_queue last;
    int      pending, sent, off;
    double   quiet_t, pad_t, sent_t;
    uint32_t head0, sent_index, fails, served;
};

static inline void wheel_reset(struct wheel *w, uint64_t base, uint64_t area) {
    memset(w, 0, sizeof *w);
    w->base = base, w->area = area, w->gen = 1, w->sent_t = -10;
}

/* ------------------------------------------------------------------- textos */

static int wh_ours(const struct wheel *w, uint64_t p) { return p >= w->area && p < w->area + WH_MAX * 2 * WH_TXT; }
static uint64_t wh_buf(const struct wheel *w, unsigned i, int which) {
    return w->area + (uint64_t)(i * 2 + (unsigned)which) * WH_TXT;
}

/* El objeto sigue siendo un texto? Deja su puntero en *p. */
static int wh_text(const struct wheel *w, uint64_t obj, uint64_t *p) {
    uint64_t f[2];
    if (!obj || !gm_rd(obj, f, sizeof f) || f[0] != w->base + WH_RVA_TEXT_VT) return 0;
    *p = f[1];
    return 1;
}

static int wh_note(const struct wheel *w, unsigned i) {
    const uint64_t e[2] = {w->s[i].obj, w->s[i].orig};
    return gm_wr(w->area + WH_OFF_LOG + 16 + i * 16, e, sizeof e);
}

/* Lo que haya quedado de una corrida anterior del payload en este mismo juego. */
static inline void wheel_recover(struct wheel *w) {
    uint32_t h[2] = {0, 0};
    if (!gm_rd(w->area + WH_OFF_LOG, h, sizeof h) || h[0] != WH_MAGIC || h[1] > WH_MAX) h[1] = 0;
    int back = 0;
    for (unsigned i = 0; i < h[1]; i++) {
        uint64_t e[2], p;
        if (gm_rd(w->area + WH_OFF_LOG + 16 + i * 16, e, sizeof e) && e[0] && e[1] && !wh_ours(w, e[1]) &&
            wh_text(w, e[0], &p) && wh_ours(w, p) && gm_wr(e[0] + 8, &e[1], 8)) back++;
    }
    if (back) L("rueda: devolvi %d nombres de emisoras que habia dejado una corrida anterior", back);
    static const uint8_t zero[16 + WH_MAX * 16];
    const uint32_t nh[2] = {WH_MAGIC, WH_MAX};
    gm_wr(w->area + WH_OFF_LOG, zero, sizeof zero);
    gm_wr(w->area + WH_OFF_LOG, nh, sizeof nh);
}

/* Todos los nombres como estaban. */
static inline void wheel_restore(struct wheel *w) {
    for (unsigned i = 0; i < w->n; i++) {
        uint64_t p;
        if (w->s[i].state == 1 && w->s[i].orig && wh_text(w, w->s[i].obj, &p) && wh_ours(w, p))
            gm_wr(w->s[i].obj + 8, &w->s[i].orig, 8);
        w->s[i].gen = 0;
    }
    w->on = 0, w->open = 0, w->armed = 0, w->pending = 0;
}

/* Texto de las opciones (lineas separadas con ~n~, el salto de linea del juego). */
static inline void wheel_options(struct wheel *w, const char *opts) {
    if (!strcmp(w->opts, opts)) return;
    snprintf(w->opts, sizeof w->opts, "%s", opts);
    w->gen++;
    if (w->open) w->pending = 1;
}

/* Pone (o corrige) el texto de una emisora. */
static void wh_put(struct wheel *w, unsigned i) {
    struct wh_station *s = &w->s[i];
    uint64_t p;
    if (!wh_text(w, s->obj, &p)) {           /* el juego lo libero: buscarlo de nuevo */
        s->state = 0, s->obj = s->orig = 0, s->gen = 0;
        return;
    }
    const int ours = wh_ours(w, p);
    if (ours && s->gen == w->gen) return;
    if (!ours) {                             /* la primera vez, o el juego lo volvio a poner */
        char nm[sizeof s->name];
        memset(nm, 0, sizeof nm);
        size_t room = 4096 - (p & 4095);     /* sin pasar de pagina: la siguiente puede no existir */
        if (room > sizeof nm - 1) room = sizeof nm - 1;
        if (!p || !gm_rd(p, nm, room) || !nm[0] ||
            (!memchr(nm, 0, room) && (room == sizeof nm - 1 || !gm_rd(p + room, nm + room, sizeof nm - 1 - room) ||
                                      !memchr(nm, 0, sizeof nm - 1)))) { s->state = 2; return; }
        memcpy(s->name, nm, sizeof nm);
        s->orig = p;
        if (!wh_note(w, i)) return;          /* sin anotarlo no se toca */
    } else if (!s->orig) return;
    char t[WH_TXT];
    memset(t, 0, sizeof t);
    snprintf(t, sizeof t, "%s~n~%s", s->name, w->opts);
    /* Primero el texto que nadie mira, despues el puntero. La rueda abierta se queda con el
     * puntero que leyo, asi que el otro tambien se actualiza (el ultimo byte siempre es 0). */
    const int spare = !s->which;
    const uint64_t to = wh_buf(w, i, spare);
    if (!gm_wr(to, t, sizeof t) || !wh_text(w, s->obj, &p) || !gm_wr(s->obj + 8, &to, 8)) return;
    gm_wr(wh_buf(w, i, s->which), t, sizeof t);
    s->which = spare, s->gen = w->gen;
}

/* Busca un texto por su clave en un deposito (tabla hash de grupos de 16). */
static uint64_t wh_in_store(const struct wheel *w, uint32_t idx, uint32_t hash) {
    const struct wh_scan *c = &w->scan;
    uint64_t store = 0, table = 0, groups = 0, p;
    uint32_t ng = 0;
    if (!gm_rd(c->pool + (uint64_t)idx * c->stride, &store, 8) || !store || !gm_rd(store, &table, 8) || !table ||
        !gm_rd(table, &ng, 4) || !ng || ng > 0x10000 || (ng & (ng - 1)) || !gm_rd(table + 8, &groups, 8) || !groups)
        return 0;
    uint32_t g = (hash >> 7) & (ng - 1);
    for (uint32_t k = 0; k < ng && k < 64; k++, g = (g + 1) & (ng - 1)) {
        uint8_t b[0x110];
        int empty = 0;
        if (!gm_rd(groups + (uint64_t)g * sizeof b, b, sizeof b)) return 0;
        for (int i = 0; i < 16; i++) {
            uint32_t key;
            uint64_t obj;
            if (b[i] & 0x80) empty = 1;
            memcpy(&key, b + 0x10 + i * 16, 4);
            memcpy(&obj, b + 0x18 + i * 16, 8);
            if (b[i] == (hash & 0x7F) && key == hash && obj && wh_text(w, obj, &p)) return obj;
        }
        if (empty) return 0;
    }
    return 0;
}

static int wh_pool(struct wheel *w) {
    struct wh_scan *c = &w->scan;
    return gm_rd(w->base + WH_RVA_TS_CNT, &c->count, 4) && gm_rd(w->base + WH_RVA_TS_POOL, &c->pool, 8) &&
           gm_rd(w->base + WH_RVA_TS_STRD, &c->stride, 4) && c->count && c->count <= WH_STORES && c->pool && c->stride &&
           c->stride < 0x1000;
}

static void wh_found(struct wheel *w, int i, uint64_t obj, uint32_t store) {
    w->s[i].obj = obj, w->s[i].state = 1, w->s[i].gen = 0, w->s[i].orig = 0;
    for (unsigned k = 0; k < w->nhint; k++) if (w->hint[k] == store) return;
    if (w->nhint < 4) w->hint[w->nhint++] = store;
}

/* Un pedacito de la busqueda por llamada: el medidor de volumen corre en el mismo hilo. */
static void wh_search(struct wheel *w, double t) {
    struct wh_scan *c = &w->scan;
    if (c->running) {
        for (int k = 0; k < 6 && c->next < c->count; c->next++) {
            if (!(c->bits[c->next >> 3] >> (c->next & 7) & 1)) continue;
            const uint64_t o = wh_in_store(w, c->next, w->s[c->at].hash);
            if (o) { wh_found(w, c->at, o, c->next); c->running = 0; return; }
            k++;
        }
        if (c->next >= c->count) c->running = 0, w->s[c->at].state = 2;
        return;
    }
    if (t >= w->next_miss) {                 /* cada tanto, otra oportunidad a las que no estaban */
        w->next_miss = t + 120;
        for (unsigned i = 0; i < w->n; i++) if (w->s[i].state == 2) w->s[i].state = 0;
    }
    for (unsigned i = 0; i < w->n; i++) {
        if (w->s[i].state) continue;
        if (!wh_pool(w)) return;
        for (unsigned k = 0; k < w->nhint; k++) {
            const uint64_t o = w->hint[k] < c->count ? wh_in_store(w, w->hint[k], w->s[i].hash) : 0;
            if (o) { wh_found(w, (int)i, o, w->hint[k]); return; }
        }
        uint64_t bm = 0;
        if (!gm_rd(w->base + WH_RVA_TS_BITS, &bm, 8) || !bm || !gm_rd(bm, c->bits, (c->count + 7) / 8)) return;
        c->running = 1, c->next = 0, c->at = (int)i;
        return;
    }
}

/* Las emisoras que muestra la rueda. */
static void wh_list(struct wheel *w, uint64_t mgr) {
    uint32_t n = 0;
    uint64_t l[WH_MAX];
    if (!gm_rd(mgr + WH_MGR_WHEEL, &n, 4) || !n || n > WH_MAX || !gm_rd(mgr + WH_MGR_LIST, l, n * 8)) return;
    if (n == w->nlist && !memcmp(l, w->list, n * 8)) return;
    for (unsigned i = 0; i < n; i++) {
        uint64_t asset = 0;
        uint32_t h = 0;
        if (!l[i] || !gm_rd(l[i] + WH_ST_ASSET, &asset, 8) || !asset || !gm_rd(asset + WH_ASSET_HASH, &h, 4) || !h ||
            h == WH_HIDDEN) continue;
        unsigned k = 0;
        while (k < w->n && w->s[k].hash != h) k++;
        if (k == w->n) {
            if (w->n == WH_MAX) continue;
            memset(&w->s[k], 0, sizeof w->s[k]);
            w->s[k].hash = h, w->n++;
        }
        w->s[k].station = l[i];
    }
    memcpy(w->list, l, n * 8), w->nlist = n;
}

/* ----------------------------------------------------------------- refresco */

static int wh_readq(struct wheel *w, struct wh_queue *q) {
    return w->slot && gm_rd(w->slot, q, sizeof *q) && q->key == WH_LISTENER && q->cap && q->cap <= 64 && q->head < q->cap &&
           q->tail < q->cap && q->count <= q->cap && q->ring;
}

static void wh_findq(struct wheel *w) {      /* un grupo por llamada */
    if (!w->table || w->bucket >= w->buckets) {
        uint64_t m = 0, tab = 0;
        uint32_t n = 0;
        w->table = 0;
        if (!gm_rd(w->base + WH_RVA_EVENTS, &m, 8) || !m || !gm_rd(m + 0x38, &tab, 8) || !tab || !gm_rd(m + 0x30, &n, 4)) return;
        n &= 0xFFFFFFFu;
        w->table = tab, w->buckets = n > 64 ? 64 : n, w->bucket = 0;
        if (!w->buckets) { w->table = 0; return; }
    }
    uint8_t b[0x210];
    const uint64_t at = w->table + (uint64_t)w->bucket++ * sizeof b;
    if (!gm_rd(at, b, sizeof b)) { w->table = 0; return; }
    for (int i = 0; i < 16; i++) {
        struct wh_queue q;
        memcpy(&q, b + 0x10 + i * 0x20, sizeof q);
        if (b[i] >= 0x80 || q.key != WH_LISTENER) continue;
        w->slot = at + 0x10 + (uint64_t)i * 0x20;
        if (!wh_readq(w, &q)) w->slot = 0, w->off = 1, L("rueda: la cola de avisos no tiene la forma esperada: sin refresco en vivo");
        return;
    }
}

static void wh_fail(struct wheel *w, const char *why) {
    L("rueda: refresco: %s", why);
    if (++w->fails >= 2 && !w->off) w->off = 1, L("rueda: sin refresco en vivo en esta partida (2 fallas)");
}

static void wh_refresh(struct wheel *w, uint64_t tuned, double t) {
    struct wh_queue q, q2;
    struct wh_event e;
    if (w->off) return;
    if (!w->open && !w->sent) { w->pending = 0; return; }   /* al abrirla de nuevo ya sale bien */
    if (!w->slot) { wh_findq(w); return; }
    if (!wh_readq(w, &q)) {
        w->slot = 0;
        if (w->sent) w->sent = 0, wh_fail(w, "la cola cambio con nuestro aviso adentro");
        return;
    }
    if (memcmp(&q, &w->last, sizeof q) || q.count) w->quiet_t = t;
    w->last = q;
    if (w->sent) {
        const uint32_t h1 = (w->head0 + 1) % q.cap;
        if (!q.count && q.head == h1 && q.tail == h1) { w->sent = 0, w->fails = 0, w->served++; return; }   /* atendido */
        if (q.count == 1 && q.head == w->head0 && q.tail == h1) {
            if (t - w->sent_t < 2.0) return;
            const uint32_t back[3] = {0, w->head0, w->head0};
            const int out = gm_rd(q.ring + (uint64_t)w->head0 * sizeof e, &e, sizeof e) && e.id == WH_SELECT &&
                            e.index == w->sent_index && wh_readq(w, &q2) && !memcmp(&q, &q2, sizeof q) &&
                            gm_wr(w->slot + 0xC, back, sizeof back);
            w->sent = 0;
            wh_fail(w, out ? "no lo atendio en 2 s: lo saque" : "no lo atendio en 2 s");
            return;
        }
        w->sent = 0;                         /* el jugador movio la rueda: manda su eleccion */
        return;
    }
    if (!w->pending || t - w->open_t < 0.15 || t - w->quiet_t < 0.15 || t - w->pad_t < 0.15 || t - w->sent_t < 0.6) return;
    w->pending = 0, w->sent_t = t;
    if (q.head != q.tail) return;            /* cola rota: no se toca */
    unsigned idx = 0;
    while (idx < w->nlist && w->list[idx] != tuned) idx++;
    /* solo si lo ultimo que aviso la rueda fue elegir esta misma emisora */
    if (idx == w->nlist || !gm_rd(q.ring + (uint64_t)((q.tail + q.cap - 1) % q.cap) * sizeof e, &e, sizeof e) ||
        e.id != WH_SELECT || (uint32_t)e.list != WH_RADIOLIST || e.index != idx) return;
    e.zero = 0;
    if (!wh_readq(w, &q2) || memcmp(&q, &q2, sizeof q)) return;
    if (!gm_wr(q.ring + (uint64_t)q.tail * sizeof e, &e, sizeof e)) { wh_fail(w, "no se pudo escribir"); return; }
    if (!wh_readq(w, &q2) || memcmp(&q, &q2, sizeof q)) { wh_fail(w, "la rueda aviso algo a la vez: queda lo suyo"); return; }
    const uint32_t push[3] = {1, q.head, (q.tail + 1) % q.cap};
    if (!gm_wr(w->slot + 0xC, push, sizeof push)) { wh_fail(w, "no se pudo escribir la cola"); return; }
    w->sent = 1, w->head0 = q.head, w->sent_index = idx;
}

/* ------------------------------------------------------------------ botones */

static int wh_is_open(const struct wheel *w, uint64_t mgr) {
    struct { uint32_t cap, n; uint64_t at; } l;
    struct { uint64_t vt; int32_t kind; uint32_t thread, fn; int32_t id; } e[4];
    if (!gm_rd(mgr + WH_MGR_CB, &l, sizeof l) || !l.n || l.n > 16 || !l.at) return 0;
    const unsigned n = l.n > 4 ? 4 : l.n;
    if (!gm_rd(l.at, e, n * sizeof e[0])) return 0;
    for (unsigned i = 0; i < n; i++) if (e[i].vt == w->base + WH_RVA_CB_VT && e[i].kind == 1) return 1;
    return 0;
}

static int wh_buttons(struct wheel *w, double t) {
    uint32_t h = 0;
    int ev = WH_NONE;
    if (!gm_rd(w->base + WH_RVA_PAD0 + WH_PAD_HELD, &h, 4)) return ev;
    const uint32_t was = w->held, both = WH_BTN_TRI | WH_BTN_SQ;
    if (h != was) w->pad_t = t;
    w->held = h;
    if (!w->armed) {                         /* apretado desde antes de abrir la rueda: no cuenta */
        if (!(h & both)) w->armed = 1;
        return ev;
    }
    if ((h & WH_BTN_TRI) && !(was & WH_BTN_TRI)) ev = WH_VOL;
    if (h & WH_BTN_SQ) {
        if (!(was & WH_BTN_SQ)) w->sq_t = t, w->sq_done = 0;
        else if (!w->sq_done && t - w->sq_t >= WH_HOLD_S) w->sq_done = 1, ev = WH_VIB;
    } else if ((was & WH_BTN_SQ) && !w->sq_done) ev = WH_MIX;
    return ev;
}

/* Una vuelta (cada ~10 ms). want: en un vehiculo y con las opciones activadas.
 * Devuelve lo que se pidio con los botones. */
static inline int wheel_step(struct wheel *w, uint64_t mgr, uint64_t tuned, int want, double t) {
    if (!want || !mgr) {
        if (w->on) wheel_restore(w);
        return WH_NONE;
    }
    w->on = 1;
    int ev = WH_NONE;
    const int open = wh_is_open(w, mgr);
    if (open && !w->open) w->open_t = t, w->armed = 0, w->held = 0;
    w->open = open;
    if (open) ev = wh_buttons(w, t);
    if (t >= w->next_list) w->next_list = t + 2, wh_list(w, mgr);
    /* primero la emisora que se esta mirando, despues las demas de a una */
    for (unsigned i = 0; i < w->n; i++)
        if (w->s[i].station == tuned && w->s[i].state == 1 && w->s[i].gen != w->gen) wh_put(w, i);
    if (w->n) {
        w->cur = (w->cur + 1) % w->n;
        if (w->s[w->cur].state == 1) wh_put(w, w->cur);
    }
    if (!open) wh_search(w, t);
    wh_refresh(w, tuned, t);
    return ev;
}

/* Se ve el cambio en la pantalla? (si no, hay que avisar de otra forma) */
static inline int wheel_visible(const struct wheel *w, uint64_t tuned) {
    for (unsigned i = 0; i < w->n; i++)
        if (w->s[i].station == tuned) return w->s[i].state == 1 && w->s[i].gen == w->gen && !w->off;
    return 0;
}

#endif
