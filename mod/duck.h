/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Cuanto bajo el juego la musica de la radio (dialogos, locutor, fundidos).
 *
 * El hook captura la radio ANTES del volumen que le pone el juego, asi que los
 * parlantes del mod no bajaban cuando alguien habla. La direccion de ese volumen no
 * se conoce, pero su efecto se puede medir: el mezclador del juego trabaja con un
 * pool de buffers de 256 floats (el mismo donde el wave player deja la radio), y
 * alguno de ellos contiene la radio ya con su volumen, sola o mezclada con otras
 * cosas. Para cada buffer y se ajusta  y = a*L + b*R  contra la radio original:
 * la parte explicada por la radio dice a que nivel la dejo el juego, aunque en el
 * mismo buffer haya voces o motores.
 *
 *   1. duck_sweep(): barre el pool de a poco y puntua cada buffer.
 *   2. duck_pick():  elige los que contienen la radio de forma estable.
 *   3. duck_track(): mide el nivel en los elegidos (cada ~10 ms).
 *   4. duck_out():   nivel actual / nivel normal aprendido = 0..1.
 *
 * Todo corre en el payload, que solo LEE la memoria del juego desde afuera. Este
 * archivo no toca memoria ajena: recibe copias, y por eso se prueba en la PC.
 *
 * Las senales se derivan (diferencia de muestras) antes de comparar: los graves de
 * dos sonidos distintos se parecen por casualidad en 5 ms, los agudos no.
 */
#ifndef RS_DUCK_H
#define RS_DUCK_H

#include <math.h>
#include <string.h>

#define DK_N      256        /* frames por buffer del pool */
#define DK_MAXBUF 4096       /* buffers que se miran como maximo (4 MB) */
#define DK_TRACK  12         /* buffers que se siguen a la vez */
#define DK_HIST   10         /* mediciones que se promedian (~100 ms) */
#define DK_MINPOW 1e-7f      /* potencia minima de la radio (derivada) para medir */

/* sumas de la regresion: LL, LR, RR, Ly, Ry, yy */
typedef struct { float ll, lr, rr, ly, ry, yy; } dk_cov;

typedef struct {
    /* barrido */
    float    coh[DK_MAXBUF];     /* parte de la potencia explicada por la radio, promediada */
    float    lvl[DK_MAXBUF];     /* nivel de la radio en ese buffer (1 = original) */
    unsigned char seen[DK_MAXBUF];
    unsigned char copy[DK_MAXBUF];   /* 1 = hasta ahora siempre fue L o R tal cual (sin volumen) */
    /* seguimiento */
    int      id[DK_TRACK], n;
    dk_cov   hist[DK_TRACK][DK_HIST];
    int      hn, hp;
    int      silent;             /* mediciones seguidas con todos los buffers en cero */
    float    level;              /* nivel de la radio en el juego, ultima medicion */
    float    ref;                /* nivel normal aprendido */
    float    ratio;              /* level / ref */
    unsigned measures;
} duck_t;

static inline void duck_reset(duck_t *d) { memset(d, 0, sizeof *d); d->ratio = 1.0f; }

/* Cambio de vehiculo, emisora o radio recien prendida: se vuelve a aprender el nivel
 * normal, pero se conservan los buffers encontrados. */
static inline void duck_relearn(duck_t *d) {
    d->hn = d->hp = 0;
    d->silent = 0;
    d->ref = 0.0f;
    d->ratio = 1.0f;
    d->measures = 0;
}

/* x: L y R intercalados (un tick del anillo). */
static inline void dk_fit(const float *x, const float *y, dk_cov *c) {
    float ll = 0, lr = 0, rr = 0, ly = 0, ry = 0, yy = 0;
    for (int i = 1; i < DK_N; i++) {
        const float l = x[2 * i] - x[2 * i - 2], r = x[2 * i + 1] - x[2 * i - 1], v = y[i] - y[i - 1];
        ll += l * l, lr += l * r, rr += r * r, ly += l * v, ry += r * v, yy += v * v;
    }
    c->ll = ll, c->lr = lr, c->rr = rr, c->ly = ly, c->ry = ry, c->yy = yy;
}

/* Potencia de y que explica la radio (minimos cuadrados, con una pizca de
 * regularizacion para cuando L y R son iguales). */
static inline float dk_explained(const dk_cov *c) {
    const float reg = 1e-3f * (c->ll + c->rr) + 1e-20f;
    const float A = c->ll + reg, B = c->rr + reg, det = A * B - c->lr * c->lr;
    if (!(det > 0)) return 0.0f;
    const float a = (c->ly * B - c->ry * c->lr) / det, b = (c->ry * A - c->ly * c->lr) / det;
    const float e = a * a * c->ll + 2 * a * b * c->lr + b * b * c->rr;
    return e > 0 ? e : 0.0f;
}

/* El buffer pertenece a uno de los ultimos ticks, no se sabe a cual: el que mejor
 * lo explica. Devuelve 0 si no hay nada que medir. */
static inline int dk_best(const float *ticks, int nt, const float *y, dk_cov *out) {
    float best = -1.0f;
    for (int k = 0; k < nt; k++) {
        dk_cov c;
        dk_fit(ticks + k * 2 * DK_N, y, &c);
        if (!(c.ll + c.rr > DK_MINPOW)) continue;
        const float e = dk_explained(&c) / (c.ll + c.rr);
        if (e > best) best = e, *out = c;
    }
    return best >= 0.0f;
}

static inline int dk_finite(const float *y) {
    for (int i = 0; i < DK_N; i++) if (!(y[i] > -64.0f && y[i] < 64.0f)) return 0;
    return 1;
}

/* Puntua `count` buffers a partir de `first`. ticks: nt ticks de la radio, los mas
 * recientes al momento de la lectura. */
static inline void duck_sweep(duck_t *d, int first, int count, const float *bufs, const float *ticks, int nt) {
    for (int i = 0; i < count && first + i < DK_MAXBUF; i++) {
        const float *y = bufs + i * DK_N;
        const int id = first + i;
        dk_cov c;
        if (!dk_finite(y)) { d->coh[id] = 0; continue; }
        if (!dk_best(ticks, nt, y, &c)) continue;
        if (c.yy < 1e-6f * (c.ll + c.rr)) { d->coh[id] *= 0.9f; continue; }   /* vacio */
        const float dl = c.yy - 2 * c.ly + c.ll, dr = c.yy - 2 * c.ry + c.rr;
        const int copy = dl < 1e-4f * c.ll || dr < 1e-4f * c.rr;
        d->copy[id] = d->seen[id] ? (d->copy[id] && copy) : copy;
        const float e = dk_explained(&c), k = d->seen[id] < 4 ? 1.0f / (float)(d->seen[id] + 1) : 0.25f;
        d->coh[id] += (e / c.yy - d->coh[id]) * k;
        d->lvl[id] += (sqrtf(e / (c.ll + c.rr)) - d->lvl[id]) * k;
        if (d->seen[id] < 255) d->seen[id]++;
    }
}

static inline int dk_is_src(int id, const int *src, int nsrc) {
    for (int i = 0; i < nsrc; i++) if (src[i] == id) return 1;
    return 0;
}

/* Al terminar un barrido. src: buffers donde los wave players dejan la radio sin
 * volumen (no sirven). Devuelve 1 si cambio el conjunto elegido. */
static inline int duck_pick(duck_t *d, int nbuf, const int *src, int nsrc) {
    int id[DK_TRACK], n = 0;
    float w[DK_TRACK];
    for (int i = 0; i < nbuf && i < DK_MAXBUF; i++) {
        if (d->seen[i] < 3 || d->coh[i] < 0.15f || d->lvl[i] < 0.002f || dk_is_src(i, src, nsrc)) continue;
        if (d->copy[i]) continue;
        const float s = d->lvl[i] * d->coh[i];
        if (n == DK_TRACK && s <= w[n - 1]) continue;
        int p = n < DK_TRACK ? n++ : DK_TRACK - 1;
        for (; p > 0 && w[p - 1] < s; p--) w[p] = w[p - 1], id[p] = id[p - 1];
        w[p] = s, id[p] = i;
    }
    /* Cambiar el conjunto obliga a aprender de nuevo el nivel normal: solo si los
     * nuevos tienen bastante mas radio que los de ahora. */
    float now = 0, neu = 0;
    for (int i = 0; i < d->n; i++) now += d->lvl[d->id[i]] * d->coh[d->id[i]];
    for (int i = 0; i < n; i++) neu += w[i];
    if (!n || neu <= 1.6f * now) return 0;
    memcpy(d->id, id, sizeof id);
    d->n = n;
    duck_relearn(d);
    return 1;
}

/* Mide. bufs: una copia de cada buffer elegido, en el orden de d->id. */
static inline void duck_track(duck_t *d, const float *bufs, const float *ticks, int nt) {
    if (!d->n) return;
    dk_cov c[DK_TRACK];
    int empty = 0;
    for (int i = 0; i < d->n; i++) {
        if (!dk_best(ticks, nt, bufs + i * DK_N, &c[i])) return;   /* la radio esta en silencio */
        if (c[i].yy < 1e-7f * (c[i].ll + c[i].rr)) empty++;
    }
    if (empty == d->n) {
        /* leidos justo cuando el juego los vacia, o la radio de verdad en cero */
        if (++d->silent > 100) d->level = 0.0f, d->ratio = d->ref > 0 ? 0.0f : 1.0f;
        return;
    }
    d->silent = 0;
    for (int i = 0; i < d->n; i++) d->hist[i][d->hp] = c[i];
    d->hp = (d->hp + 1) % DK_HIST;
    if (d->hn < DK_HIST) d->hn++;
    if (d->hn < DK_HIST / 2) return;

    /* A veces la lectura cae a mitad de la mezcla, antes de que el juego sume la radio.
     * Por eso se usa la mitad de las mediciones con mas radio. */
    float en[DK_HIST];
    int ord[DK_HIST];
    for (int h = 0; h < d->hn; h++) {
        float e = 0, x = 0;
        for (int i = 0; i < d->n; i++)
            e += dk_explained(&d->hist[i][h]), x += d->hist[i][h].ll + d->hist[i][h].rr;
        en[h] = e / x;
        int p = h;
        while (p > 0 && en[ord[p - 1]] < en[h]) { ord[p] = ord[p - 1]; p--; }
        ord[p] = h;
    }
    const int use = (d->hn + 1) / 2;
    float e = 0, x = 0;
    for (int i = 0; i < d->n; i++) {
        dk_cov s = {0, 0, 0, 0, 0, 0};
        for (int k = 0; k < use; k++) {
            const dk_cov *q = &d->hist[i][ord[k]];
            s.ll += q->ll, s.lr += q->lr, s.rr += q->rr, s.ly += q->ly, s.ry += q->ry, s.yy += q->yy;
        }
        e += dk_explained(&s);
        x = s.ll + s.rr > x ? s.ll + s.rr : x;
    }
    if (!(x > 0)) return;
    d->level = sqrtf(e / x);
    d->measures++;

    /* Nivel normal: sube rapido hacia lo mas alto que se escucha, baja muy despacio
     * (un dialogo largo no se vuelve "lo normal", pero un cambio de volumen si). */
    if (d->ref <= 0.0f) d->ref = d->level;
    else if (d->level > d->ref) d->ref += (d->level - d->ref) * 0.03f;
    else d->ref += (d->level - d->ref) * (d->level > 0.7f * d->ref ? 0.0004f : 0.00005f);
    d->ratio = d->ref > 1e-6f ? d->level / d->ref : 1.0f;
}

/* Ganancia para los parlantes del mod, 0..1. amount: 0 = no bajar, 1 = lo mismo que
 * baja el juego, 2 = el doble en dB. Hasta 20% de diferencia es ruido de la medicion:
 * de 0.8 a 0.5 se empalma con la curva exacta. */
static inline float duck_out(const duck_t *d, float amount) {
    if (!d->n || d->measures < 30 || amount <= 0.0f) return 1.0f;
    float g = d->ratio;
    if (g >= 0.8f) return 1.0f;
    if (g > 0.5f) g = 0.5f + (g - 0.5f) * (0.5f / 0.3f);
    if (g < 0.0f) g = 0.0f;
    return amount == 1.0f ? g : powf(g, amount);
}

#endif
