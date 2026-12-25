/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Prueba en la PC del medidor de volumen (duck.h) contra un mezclador simulado:
 * un pool con la radio original, buffers de otras cosas, y las mezclas del juego
 * (radio con su volumen y un filtro + voces + motor), leido en momentos al azar.
 */
#include <stdio.h>
#include <stdlib.h>
#include "../duck.h"

#define NB 600
static float pool[NB][DK_N], ticks[4 * 2 * DK_N];
static duck_t d;
static unsigned rs = 12345;
static float rnd(void) { rs = rs * 1664525u + 1013904223u; return (float)(int)rs / 2147483648.0f; }
static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s ", ok_ ? "ok   " : "FALLA"); printf(__VA_ARGS__); puts(""); fails += !ok_; } while (0)

/* ruido "rosado" barato con cuerpo de musica: graves fuertes, agudos debiles */
typedef struct { float a, b, ph, f; } src_t;
static float gen(src_t *s, float env) {
    const float w = rnd();
    s->a += 0.02f * (w - s->a);
    s->b += 0.25f * (w - s->b);
    s->ph += s->f;
    if (s->ph > 6.2831853f) s->ph -= 6.2831853f;
    return env * (1.5f * s->a + 0.35f * s->b + 0.25f * sinf(s->ph));
}

static src_t mid = {0, 0, 0, 0.012f}, sideg = {0, 0, 0, 0.05f}, voz = {0, 0, 0, 0.03f}, motor = {0, 0, 0, 0.009f}, otr[8];
static float lpL, lpR;
static long tickn;

/* radio: volumen del juego; v: voz; estereo: ancho */
static void tick(float radio, float v, float width) {
    memmove(ticks, ticks + 2 * DK_N, sizeof(float) * 3 * 2 * DK_N);
    float *x = ticks + 3 * 2 * DK_N;
    const float envv = v * (0.6f + 0.4f * sinf((float)tickn * 0.12f));
    for (int i = 0; i < DK_N; i++) {
        const float m = gen(&mid, 0.5f), s = gen(&sideg, 0.5f * width);
        const float l = m + s, r = m - s;
        x[2 * i] = l, x[2 * i + 1] = r;
        pool[40][i] = l, pool[41][i] = r;                        /* el wave player, sin volumen */
        pool[90][i] = l, pool[91][i] = r;                        /* otra copia sin volumen */
        lpL += 0.6f * (l - lpL), lpR += 0.6f * (r - lpR);        /* el juego la filtra */
        const float vz = gen(&voz, envv), mo = gen(&motor, 0.35f);
        pool[300][i] = 0.5f * radio * lpL + 0.8f * vz + 0.6f * mo;   /* mezcla final L y R */
        pool[301][i] = 0.5f * radio * lpR + 0.8f * vz + 0.6f * mo;
        pool[302][i] = 0.15f * radio * (lpL + lpR) + vz;             /* centro */
        for (int k = 0; k < 8; k++) pool[100 + k][i] = gen(&otr[k], 0.7f);
        pool[120][i] = vz;
    }
    tickn++;
}

/* lo que haria el payload cada ~10 ms: leer en un momento cualquiera */
static int sweep_at, sweeps;
static float out = 1.0f;
static void poll(void) {
    static float save[3][DK_N];
    const int r = (int)(fabsf(rnd()) * 10);
    /* 1 de cada 10: buffers recien vaciados; 1 de cada 10: la radio todavia no se sumo */
    if (r <= 1) {
        memcpy(save, pool[300], sizeof save);
        if (r == 0) memset(pool[300], 0, sizeof save);
        else for (int k = 0; k < 3; k++) for (int i = 0; i < DK_N; i++) pool[300 + k][i] = pool[120][i];
    }
    const int srcs[2] = {40, 41};
    duck_sweep(&d, sweep_at, 32, pool[sweep_at], ticks + 2 * DK_N, 3);
    sweep_at += 32;
    if (sweep_at + 32 > NB) { sweep_at = 0; sweeps++; duck_pick(&d, NB, srcs, 2); }
    float b[DK_TRACK][DK_N];
    for (int i = 0; i < d.n; i++) memcpy(b[i], pool[d.id[i]], sizeof b[i]);
    duck_track(&d, b[0], ticks + 2 * DK_N, 3);
    if (r <= 1) memcpy(pool[300], save, sizeof save);
    out = duck_out(&d, 1.0f);
}

/* segundos; devuelve el promedio, min y max de la salida en la segunda mitad */
static void run(float secs, float radio, float v, float width, float *avg, float *lo, float *hi) {
    const int n = (int)(secs * 187.5f);
    double s = 0; int c = 0;
    *lo = 9, *hi = -9;
    for (int i = 0; i < n; i++) {
        tick(radio, v, width);
        if (i & 1) poll();
        if (i > n / 2) { s += out; c++; if (out < *lo) *lo = out; if (out > *hi) *hi = out; }
    }
    *avg = (float)(s / c);
}

int main(void) {
    float a, lo, hi;
    for (int k = 0; k < 8; k++) otr[k].f = 0.004f * (float)(k + 1);
    duck_reset(&d);
    run(6, 1, 0, 0.4f, &a, &lo, &hi);
    int has300 = 0, has301 = 0, bad = 0;
    for (int i = 0; i < d.n; i++) has300 |= d.id[i] == 300, has301 |= d.id[i] == 301, bad |= d.id[i] < 300 || d.id[i] > 302;
    CHECK(has300 && has301 && !bad, "encuentra las mezclas con radio (%d elegidos, %d barridos)", d.n, sweeps);
    CHECK(lo > 0.95f, "volumen normal: no baja solo (min %.2f, promedio %.2f)", lo, a);
    run(20, 1, 0, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.99f && lo > 0.85f, "20 s de musica sin dialogo: quieto (min %.2f, promedio %.2f)", lo, a);
    run(4, 0.4f, 1.0f, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.30f && a < 0.65f, "dialogo, el juego baja a 0.40 con voces fuertes: baja (promedio %.2f, max %.2f)", a, hi);
    run(3, 1, 0, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.98f, "termina el dialogo: vuelve (promedio %.2f)", a);
    run(60, 0.4f, 0.8f, 0.4f, &a, &lo, &hi);
    CHECK(a < 0.70f, "un minuto de dialogo: sigue bajo (promedio %.2f)", a);
    run(3, 1, 1.0f, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.95f, "voz sin que el juego baje la radio: no baja (promedio %.2f, min %.2f)", a, lo);
    run(6, 1, 0, 0.0f, &a, &lo, &hi);
    CHECK(a > 0.95f, "radio en mono: no baja (promedio %.2f, min %.2f)", a, lo);
    run(4, 0.4f, 1.0f, 0.0f, &a, &lo, &hi);
    CHECK(a > 0.30f && a < 0.65f, "dialogo con radio en mono: baja (promedio %.2f)", a);
    run(3, 0.0f, 0.5f, 0.4f, &a, &lo, &hi);
    CHECK(a < 0.30f, "el juego la silencia del todo: casi nada (promedio %.2f)", a);
    /* sin ninguna mezcla con radio en el pool: no hacer nada */
    duck_reset(&d);
    sweep_at = 0;
    out = 1.0f;
    float mn = 9;
    for (int i = 0; i < 1500; i++) {
        tick(0.0f, 0.7f, 0.4f);
        if (i & 1) poll();
        if (out < mn) mn = out;
    }
    CHECK(d.n == 0 && mn == 1.0f, "si no hay nada que medir, volumen normal (%d elegidos)", d.n);
    printf(fails ? "duck: %d FALLAS\n" : "duck: todo bien (%d fallas)\n", fails);
    return fails != 0;
}
