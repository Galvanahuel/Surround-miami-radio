/* SPDX-License-Identifier: GPL-3.0-or-later
 * Prueba en la PC de las opciones en la rueda (wheel.h) contra un juego simulado: el radio
 * manager, la tabla de textos, la cola de avisos y el mando, con las direcciones reales. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static int hablar = 1;
static void L(const char *f, ...) { if (!hablar) return; va_list a; va_start(a, f); printf("       "); vprintf(f, a); puts(""); va_end(a); }

/* memoria del juego: tramos sueltos; cualquier otra direccion no existe */
static struct tramo { uint64_t va; size_t n; uint8_t *p; int fijo; } tr[600];
static int ntr, escrituras, malas;
static uint8_t *mapa(uint64_t va, size_t n, int fijo) {
    tr[ntr] = (struct tramo){va, n, calloc(1, n), fijo};
    return tr[ntr++].p;
}
static uint8_t *en(uint64_t va, size_t n, int esc) {
    for (int i = 0; i < ntr; i++)
        if (va >= tr[i].va && va + n <= tr[i].va + tr[i].n) return esc && tr[i].fijo ? NULL : tr[i].p + (va - tr[i].va);
    return NULL;
}
static int gm_rd(uint64_t va, void *d, size_t n) { uint8_t *p = en(va, n, 0); if (!p) return 0; memcpy(d, p, n); return 1; }
static int gm_wr(uint64_t va, const void *s, size_t n) {
    uint8_t *p = en(va, n, 1);
    escrituras++;
    if (!p) { malas++; return 0; }
    memcpy(p, s, n);
    return 1;
}
#include "../wheel.h"

static int fails;
#define CHECK(c, ...) do { int ok_ = !!(c); printf("%s ", ok_ ? "ok   " : "FALLA"); printf(__VA_ARGS__); puts(""); fails += !ok_; } while (0)
#define P32(va) (*(uint32_t *)en(va, 4, 0))
#define P64(va) (*(uint64_t *)en(va, 8, 0))

#define BASE 0x400000ull
#define MGR  0x1000000000ull
#define NST  22
#define AREA 0xEDA0000ull
#define COLA 0x1200000000ull
static uint64_t st(int i) { return 0x1100000000ull + (uint64_t)i * 0x1000; }
static uint32_t hs(int i) { return i == 21 ? WH_HIDDEN : 0x9E3779B1u * (uint32_t)(i + 3); }
static uint64_t objeto(int i) { return 0x1300000000ull + (uint64_t)i * 0x40; }
static uint64_t letra(int i) { return 0x1310000000ull + (uint64_t)i * 0x40; }
#define TIENDAS 300

/* mete un texto en un deposito, como la tabla del juego */
static void meter(int tienda, uint32_t ng, uint32_t h, uint64_t obj) {
    const uint64_t gr = 0x1500000000ull + (uint64_t)tienda * 0x100000;
    for (uint32_t g = (h >> 7) & (ng - 1);; g = (g + 1) & (ng - 1)) {
        uint8_t *b = en(gr + g * 0x110, 0x110, 0);
        for (int i = 0; i < 16; i++) if (b[i] & 0x80) {
            b[i] = h & 0x7F, memcpy(b + 0x10 + i * 16, &h, 4), memcpy(b + 0x18 + i * 16, &obj, 8);
            return;
        }
    }
}

/* la rueda del juego */
static int elegida;
static char etiqueta[300];
static void leer(uint64_t p, char *o, size_t n) { size_t i = 0; for (; i < n - 1; i++) { uint8_t *c = en(p + i, 1, 0); if (!c || !*c) break; o[i] = (char)*c; } o[i] = 0; }
static void etiquetar(void) { leer(P64(objeto(elegida) + 8), etiqueta, sizeof etiqueta); }
static int atiende = 1, atendidos;
static void juego(void) {                      /* un cuadro: el script saca los avisos */
    uint32_t *q = (uint32_t *)en(COLA + 0x10 + 5 * 0x20, 0x20, 0);
    while (atiende && q[3]) {
        struct wh_event e;
        gm_rd(P64(COLA + 0x10 + 5 * 0x20 + 0x18) + q[4] * sizeof e, &e, sizeof e);
        q[4] = (q[4] + 1) % q[2], q[3]--;
        if (e.id == WH_SELECT) elegida = (int)e.index, etiquetar(), atendidos++;
    }
}
static void elegir(int i) {                    /* el jugador mueve la seleccion */
    uint32_t *q = (uint32_t *)en(COLA + 0x10 + 5 * 0x20, 0x20, 0);
    struct wh_event e = {WH_SELECT, (uint32_t)i, 0xBAAC2D0D00000000ull | WH_RADIOLIST, 0, 7};
    memcpy(en(P64(COLA + 0x10 + 5 * 0x20 + 0x18) + q[5] * sizeof e, sizeof e, 0), &e, sizeof e);
    q[5] = (q[5] + 1) % q[2], q[3]++;
    juego();
}
static void rueda(int abierta) {
    P32(MGR + 0xD78 + 0x14) = abierta ? 1 : 0;
    if (abierta) elegir(elegida);
}
static void mando(uint32_t b) { P32(BASE + 0xE063630 + 0x30) = b; }

static struct wheel w;
static double t = 100;
static int ult[4];
static void girar(double seg, int quiere) {
    for (int i = 0; i < (int)(seg / 0.01); i++) {
        ult[wheel_step(&w, MGR, st(elegida), quiere, t)]++;
        if (i % 3 == 0) juego();
        t += 0.01;
    }
}
static void toque(uint32_t b, double seg) { mando(b | 0x8000); girar(seg, 1); mando(0x8000); girar(0.05, 1); }

int main(void) {
    uint8_t *m = mapa(MGR, 0x2000, 0);
    (void)m;
    for (int i = 0; i < NST; i++) {
        mapa(st(i), 0x400, 1), mapa(st(i) + 0x800, 0x40, 1);
        P64(MGR + 0x40 + 8 * i) = st(i), P64(st(i) + 0x368) = st(i) + 0x800, P32(st(i) + 0x808) = hs(i);
    }
    P32(MGR + 0x964) = NST;
    mapa(BASE + 0xE063000, 0x1000, 1), mapa(BASE + 0xE768000, 0x1000, 1), mapa(BASE + 0xE76B000, 0x1000, 1);
    mapa(AREA, 0x8000, 0);
    mapa(objeto(0), 0x1000, 0), mapa(letra(0), 0x1000, 1);
    P64(BASE + 0xE76B238) = 0x1400000000ull, P32(BASE + 0xE76B240) = 0x48, P32(BASE + 0xE76B244) = TIENDAS;
    P64(BASE + 0xE76B258) = 0x1410000000ull;
    mapa(0x1400000000ull, TIENDAS * 0x48, 1), mapa(0x1410000000ull, TIENDAS / 8 + 1, 1);
    for (int i = 0; i < TIENDAS; i++) {
        if (i % 5 == 1) continue;                      /* hueco */
        const uint32_t ng = i == 200 ? 4 : 1;
        en(0x1410000000ull, 1, 0)[i >> 3] |= (uint8_t)(1 << (i & 7));
        const uint64_t a = 0x1420000000ull + (uint64_t)i * 0x100, gr = 0x1500000000ull + (uint64_t)i * 0x100000;
        mapa(a, 0x40, 1), P64(0x1400000000ull + i * 0x48) = a, P64(a) = a + 0x20;
        P32(a + 0x20) = ng, P64(a + 0x28) = gr;
        uint8_t *g = mapa(gr, ng * 0x110, 1);
        for (uint32_t k = 0; k < ng; k++) memset(g + k * 0x110, 0x80, 16);
    }
    for (int i = 0; i < NST; i++) {
        P64(objeto(i)) = BASE + 0xA3B7D20, P64(objeto(i) + 8) = letra(i);
        sprintf((char *)en(letra(i), 0x40, 0), "Emisora %d FM", i);
        if (i != 7) meter(i == 9 ? 33 : 200, i == 9 ? 1 : 4, hs(i), objeto(i));   /* la 7 no tiene nombre; la 9, en otro */
    }
    mapa(COLA, 0x210, 0), mapa(COLA + 0x1000, 6 * 24, 0), mapa(COLA + 0x2000, 0x40, 1);
    P64(BASE + 0xE7688E0) = COLA + 0x2000, P32(COLA + 0x2030) = 0x10000001u, P64(COLA + 0x2038) = COLA;
    memset(en(COLA, 16, 0), 0x80, 16), en(COLA, 16, 0)[5] = 0x1C;
    uint32_t q0[4] = {WH_LISTENER, 0, 6, 0};
    memcpy(en(COLA + 0x10 + 5 * 0x20, 16, 0), q0, 16), P64(COLA + 0x10 + 5 * 0x20 + 0x18) = COLA + 0x1000;
    P64(MGR + 0xD78 + 0x18) = MGR + 0x1800, P64(MGR + 0x1800) = BASE + 0xA2EE5A8, P32(MGR + 0x1808) = 1;

    wheel_reset(&w, BASE, AREA);
    wheel_recover(&w);
    wheel_options(&w, "Volumen: Normal (45)");
    elegida = 3;
    int e0 = escrituras;
    girar(5, 0);
    CHECK(escrituras == e0, "a pie: no escribe nada");
    girar(30, 1);
    int bien = 0;
    for (int i = 0; i < NST; i++) { leer(P64(objeto(i) + 8), etiqueta, sizeof etiqueta); bien += strstr(etiqueta, "~n~Volumen: Normal (45)") && !strncmp(etiqueta, "Emisora", 7); }
    CHECK(bien == NST - 2, "en el auto: %d de %d emisoras muestran las opciones (una no tiene nombre, otra es ajena)", bien, NST);
    CHECK(P64(objeto(21) + 8) == letra(21), "la emisora oculta, de otros mods, no se toca");

    memset(ult, 0, sizeof ult);
    mando(WH_BTN_TRI | WH_BTN_SQ);
    girar(0.5, 1);
    CHECK(!ult[1] && !ult[2] && !ult[3], "rueda cerrada: los botones no hacen nada");
    rueda(1);
    girar(1.5, 1);
    CHECK(!ult[1] && !ult[2] && !ult[3], "apretados desde antes de abrirla: no cuentan");
    CHECK(strstr(etiqueta, "Normal (45)"), "al abrir se ve: %s", etiqueta);
    mando(0x8000);
    girar(0.1, 1);
    toque(WH_BTN_TRI, 0.15);
    CHECK(ult[WH_VOL] == 1 && !ult[WH_MIX] && !ult[WH_VIB], "triangulo: volumen, una vez");
    wheel_options(&w, "Volumen: Alto (80)");
    girar(1, 1);
    CHECK(strstr(etiqueta, "Emisora 3 FM~n~Volumen: Alto (80)") && w.served == 1, "sin mover la rueda se ve: %s", etiqueta);
    toque(WH_BTN_SQ, 0.15);
    CHECK(ult[WH_MIX] == 1 && !ult[WH_VIB], "cuadrado corto: mezcla");
    toque(WH_BTN_SQ, 2.0);
    CHECK(ult[WH_MIX] == 1 && ult[WH_VIB] == 1, "cuadrado mantenido: vibracion, una vez y sin mezcla");
    elegida = 9, elegir(9);
    girar(0.5, 1);
    CHECK(strstr(etiqueta, "Emisora 9 FM~n~Volumen: Alto (80)"), "al mover la seleccion: %s", etiqueta);

    /* el juego no atiende los avisos */
    atiende = 0, hablar = 0;
    for (int k = 0; k < 3; k++) { char o[40]; sprintf(o, "Prueba %d", k); wheel_options(&w, o); girar(4, 1); }
    hablar = 1;
    CHECK(w.off && !wheel_visible(&w, st(9)), "si el juego no atiende: a la segunda se apaga el refresco");
    CHECK(P32(COLA + 0x10 + 5 * 0x20 + 12) == 0, "y la cola queda vacia, como estaba");
    atiende = 1;
    rueda(0);

    /* el juego reescribe un nombre y libera otro */
    P64(objeto(4) + 8) = letra(5);
    P64(objeto(5)) = 0x1234, P64(objeto(5) + 8) = 0x77;
    girar(2, 1);
    leer(P64(objeto(4) + 8), etiqueta, sizeof etiqueta);
    CHECK(!strncmp(etiqueta, "Emisora 5 FM~n~", 15), "el juego cambio un nombre: se vuelve a poner sobre el nuevo");
    CHECK(P64(objeto(5) + 8) == 0x77, "el juego libero un texto: no se escribe ahi");
    P64(objeto(4) + 8) = letra(4), P64(objeto(5)) = BASE + 0xA3B7D20, P64(objeto(5) + 8) = letra(5);
    w.next_miss = 0;
    girar(8, 1);

    /* el payload muere: el siguiente devuelve todo */
    struct wheel nuevo;
    wheel_reset(&nuevo, BASE, AREA);
    wheel_recover(&nuevo);
    bien = 0;
    for (int i = 0; i < NST; i++) bien += P64(objeto(i) + 8) == letra(i);
    CHECK(bien == NST, "el payload murio con los textos puestos: el siguiente devuelve %d de %d", bien, NST);
    w = nuevo;
    wheel_options(&w, "Volumen: Normal (45)");
    girar(30, 1);
    girar(0.1, 0);
    bien = 0;
    for (int i = 0; i < NST; i++) bien += P64(objeto(i) + 8) == letra(i);
    CHECK(bien == NST, "al bajar del auto: %d de %d nombres originales", bien, NST);
    CHECK(malas == 0, "ninguna escritura fuera de lugar (%d de %d)", malas, escrituras);

    /* basura en vez de estructuras: ni escribe ni se cuelga */
    unsigned rs = 7;
    int antes = malas;
    hablar = 0;
    for (int v = 0; v < 400; v++) {
        for (int i = 0; i < ntr; i++) if (tr[i].va != AREA && (rs = rs * 1664525u + 1013904223u) >> 28 == 0)
            for (int k = 0; k < 6; k++) { rs = rs * 1664525u + 1013904223u; tr[i].p[(rs >> 8) % tr[i].n] = (uint8_t)(rs >> 3); }
        girar(0.5, (v / 7) & 1);
    }
    hablar = 1;
    CHECK(1, "200 s con la memoria del juego llena de basura (%d escrituras rechazadas)", malas - antes);
    printf(fails ? "wheel: %d FALLAS\n" : "wheel: todo bien (%d fallas)\n", fails);
    return fails != 0;
}
