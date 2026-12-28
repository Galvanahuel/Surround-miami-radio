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
static float brillo = 0.35f;     /* agudos de la radio: cambia con el tema */
static float nivel = 0.5f;       /* volumen del tema (0 = se apago) */
static float eq = 0.6f;          /* filtro del juego sobre la radio (1 = ninguno) */
static int reciclar;             /* ticks que quedan con un buffer lleno de basura */
static float basura;

/* radio: volumen del juego; v: voz; estereo: ancho */
static void tick(float radio, float v, float width) {
    memmove(ticks, ticks + 2 * DK_N, sizeof(float) * 3 * 2 * DK_N);
    float *x = ticks + 3 * 2 * DK_N;
    const float envv = v * (0.6f + 0.4f * sinf((float)tickn * 0.12f));
    for (int i = 0; i < DK_N; i++) {
        const float m = gen(&mid, nivel) + brillo * nivel * 0.3f * rnd(), s = gen(&sideg, nivel * width);
        const float l = m + s, r = m - s;
        x[2 * i] = l, x[2 * i + 1] = r;
        pool[40][i] = l, pool[41][i] = r;                        /* el wave player, sin volumen */
        pool[90][i] = l, pool[91][i] = r;                        /* otra copia sin volumen */
        lpL += eq * (l - lpL), lpR += eq * (r - lpR);        /* el juego la filtra */
        const float vz = gen(&voz, envv), mo = gen(&motor, 0.35f);
        pool[300][i] = 0.5f * radio * lpL + 0.8f * vz + 0.6f * mo;   /* mezcla final L y R */
        pool[301][i] = 0.5f * radio * lpR + 0.8f * vz + 0.6f * mo;
        pool[302][i] = 0.15f * radio * (lpL + lpR) + vz;             /* centro */
        for (int k = 0; k < 8; k++) pool[100 + k][i] = gen(&otr[k], 0.7f);
        pool[120][i] = vz;
        if (reciclar) pool[302][i] = basura * rnd();
    }
    if (reciclar) reciclar--;
    tickn++;
}

/* lo que haria el payload cada ~10 ms: leer en un momento cualquiera */
static int sweep_at, sweeps;
static float out = 1.0f;
static int malos;        /* salidas fuera de rango o NaN: nunca */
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
    d.now = (double)tickn / 187.5;
    float b[DK_TRACK][DK_N];
    for (int i = 0; i < d.n; i++) memcpy(b[i], pool[d.t[i].id], sizeof b[i]);
    duck_track(&d, b[0], ticks + 2 * DK_N, 3);
    if (r <= 1) memcpy(pool[300], save, sizeof save);
    out = duck_out(&d, 1.0f);
    if (!(out >= DK_FLOOR && out <= 1.0f)) malos++;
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

/* Tres partes independientes, para correrlas a la vez: duck_test 1, 2 o 3 (sin nada, todas). */
static float a, lo, hi;
static void arrancar(void) {
    duck_reset(&d);
    memset(pool, 0, sizeof pool);
    sweep_at = 0, sweeps = 0, out = 1.0f, eq = 0.6f, brillo = 0.35f, nivel = 0.5f, reciclar = 0;
}

static void parte1(void) {
    arrancar();
    run(6, 1, 0, 0.4f, &a, &lo, &hi);
    int has300 = 0, has301 = 0, bad = 0;
    for (int i = 0; i < d.n; i++) has300 |= d.t[i].id == 300, has301 |= d.t[i].id == 301, bad |= d.t[i].id < 300 || d.t[i].id > 302;
    CHECK(has300 && has301 && !bad, "encuentra las mezclas con radio (%d elegidos, %d barridos)", d.n, sweeps);
    CHECK(lo > 0.95f, "volumen normal: no baja solo (min %.2f, promedio %.2f)", lo, a);
    run(20, 1, 0, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.99f && lo > 0.85f, "20 s de musica sin dialogo: quieto (min %.2f, promedio %.2f)", lo, a);
    run(4, 0.4f, 1.0f, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.30f && a < 0.65f, "dialogo, el juego baja a 0.40 con voces fuertes: baja (promedio %.2f, max %.2f)", a, hi);
    run(3, 1, 0, 0.4f, &a, &lo, &hi);
    CHECK(hi < 0.7f, "3 s de pausa en la charla: sigue baja (max %.2f)", hi);
    run(6, 1, 0, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.98f, "termina el dialogo: vuelve (promedio %.2f)", a);
    run(60, 0.4f, 0.8f, 0.4f, &a, &lo, &hi);
    CHECK(hi < 0.70f, "un minuto de dialogo: sigue bajo (promedio %.2f, max %.2f)", a, hi);
    run(5, 1, 0, 0.4f, &a, &lo, &hi);
    run(3, 1, 1.0f, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.95f, "voz sin que el juego baje la radio: no baja (promedio %.2f, min %.2f)", a, lo);
    run(6, 1, 0, 0.0f, &a, &lo, &hi);
    CHECK(a > 0.95f, "radio en mono: no baja (promedio %.2f, min %.2f)", a, lo);
    run(4, 0.4f, 1.0f, 0.0f, &a, &lo, &hi);
    CHECK(a > 0.30f && a < 0.65f, "dialogo con radio en mono: baja (promedio %.2f)", a);
    run(3, 0.0f, 0.5f, 0.4f, &a, &lo, &hi);
    CHECK(lo >= DK_FLOOR, "el juego la silencia del todo: nunca menos que el piso (min %.2f)", lo);

    /* ---- lo que fallo en consola con la v3 ---- */
    run(16, 1, 0, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.98f, "vuelve la radio: volumen normal (promedio %.2f)", a);
    static const float B[] = {1e3f, 1e10f, 1e20f, 1e30f, 3e38f, INFINITY, NAN};
    float peor = 9;
    for (unsigned k = 0; k < sizeof B / sizeof B[0]; k++) {
        basura = B[k], reciclar = 60;
        run(8, 1, 0, 0.4f, &a, &lo, &hi);
        if (a < peor) peor = a;
    }
    CHECK(peor > 0.98f, "buffer reciclado con basura (1e3 a inf y NaN): no baja ni se rompe (peor %.2f)", peor);
    peor = 9;
    for (int k = 0; k < 12; k++) {              /* un tema se apaga y entra otro */
        for (int j = 0; j < 60; j++) { nivel = 0.5f * powf(0.8f, (float)j); run(0.05f, 1, 0.8f, 0.4f, &a, &lo, &hi); }
        nivel = 0;
        run(2, 1, 0.8f, 0.4f, &a, &lo, &hi);
        nivel = 0.2f + 0.1f * (float)(k % 5), brillo = (float)(k % 4) * 0.6f;
        run(10, 1, 0.3f, 0.4f, &a, &lo, &hi);
        if (a < peor) peor = a;
    }
    CHECK(peor > 0.97f, "doce cambios de tema con silencio en el medio: no queda bajo (peor promedio %.2f)", peor);
}

static void parte2(void) {
    arrancar();
    run(26, 1, 0, 0.4f, &a, &lo, &hi);
    /* 5 minutos de musica que cambia de brillo, con el juego filtrando los agudos */
    eq = 0.4f, nivel = 0.5f;
    long nb = 0, nt = 0;
    for (int k = 0; k < 600; k++) {
        brillo = fabsf(rnd());
        for (int j = 0; j < 94; j++) { tick(1, 0.4f * fabsf(rnd()), 0.4f); if (j & 1) poll(); nt++; nb += out < 1.0f; }
    }
    CHECK(nb < nt / 100, "5 min de musica muy cambiante y filtrada: falsos positivos %.2f%%", 100.0 * (double)nb / (double)nt);
    /* y aun asi reacciona a tiempo */
    int en = -1, sal = -1;
    for (int i = 0; i < 560; i++) { tick(0.4f, 1.0f, 0.4f); if (i & 1) poll(); if (en < 0 && out < 0.7f) en = i; }
    for (int i = 0; i < 560; i++) { tick(1, 0, 0.4f); if (i & 1) poll(); if (sal < 0 && out > 0.95f) sal = i; }
    CHECK(en >= 0 && en < 94, "baja en %.2f s", (double)en / 187.5);
    for (int i = 0; sal < 0 && i < 560; i++) { tick(1, 0, 0.4f); if (i & 1) poll(); if (out > 0.95f) sal = 560 + i; }
    CHECK(sal > 187 * 3 && sal < 187 * 5, "vuelve en %.2f s (espera de %.0f s)", (double)sal / 187.5, d.hold);
}

static void parte3(void) {
    arrancar();
    run(26, 1, 0, 0.4f, &a, &lo, &hi);
    /* ---- lo que fallo en consola con la v4: frases con pausas de 0,3 a 3 s ---- */
    int subidas = 0, antes = 0;
    for (int f = 0; f < 60; f++) {
        const int hab = 100 + (int)(fabsf(rnd()) * 500), pau = 56 + (int)(fabsf(rnd()) * 500);
        const float niv = 0.25f + 0.3f * fabsf(rnd());
        for (int i = 0; i < hab + pau; i++) {
            const int habla = i < hab;
            tick(habla ? niv : 1.0f, habla ? 1.0f : 0.0f, 0.4f);
            if (i & 1) poll();
            if (f == 0) { antes = 0; continue; }
            if (out > 0.9f && !antes) subidas++;
            antes = out > 0.9f;
        }
    }
    CHECK(subidas == 0, "4 minutos de charla con pausas: %d subidas en el medio", subidas);
    run(12, 1, 0, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.98f, "termina la charla: volumen normal (promedio %.2f)", a);
    run(6, 0.4f, 1.0f, 0.4f, &a, &lo, &hi);
    CHECK(a < 0.65f, "la siguiente charla vuelve a bajar igual (promedio %.2f)", a);
    duck_relearn(&d);                        /* cambia de emisora en medio de la charla */
    run(1, 0.4f, 1.0f, 0.4f, &a, &lo, &hi);
    CHECK(hi < 0.7f, "cambiar de emisora en medio de la charla: sigue baja (max %.2f)", hi);
    run(20, 1, 0, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.98f, "y despues vuelve (promedio %.2f)", a);
    /* el juego deja la radio mas baja para siempre (otra camara): no queda baja para siempre */
    run(200, 0.5f, 0, 0.4f, &a, &lo, &hi);
    run(5, 0.5f, 0, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.95f, "nivel nuevo permanente: se adapta (promedio %.2f)", a);
    run(60, 1, 0, 0.4f, &a, &lo, &hi);
    d.hold = 0.0f;
    run(3, 0.4f, 1.0f, 0.4f, &a, &lo, &hi);
    run(2, 1, 0, 0.4f, &a, &lo, &hi);
    CHECK(a > 0.98f, "con espera 0 vuelve enseguida (promedio %.2f)", a);
}

int main(int argc, char **argv) {
    const int p = argc > 1 ? atoi(argv[1]) : 0;
    for (int k = 0; k < 8; k++) otr[k].f = 0.004f * (float)(k + 1);
    if (!p || p == 1) parte1();
    if (!p || p == 2) parte2();
    if (!p || p == 3) parte3();
    CHECK(malos == 0, "la salida siempre estuvo entre %.2f y 1 (%d fuera de rango)", DK_FLOOR, malos);
    /* sin ninguna mezcla con radio en el pool: no hacer nada */
    arrancar();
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
