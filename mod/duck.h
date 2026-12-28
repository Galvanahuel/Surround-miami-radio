/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Volumen dinamico: cuanto bajo el juego la musica de la radio (dialogos, locutor).
 *
 * El hook captura la radio ANTES del volumen que le pone el juego, asi que los
 * parlantes del mod no bajaban cuando alguien habla. La direccion de ese volumen no
 * se conoce, pero su efecto se puede medir: el mezclador del juego trabaja con un
 * pool de buffers de 256 floats (el mismo donde el wave player deja la radio), y
 * algunos contienen la radio ya con su volumen, sola o mezclada con otras cosas.
 * Para cada buffer y se ajusta  y = a*L + b*R  contra la radio original: la parte
 * explicada por la radio dice a que nivel la dejo el juego, aunque haya voces.
 *
 *   1. duck_sweep(): barre el pool de a poco y puntua cada buffer.
 *   2. duck_pick():  elige los que contienen la radio de forma estable.
 *   3. duck_track(): mide el nivel en cada elegido (cada ~10 ms).
 *   4. duck_out():   ganancia para los parlantes del mod.
 *
 * Todo corre en el payload, que solo LEE la memoria del juego desde afuera. Este
 * archivo no toca memoria ajena: recibe copias, y por eso se prueba en la PC.
 *
 * Lo que se aprendio en consola con la v3 (24/12/2026), y como se evita:
 *  - El juego recicla los buffers y a veces quedan con basura (1e20 o mas). El nivel
 *    daba infinito, el volumen NaN, y el puerto quedaba mudo. Ahora cada copia se
 *    valida y ningun nivel puede salir de su rango.
 *  - Cuando un tema se apaga, dividir por una radio casi en silencio daba niveles de
 *    700 o 29000, que quedaban como "lo normal" y todo parecia bajo por minutos.
 *    Ahora con la radio en silencio no se mide, y lo normal es un percentil de lo
 *    medido en el ultimo minuto: un pico no lo mueve.
 *  - Las bajadas de 30 a 250 ms eran ruido de la medicion. Ahora la baja tiene que
 *    durar ~0,2 s y verse en la mitad de los buffers.
 *  - Si algo falla igual, la musica nunca baja de DK_FLOOR y se recupera sola.
 *
 * Y con la v4 (28/12/2026): el juego sube la radio en cada pausa de la conversacion, y
 * los parlantes del mod la seguian: 267 subidas en una partida, 194 de ellas a menos de
 * 3 s de la siguiente frase. Ahora:
 *  - Despues de la ultima vez que se midio baja, se espera `hold` segundos antes de
 *    subir. Una baja muy breve y aislada espera menos: puede ser un error de medicion.
 *  - Mientras tanto el nivel queda sostenido, sin seguir cada silaba.
 *  - Mientras esta baja no se aprende cual es el nivel normal (hasta DK_FREEZE): en las
 *    conversaciones largas el nivel bajo terminaba siendo "lo normal".
 *
 * Las senales se filtran a una banda de medios (~1 a 5 kHz) antes de comparar: los
 * graves de dos sonidos distintos se parecen por casualidad en 5 ms, y si el juego
 * ecualiza la radio, con toda la banda el nivel cambiaria segun el tema.
 */
#ifndef RS_DUCK_H
#define RS_DUCK_H

#include <math.h>
#include <string.h>

#define DK_N      256        /* frames por buffer del pool */
#define DK_F      (DK_N - 15)   /* muestras utiles despues del filtro */
#define DK_MAXNT  6          /* ticks de la radio que se comparan como maximo */
#define DK_MAXBUF 4096       /* buffers que se miran como maximo (4 MB) */
#define DK_TRACK  12         /* buffers que se siguen a la vez */
#define DK_HIST   10         /* mediciones que se juntan por buffer (~100 ms) */
#define DK_BINS   72         /* histograma de niveles: 1 dB por casillero, de -60 a +12 dB */
#define DK_LEARN  150        /* mediciones antes de que un buffer opine (~1,5 s) */
#define DK_MED    41         /* mediciones de la mediana final (~0,4 s) */
#define DK_MINSUM 1e-3f      /* potencia minima de la radio (filtrada) para medir: ~ -54 dBFS */
#define DK_MAXLVL 4.0f       /* el juego nunca sube la radio a mas de esto */
#define DK_MINCOH 0.35f      /* parecido minimo para elegir un buffer (por casualidad da hasta ~0,2) */
#define DK_HOLD   4.0f       /* segundos de espera antes de volver a subir */
#define DK_SURE   0.6f       /* segundos en baja para confiar del todo en que es un dialogo */
#define DK_FREEZE 60.0f      /* segundos seguidos en baja antes de volver a aprender el nivel normal */
#define DK_FLOOR  0.25f      /* lo mas bajo que puede quedar la musica con dialogos=100 */

/* sumas de la regresion: LL, LR, RR, Ly, Ry, yy */
typedef struct { float ll, lr, rr, ly, ry, yy; } dk_cov;

/* un buffer elegido */
typedef struct {
    int      id;
    dk_cov   hist[DK_HIST];
    int      hn, hp;
    float    level, coh;         /* nivel de la radio y parte explicada, ultima medicion */
    float    bins[DK_BINS], total;
    float    ref;                /* su nivel normal */
    float    ratio;              /* level / ref */
    unsigned measures;
    int      gone;               /* mediciones seguidas sin rastro de la radio */
} dk_trk;

typedef struct {
    /* barrido */
    float    coh[DK_MAXBUF];     /* parte de la potencia explicada por la radio, promediada */
    float    lvl[DK_MAXBUF];     /* nivel de la radio en ese buffer (1 = original) */
    unsigned char seen[DK_MAXBUF];
    unsigned char copy[DK_MAXBUF];   /* 1 = la ultima vez que se vio clara era L o R tal cual (sin volumen) */
    /* seguimiento */
    dk_trk   t[DK_TRACK];
    int      n, voters;
    float    weight;             /* peso de la proxima medicion en los histogramas */
    float    med[DK_MED];        /* ultimas proporciones combinadas */
    int      mn, mp;
    float    ratio;              /* nivel actual / normal, ya filtrado */
    int      low;                /* 1 = la musica esta baja por un dialogo (incluye la espera) */
    double   now;                /* reloj en segundos: lo pone quien llama, antes de duck_track */
    float    hold;               /* espera antes de subir */
    double   t_low, t_seen, t_prev;  /* cuando empezo, ultima vez que se midio baja, medicion anterior */
    float    sum;                /* segundos medidos en baja desde t_low */
    float    held;               /* nivel sostenido mientras low */
} duck_t;

static inline float dk_min(float a, float b) { return a < b ? a : b; }
static inline void duck_reset(duck_t *d) { memset(d, 0, sizeof *d); d->ratio = d->held = 1.0f; d->weight = 1.0f; d->hold = DK_HOLD; }

static inline void dk_trk_init(dk_trk *t, int id) { memset(t, 0, sizeof *t); t->id = id; t->ratio = 1.0f; }

/* Cambio de vehiculo, emisora o radio recien prendida: se vuelve a aprender el nivel
 * normal, pero se conservan los buffers encontrados. Si habia un dialogo, sigue baja
 * hasta que se cumpla la espera: cambiar de emisora no hace callar a nadie. */
static inline void duck_relearn(duck_t *d) {
    for (int i = 0; i < d->n; i++) dk_trk_init(&d->t[i], d->t[i].id);
    d->weight = 1.0f;
    d->mn = d->mp = d->voters = 0;
    d->ratio = 1.0f;
}

/* Pasabanda: promedio de 8 muestras y diferencia a 8. */
static inline void dk_filter(const float *x, int stride, float *out) {
    float box[DK_N - 7], s = 0;
    for (int i = 0; i < 8; i++) s += x[i * stride];
    box[0] = s;
    for (int i = 1; i < DK_N - 7; i++) box[i] = (s += x[(i + 7) * stride] - x[(i - 1) * stride]);
    for (int i = 0; i < DK_F; i++) out[i] = (box[i + 8] - box[i]) * 0.125f;
}

static inline int dk_valid(const float *y, int n) {      /* falso tambien con NaN */
    for (int i = 0; i < n; i++) if (!(y[i] > -16.0f && y[i] < 16.0f)) return 0;
    return 1;
}

/* La radio ya filtrada: los ticks validos y con sonido. */
typedef struct { float l[DK_MAXNT][DK_F], r[DK_MAXNT][DK_F]; float ll[DK_MAXNT], lr[DK_MAXNT], rr[DK_MAXNT]; int n; } dk_ref;

/* ticks: nt ticks de la radio (L y R intercalados), los mas recientes. */
static inline void dk_prepare(dk_ref *f, const float *ticks, int nt) {
    f->n = 0;
    for (int k = 0; k < nt && f->n < DK_MAXNT; k++) {
        const float *x = ticks + k * 2 * DK_N;
        if (!dk_valid(x, 2 * DK_N)) continue;
        float *l = f->l[f->n], *r = f->r[f->n], ll = 0, lr = 0, rr = 0;
        dk_filter(x, 2, l);
        dk_filter(x + 1, 2, r);
        for (int i = 0; i < DK_F; i++) ll += l[i] * l[i], lr += l[i] * r[i], rr += r[i] * r[i];
        if (!(ll + rr > DK_MINSUM)) continue;
        f->ll[f->n] = ll, f->lr[f->n] = lr, f->rr[f->n] = rr;
        f->n++;
    }
}

/* Potencia de y que explica la radio (minimos cuadrados, con una pizca de
 * regularizacion para cuando L y R son iguales). Nunca mas que la de y. */
static inline float dk_explained(const dk_cov *c) {
    const float reg = 1e-3f * (c->ll + c->rr) + 1e-20f;
    const float A = c->ll + reg, B = c->rr + reg, det = A * B - c->lr * c->lr;
    if (!(det > 0)) return 0.0f;
    const float a = (c->ly * B - c->ry * c->lr) / det, b = (c->ry * A - c->ly * c->lr) / det;
    const float e = a * a * c->ll + 2 * a * b * c->lr + b * b * c->rr;
    return !(e > 0) ? 0.0f : e > c->yy ? c->yy : e;
}

/* El buffer pertenece a uno de los ultimos ticks, no se sabe a cual: el que mejor lo explica. */
static inline void dk_best(const dk_ref *f, const float *y, dk_cov *out) {
    float fy[DK_F], yy = 0, best = -1.0f;
    dk_filter(y, 1, fy);
    for (int i = 0; i < DK_F; i++) yy += fy[i] * fy[i];
    for (int k = 0; k < f->n; k++) {
        dk_cov c = {f->ll[k], f->lr[k], f->rr[k], 0, 0, yy};
        for (int i = 0; i < DK_F; i++) c.ly += f->l[k][i] * fy[i], c.ry += f->r[k][i] * fy[i];
        const float e = dk_explained(&c);
        if (e > best) best = e, *out = c;
    }
}

/* Puntua `count` buffers a partir de `first`. */
static inline void duck_sweep(duck_t *d, int first, int count, const float *bufs, const float *ticks, int nt) {
    static dk_ref f;
    dk_prepare(&f, ticks, nt);
    if (!f.n) return;                                   /* la radio esta en silencio */
    for (int i = 0; i < count && first + i < DK_MAXBUF; i++) {
        const float *y = bufs + i * DK_N;
        const int id = first + i;
        dk_cov c;
        if (!dk_valid(y, DK_N)) { d->coh[id] = 0, d->seen[id] = 0; continue; }
        dk_best(&f, y, &c);
        if (c.yy < 1e-6f * (c.ll + c.rr)) { d->coh[id] *= 0.9f; continue; }   /* vacio */
        const float dl = c.yy - 2 * c.ly + c.ll, dr = c.yy - 2 * c.ry + c.rr;
        const int copy = dl < 1e-4f * c.ll || dr < 1e-4f * c.rr;
        const float e = dk_explained(&c), k = d->seen[id] < 4 ? 1.0f / (float)(d->seen[id] + 1) : 0.25f;
        if (!d->seen[id] || e > 0.9f * c.yy) d->copy[id] = (unsigned char)copy;
        d->coh[id] += (e / c.yy - d->coh[id]) * k;
        d->lvl[id] += (dk_min(sqrtf(e / (c.ll + c.rr)), 2 * DK_MAXLVL) - d->lvl[id]) * k;
        if (d->seen[id] < 255) d->seen[id]++;
    }
}

static inline float dk_score(const duck_t *d, int id) { return d->coh[id] * dk_min(d->lvl[id], 1.0f); }

/* Al terminar un barrido. src: buffers donde los wave players dejan la radio sin
 * volumen (no sirven). Los elegidos que siguen bien no se tocan: los nuevos ocupan los
 * lugares libres, o el del peor si son claramente mejores. Devuelve cuantos cambiaron. */
static inline int duck_pick(duck_t *d, int nbuf, const int *src, int nsrc) {
    int changed = 0, w = 0;
    for (int i = 0; i < d->n; i++) {                    /* resulto ser la radio sin volumen */
        int raw = d->t[i].id < DK_MAXBUF && d->copy[d->t[i].id];
        for (int k = 0; k < nsrc && !raw; k++) raw = src[k] == d->t[i].id;
        if (raw) continue;
        if (w != i) d->t[w] = d->t[i];
        w++;
    }
    d->n = w;
    while (changed < DK_TRACK) {
        int best = -1;
        for (int i = 0; i < nbuf && i < DK_MAXBUF; i++) {
            if (d->seen[i] < 3 || d->copy[i] || d->coh[i] < DK_MINCOH || d->lvl[i] < 0.02f || d->lvl[i] > DK_MAXLVL) continue;
            int used = 0;
            for (int k = 0; k < nsrc && !used; k++) used = src[k] == i;
            for (int k = 0; k < d->n && !used; k++) used = d->t[k].id == i;
            if (!used && (best < 0 || dk_score(d, i) > dk_score(d, best))) best = i;
        }
        if (best < 0) break;
        if (d->n < DK_TRACK) { dk_trk_init(&d->t[d->n++], best); changed++; continue; }
        int worst = 0;
        for (int k = 1; k < d->n; k++) if (dk_score(d, d->t[k].id) < dk_score(d, d->t[worst].id)) worst = k;
        if (dk_score(d, best) < 2.0f * dk_score(d, d->t[worst].id)) break;
        dk_trk_init(&d->t[worst], best);
        changed++;
        break;                                          /* de a uno: que los demas sigan opinando */
    }
    return changed;
}

/* Nivel de un buffer con lo ultimo que se midio. A veces la lectura cae a mitad de la
 * mezcla, antes de que el juego sume la radio: se usa la mitad con mas radio. */
static inline int dk_level(dk_trk *t) {
    float en[DK_HIST];
    int ord[DK_HIST];
    for (int h = 0; h < t->hn; h++) {
        en[h] = dk_explained(&t->hist[h]) / (t->hist[h].ll + t->hist[h].rr);
        int p = h;
        while (p > 0 && en[ord[p - 1]] < en[h]) { ord[p] = ord[p - 1]; p--; }
        ord[p] = h;
    }
    dk_cov s = {0, 0, 0, 0, 0, 0};
    for (int k = 0; k < (t->hn + 1) / 2; k++) {
        const dk_cov *q = &t->hist[ord[k]];
        s.ll += q->ll, s.lr += q->lr, s.rr += q->rr, s.ly += q->ly, s.ry += q->ry, s.yy += q->yy;
    }
    const float e = dk_explained(&s), lv = sqrtf(e / (s.ll + s.rr));
    if (!(lv >= 0.0f && lv <= DK_MAXLVL)) return 0;
    t->level = lv, t->coh = s.yy > 0 ? e / s.yy : 0.0f;
    return 1;
}

static inline float dk_median(const float *v, int n) {
    float s[DK_MED];
    for (int i = 0; i < n; i++) {
        int p = i;
        while (p > 0 && s[p - 1] > v[i]) { s[p] = s[p - 1]; p--; }
        s[p] = v[i];
    }
    return s[n / 2];
}

/* mediana de las ultimas k proporciones */
static inline float dk_recent(const duck_t *d, int k) {
    float v[DK_MED];
    if (k > d->mn) k = d->mn;
    for (int i = 0; i < k; i++) v[i] = d->med[(d->mp + DK_MED - 1 - i) % DK_MED];
    return dk_median(v, k);
}

/* Segundos que faltan sin baja para volver a subir. */
static inline float dk_wait(const duck_t *d) {
    const float sure = d->sum / DK_SURE;
    return d->hold * (sure > 1.0f ? 1.0f : sure < 0.3f ? 0.3f : sure);
}

/* Entra, sostiene o sale del estado "baja". is_low / is_high: lo que dice la medicion
 * de ahora (ninguna de las dos = dudoso: ni cuenta como dialogo ni lo da por terminado). */
static inline void dk_state(duck_t *d, int is_low, float level) {
    float dt = (float)(d->now - d->t_prev);
    d->t_prev = d->now;
    if (!(dt > 0.0f && dt < 0.25f)) dt = 0.0f;           /* hueco: pausa, otro auto */
    if (is_low) {
        if (!d->low) d->low = 1, d->t_low = d->now, d->sum = 0.0f, d->held = level;
        d->t_seen = d->now, d->sum += dt;
        d->held += (level - d->held) * dk_min(dt / (level < d->held ? 0.3f : 0.6f), 1.0f);
    } else if (d->low && d->now - d->t_seen > dk_wait(d)) d->low = 0;
}

/* Mide. bufs: una copia de cada buffer elegido, en el orden de d->t. Devuelve 1 si midio. */
static inline int duck_track(duck_t *d, const float *bufs, const float *ticks, int nt) {
    static dk_ref f;
    if (!d->n) return 0;
    dk_prepare(&f, ticks, nt);
    if (!f.n) return 0;                  /* radio en silencio: queda todo como estaba */

    const int frozen = d->low && d->now - d->t_low < DK_FREEZE;
    if (!frozen) d->weight *= 1.00017f;  /* lo viejo pesa menos: un minuto de memoria */
    if (d->weight > 1e4f) {
        for (int i = 0; i < d->n; i++) {
            for (int b = 0; b < DK_BINS; b++) d->t[i].bins[b] /= d->weight;
            d->t[i].total /= d->weight;
        }
        d->weight = 1.0f;
    }
    float r[DK_TRACK];
    int nr = 0, drop = 0;
    for (int i = 0; i < d->n; i++) {
        dk_trk *t = &d->t[i];
        const float *y = bufs + i * DK_N;
        if (!dk_valid(y, DK_N)) {        /* basura: el juego lo esta usando para otra cosa */
            if ((t->gone += 10) > 200) t->id = -1, drop = 1;
            continue;
        }
        dk_cov c;
        dk_best(&f, y, &c);
        if (c.yy < 1e-7f * (c.ll + c.rr)) {     /* recien vaciado, o ya no se usa */
            if (++t->gone > 200) t->id = -1, drop = 1;
            continue;
        }
        t->hist[t->hp] = c;
        t->hp = (t->hp + 1) % DK_HIST;
        if (t->hn < DK_HIST) t->hn++;
        if (t->hn < DK_HIST / 2 || !dk_level(t)) continue;

        /* Nivel normal: el percentil 80 de lo medido en el ultimo minuto. */
        int b = (int)(20.0f * log10f(t->level + 1e-6f) + 60.0f);
        b = b < 0 ? 0 : b >= DK_BINS ? DK_BINS - 1 : b;
        if (!frozen) t->bins[b] += d->weight, t->total += d->weight, t->measures++;
        if (!(t->total > 0.0f)) continue;                /* nuevo en medio de un dialogo: no sabe */
        float acc = 0;
        for (b = 0; b < DK_BINS - 1 && acc + t->bins[b] < 0.8f * t->total; b++) acc += t->bins[b];
        t->ref = powf(10.0f, ((float)b + 0.5f - 60.0f) / 20.0f);
        t->ratio = t->level / t->ref;

        /* Sin rastro de la radio por 2 s: el juego lo reciclo. Se busca otro. */
        t->gone = t->ratio < 0.1f || t->coh < 0.01f ? t->gone + 1 : 0;
        if (t->gone > 200) { t->id = -1, drop = 1; continue; }
        if (t->measures >= DK_LEARN) r[nr++] = t->ratio;
    }
    if (drop) {
        int w = 0;
        for (int i = 0; i < d->n; i++) {
            if (d->t[i].id < 0) continue;
            if (w != i) d->t[w] = d->t[i];
            w++;
        }
        d->n = w;
    }
    d->voters = 0;
    for (int i = 0; i < d->n; i++) d->voters += d->t[i].measures >= DK_LEARN;
    if (!d->voters) {                    /* nadie sabe: volumen normal */
        d->mn = d->mp = 0;
        d->ratio = 1.0f;
        dk_state(d, 0, 1.0f);
        return 1;
    }
    if (!nr) return 1;                   /* leidos justo cuando el juego los vacia */
    d->med[d->mp] = dk_median(r, nr);
    d->mp = (d->mp + 1) % DK_MED;
    if (d->mn < DK_MED) d->mn++;

    const float slow = dk_recent(d, DK_MED), fast = dk_recent(d, DK_MED / 3);
    d->ratio = fast;
    /* Para entrar, 0,2 s claros. Ya adentro alcanza con que no haya vuelto del todo. */
    dk_state(d, d->low ? !(fast > 0.80f && slow > 0.75f) : d->mn == DK_MED && slow < 0.68f, dk_min(fast, 0.75f));
    return 1;
}

/* Ganancia para los parlantes del mod, siempre entre 0.1 y 1. amount: 0 = no bajar,
 * 1 = lo mismo que baja el juego, 2 = el doble en dB. De 0.8 a 0.5 se empalma con la
 * curva exacta, para que no haya un escalon al entrar o salir. */
static inline float duck_out(const duck_t *d, float amount) {
    if (!d->low || !(amount > 0.0f)) return 1.0f;
    float g = d->held;
    if (!(g < 0.8f)) return 1.0f;
    if (g > 0.5f) g = 0.5f + (g - 0.5f) * (0.5f / 0.3f);
    if (g < DK_FLOOR) g = DK_FLOOR;
    if (amount != 1.0f) g = powf(g, amount);
    return g >= 0.1f && g <= 1.0f ? g : 0.1f;
}

#endif
