/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Prueba en la PC del codigo que corre dentro del juego (ingame.c, el mismo
 * archivo): un wave player simulado, el pool de buffers del mixer, y funciones
 * falsas de sceAudioOut que guardan lo que se habria mandado a los parlantes.
 *
 *   cc -O1 -o host_test tests/host_test.c ingame/ingame.c && ./host_test
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ingame/state.h"

struct rs_state st;
float ring[2 * RS_RING];
float outb[RS_GRAIN * RS_NCH];
float dmid[RS_DLY];
float dside[RS_DLY];

rs_u64 hook(rs_u64 a, rs_u64 b, rs_u64 c, rs_u64 d, rs_u64 e, rs_u64 f);
void rs_render(void);

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FALLA %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- juego simulado ---- */
static float pool[16 * 256];            /* buffers de 0x400 bytes = 256 floats */
static unsigned char mx[0x40];          /* objeto mixer: pool en +0x28 */
static rs_u64 mixer_global;             /* el global apunta al objeto */
static unsigned char wp1[0x100], wp2[0x100];
static long long frame_pos;             /* frames generados por la "emisora" */
static int old_calls;

static int dc;                          /* 1 = senal constante (el peor caso para un clic) */
static int bombo;                       /* 1 = un golpe grave cada 0,5 s; 2 = silencio */
static float kick(long long n) {
    const float t = (float)(n % 24000) / 48000.0f;
    return bombo == 2 ? 0.0f : 0.6f * expf(-t * 18.0f) * sinf(2.0f * 3.14159265f * 55.0f * t);
}
static float sig_l(long long n) { if (bombo) return kick(n); if (dc) return 0.5f; return 0.5f * sinf(2.0f * 3.14159265f * 300.0f * (float)n / 48000.0f); }
static float sig_r(long long n) { if (bombo) return kick(n); if (dc) return 0.3f; return 0.4f * sinf(2.0f * 3.14159265f * 500.0f * (float)n / 48000.0f); }

static void set_wp(unsigned char *w, unsigned short sound, unsigned short n, unsigned short id0, unsigned short id1) {
    memset(w, 0, 0x100);
    memcpy(w + 0x34, &sound, 2);
    memcpy(w + 0x78, &n, 2);
    memcpy(w + 0x8, &id0, 2);
    memcpy(w + 0xA, &id1, 2);
}

/* GenerateFrame falso: llena los buffers de canal del wave player con la senal */
static rs_u64 fake_generate(rs_u64 a, rs_u64 b, rs_u64 c, rs_u64 d, rs_u64 e, rs_u64 f) {
    (void)b; (void)c; (void)d; (void)e; (void)f;
    old_calls++;
    unsigned char *w = (unsigned char *)(uintptr_t)a;
    unsigned short id0, id1;
    memcpy(&id0, w + 0x8, 2);
    memcpy(&id1, w + 0xA, 2);
    for (int i = 0; i < 256; i++) {
        pool[id0 * 256 + i] = sig_l(frame_pos + i);
        pool[id1 * 256 + i] = sig_r(frame_pos + i);
    }
    if (w == wp1) frame_pos += 256;
    return 0xABCD;
}

/* ---- sceAudioOut falso ---- */
static int thread_created;
static void *(*thread_entry)(void *);
static int vib_threads;
static int fake_thread(rs_u64 *tid, const void *attr, void *(*entry)(void *), void *arg, const char *name) {
    (void)attr; (void)arg;
    *tid = 1;
    thread_entry = entry;
    thread_created++;
    if (name && !strcmp(name, "rs_vib")) { thread_created--, thread_entry = 0, vib_threads++; return 0; }
    CHECK(name && strcmp(name, "rs_surround") == 0, "nombre del hilo");
    return 0;
}
static int fake_init(void) { return 0; }
static int fake_open(int user, int type, int index, unsigned len, unsigned freq, unsigned param) {
    CHECK(user == 0xFF && type == 0 && index == 0 && len == 256 && freq == 48000 && param == 5,
          "sceAudioOutOpen con argumentos inesperados");
    return 0x20000000;
}
#define MAXBLK 4000
static float sent[MAXBLK][RS_GRAIN * RS_NCH];
static int nsent, stop_after;
static int extra_every;                 /* !=0: un tick extra cada N bloques (reloj del juego mas rapido) */
static int skip_every;
static int hueco;
static int burst;                       /* !=0: los ticks llegan de a dos, cada dos bloques */                  /* !=0: un tick menos cada N bloques (mas lento) */
static unsigned fill_min = 0xFFFFFFFFu, fill_max;
static int fake_output(int h, const void *p) {
    CHECK(h == 0x20000000, "handle");
    if (nsent < MAXBLK) memcpy(sent[nsent], p, sizeof sent[0]);
    nsent++;
    /* entre bloque y bloque el juego genera un tick de la radio */
    if (hueco) {                                  /* cada tanto el juego entrega un tick tarde */
        static int debe;
        if (nsent % hueco == 0) debe = 2;
        else { for (; debe; debe--) hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0); hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0); }
        if (nsent % hueco == 0) debe = 1;
    } else if (burst) {
        if (nsent % 2 == 0) { hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0); hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0); }
    } else if (!(skip_every && nsent % skip_every == 0)) hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    if (extra_every && nsent % extra_every == 0) hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    if (nsent > stop_after / 2) {
        unsigned f = st.wpos - st.rpos;
        if (f < fill_min) fill_min = f;
        if (f > fill_max) fill_max = f;
    }
    if (nsent >= stop_after) st.quit = 1;
    return 256;
}
static int fake_close(int h) { (void)h; return 0; }

static int vib_l, vib_s;
static int fake_vib(int h, const unsigned char *p) { (void)h; vib_l = p[0], vib_s = p[1]; return 0; }
static int fake_sleep(unsigned us) { (void)us; return 0; }
int vib_hook(int handle, const unsigned char *motors);

static void setup(rs_u32 mode) {
    memset(&st, 0, sizeof st);
    memset(ring, 0, sizeof ring);
    memset(dmid, 0, sizeof dmid);
    memset(dside, 0, sizeof dside);
    memset(pool, 0, sizeof pool);
    frame_pos = 0, old_calls = 0, nsent = 0, thread_created = 0, thread_entry = 0;
    rs_u64 pp = (rs_u64)(uintptr_t)pool;
    memcpy(mx + 0x28, &pp, 8);
    mixer_global = (rs_u64)(uintptr_t)mx;
    set_wp(wp1, 31, 2, 3, 4);
    set_wp(wp2, 31, 2, 5, 6);        /* otro emisor de la misma emisora (un parlante en el mundo) */

    st.old = (rs_u64)(uintptr_t)fake_generate;
    st.mixer = (rs_u64)(uintptr_t)&mixer_global;
    st.pool_off = 0x28;
    st.off_sound_id = 0x34;
    st.fn_thread = (rs_u64)(uintptr_t)fake_thread;
    st.fn_init = (rs_u64)(uintptr_t)fake_init;
    st.fn_open = (rs_u64)(uintptr_t)fake_open;
    st.fn_output = (rs_u64)(uintptr_t)fake_output;
    st.fn_close = (rs_u64)(uintptr_t)fake_close;
    st.out_buf = (rs_u64)(uintptr_t)outb;
    st.param = 5;
    st.enabled = 1;
    st.mode = mode;
    st.delay = 720;                  /* 15 ms */
    st.latency = 1024;
    st.master = 1.0f;
    st.duck = 1.0f;
    for (int k = 0; k < 8; k++) st.gain[k] = 1.0f, st.map[k] = (rs_u32)k;
    st.active = 1;
    st.target = 31;
    st.lease = 1000000;
}

static float at(int blk, int frame, int ch) { return sent[blk][frame * RS_NCH + ch]; }

int main(void) {
    /* 1. encadena siempre y devuelve lo del original */
    setup(RS_MODE_SUMAR);
    st.enabled = 0;
    CHECK(hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0) == 0xABCD, "no devuelve lo del slot anterior");
    CHECK(old_calls == 1 && st.wpos == 0 && thread_created == 0, "apagado no deberia capturar ni crear hilo");

    /* 2. crea el hilo una sola vez y captura solo al dueno */
    setup(RS_MODE_SUMAR);
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    hook((rs_u64)(uintptr_t)wp2, 0, 0, 0, 0, 0);
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    CHECK(thread_created == 1 && st.thr_flag == RS_THR_OK, "hilo: %d creados, flag %u", thread_created, st.thr_flag);
    CHECK(st.wpos == 512 && st.foreign == 1, "captura: wpos %u, ajenos %u", st.wpos, st.foreign);
    CHECK(fabsf(ring[2 * 10] - sig_l(10)) < 1e-6f && fabsf(ring[2 * 10 + 1] - sig_r(10)) < 1e-6f, "el anillo no tiene la senal");
    CHECK(pool[3 * 256 + 10] != 0.0f, "modo sumar no debe tocar el audio del juego");

    /* 3. otra emisora o permiso vencido: nada */
    setup(RS_MODE_SUMAR);
    st.target = 14;
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    CHECK(st.wpos == 0, "capturo una emisora que no es la sintonizada");
    setup(RS_MODE_SUMAR);
    st.lease = 3;
    for (int i = 0; i < 5; i++) hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    CHECK(st.wpos == 2 * 256, "el permiso no vencio: wpos %u", st.wpos);

    /* 4. el hilo completo en modo sumar */
    setup(RS_MODE_SUMAR);
    st.chime_ms = 0;
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    stop_after = 400;
    CHECK(thread_entry != 0, "sin hilo");
    thread_entry(0);
    CHECK(nsent == 400 && st.running == 0 && st.open_rc == 0, "el hilo no termino bien (%d bloques)", nsent);
    CHECK(st.primes == 1 && st.under == 0, "arranques %u, faltantes %u", st.primes, st.under);
    float maxf = 0, maxc = 0, maxs = 0;
    for (int b = 100; b < 400; b++)
        for (int i = 0; i < 256; i++) {
            maxf = fmaxf(maxf, fmaxf(fabsf(at(b, i, RS_FL)), fabsf(at(b, i, RS_FR))));
            maxc = fmaxf(maxc, fabsf(at(b, i, RS_C)));
            maxs = fmaxf(maxs, fabsf(at(b, i, RS_SL)));
        }
    CHECK(maxf == 0.0f, "modo sumar: los frontales deberian ir en cero (%f)", maxf);
    CHECK(maxc > 0.2f && maxs > 0.2f, "centro %f, trasero %f", maxc, maxs);
    /* el trasero es el centro (mid) de hace 'delay' frames, mas el side */
    {
        int b = 200, i = 100;
        float c_now = at(b, i, RS_C);
        float sl = at(b, i, RS_SL), sr = at(b, i, RS_SR);
        /* SL + SR = 1,2 * mid retardado; el mid retardado aparece en C 'delay' frames antes */
        int fi = b * 256 + i - 720, bb = fi / 256, ii = fi % 256;
        float c_then = at(bb, ii, RS_C);
        CHECK(fabsf((sl + sr) - 1.2f * c_then) < 1e-4f, "retardo Haas: SL+SR %f vs 1,2*C(t-15ms) %f", sl + sr, 1.2f * c_then);
        (void)c_now;
    }

    /* 5. se corta la radio (baja del auto): se apaga sin clic */
    setup(RS_MODE_SUMAR);
    st.chime_ms = 0;
    dc = 1;
    for (int i = 0; i < 8; i++) hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    for (int b = 0; b < 3; b++) { rs_render(); memcpy(sent[b], outb, sizeof outb); hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0); }
    st.active = 0;                       /* el payload ve que no hay vehiculo */
    float maxstep = 0, prev = sent[2][255 * RS_NCH + RS_C];
    for (int b = 3; b < 20; b++) {
        rs_render();
        memcpy(sent[b], outb, sizeof outb);
        for (int i = 0; i < 256; i++) {
            float v = outb[i * RS_NCH + RS_C];
            maxstep = fmaxf(maxstep, fabsf(v - prev));
            prev = v;
        }
    }
    CHECK(st.under >= 1, "no detecto el corte");
    CHECK(fabsf(sent[19][100 * RS_NCH + RS_C]) < 1e-6f && fabsf(sent[19][100 * RS_NCH + RS_SL]) < 1e-6f, "no quedo en silencio");
    CHECK(maxstep < 0.01f, "salto de %f al cortarse (clic)", maxstep);
    dc = 0;

    /* 6. modo reemplazar: frontales nuestros y la radio del juego en cero */
    setup(RS_MODE_REEMPLAZAR);
    st.chime_ms = 0;
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    CHECK(pool[3 * 256 + 10] != 0.0f, "silencio el juego sin puerto abierto");
    stop_after = 50;
    thread_entry(0);
    st.running = 1, st.open_rc = 0x20000000;     /* como si el hilo siguiera vivo */
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    CHECK(pool[3 * 256 + 10] == 0.0f && pool[4 * 256 + 10] == 0.0f && st.zeroed >= 1, "no silencio la radio del juego");
    maxf = 0;
    for (int b = 20; b < 50; b++)
        for (int i = 0; i < 256; i++) maxf = fmaxf(maxf, fabsf(at(b, i, RS_FL)));
    CHECK(maxf > 0.3f, "modo reemplazar: frontal izquierdo %f", maxf);

    /* 7. tono de prueba: primero el trasero izquierdo, despues el derecho, mapa respetado */
    setup(RS_MODE_SUMAR);
    st.chime_ms = 400;
    st.map[RS_SL] = 6, st.map[RS_BL] = 4;        /* intercambio para ver que usa el mapa */
    st.active = 0;
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    stop_after = 80;
    thread_entry(0);
    float a6 = 0, a5 = 0, a4 = 0;
    for (int b = 0; b < 30; b++) for (int i = 0; i < 256; i++) a6 = fmaxf(a6, fabsf(at(b, i, 6))), a4 = fmaxf(a4, fabsf(at(b, i, 4)));
    for (int b = 45; b < 70; b++) for (int i = 0; i < 256; i++) a5 = fmaxf(a5, fabsf(at(b, i, 5)));
    CHECK(a6 > 0.2f && a4 < 1e-6f && a5 > 0.2f, "tono: indice 6 %f, 4 %f, 5 %f", a6, a4, a5);
    CHECK(fabsf(at(79, 0, 6)) < 1e-6f && fabsf(at(79, 0, 5)) < 1e-6f, "el tono no termino");

    /* 8. mezcla "todos los parlantes": los traseros son L y R tal cual, con el retardo */
    setup(RS_MODE_SUMAR);
    st.chime_ms = 0;
    st.mix = RS_MIX_TODOS;
    st.delay = 0;
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    stop_after = 60;
    thread_entry(0);
    {
        float d = 0, lvl = 0;
        for (int b = 30; b < 60; b++)
            for (int i = 0; i < 256; i++) {
                float c = at(b, i, RS_C), sl = at(b, i, RS_SL), sr = at(b, i, RS_SR);
                /* C = (L+R)/2 del mismo frame, y SL/SR = L/R: (SL+SR)/2 tiene que dar C */
                d = fmaxf(d, fabsf((sl + sr) * 0.5f - c));
                d = fmaxf(d, fabsf(at(b, i, RS_BL) - sl) + fabsf(at(b, i, RS_BR) - sr));
                lvl = fmaxf(lvl, fabsf(sl));
            }
        CHECK(d < 1e-5f && lvl > 0.3f, "mezcla todos: diferencia %f, nivel %f", d, lvl);
    }

    /* 9. el atraso no deriva: reloj del juego 1%% mas rapido o mas lento que el puerto */
    for (int dir = 0; dir < 2; dir++) {
        setup(RS_MODE_SUMAR);
        st.chime_ms = 0;
        st.latency = 640;            /* el minimo que aguanta un tick tarde */
        extra_every = dir == 0 ? 100 : 0;
        skip_every = dir == 1 ? 100 : 0;
        fill_min = 0xFFFFFFFFu, fill_max = 0;
        hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
        stop_after = 3000;               /* 16 s */
        thread_entry(0);
        CHECK(st.over == 0 && st.under == 0, "deriva %s: saltos %u, faltantes %u", dir ? "lenta" : "rapida", st.over, st.under);
        CHECK(fill_max < 640 + 600 && fill_min + 0u >= 256, "deriva %s: el anillo fue de %u a %u frames (objetivo 640)",
              dir ? "lenta" : "rapida", fill_min, fill_max);
        printf("deriva %s: anillo entre %u y %u frames, velocidad %.4f\n", dir ? "lenta " : "rapida", fill_min, fill_max, st.step);
    }
    extra_every = skip_every = 0;

    /* 10. ticks en rafaga (el juego genera de a dos): sin cortes ni saltos */
    setup(RS_MODE_SUMAR);
    st.chime_ms = 0;
    st.latency = 640;
    burst = 1;
    fill_min = 0xFFFFFFFFu, fill_max = 0;
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    stop_after = 2000;
    thread_entry(0);
    burst = 0;
    CHECK(st.over == 0 && st.under == 0, "rafagas: saltos %u, faltantes %u", st.over, st.under);
    printf("rafagas: anillo entre %u y %u frames\n", fill_min, fill_max);

    /* 11. dialogo: con duck en 0.3 baja todo parejo y sin saltos entre muestras */
    setup(RS_MODE_SUMAR);
    st.chime_ms = 0;
    dc = 1;
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    hook((rs_u64)(uintptr_t)wp2, 0, 0, 0, 0, 0);
    CHECK(st.src0 == 3 && st.src1 == 4 && st.fsrc_n > 0, "buffers anotados: %u %u, ajenos %u", st.src0, st.src1, st.fsrc_n);
    stop_after = 120;
    thread_entry(0);
    const float full = at(119, 0, RS_C);
    st.quit = 0, st.duck = 0.3f, nsent = 0;
    thread_entry(0);
    {
        float jump = 0;
        for (int b = 61; b < 120; b++)
            for (int i = 0; i < 256; i++) {
                const float prev = i ? at(b, i - 1, RS_C) : at(b - 1, 255, RS_C);
                jump = fmaxf(jump, fabsf(at(b, i, RS_C) - prev));
            }
        const float r = at(119, 0, RS_C) / full;
        CHECK(fabsf(r - 0.3f) < 0.02f, "dialogo: quedo en %.3f del nivel", r);
        CHECK(jump < 0.02f, "dialogo: salto de %.4f entre muestras", jump);
    }
    dc = 0;

    /* 12. valores invalidos por todos lados: nunca salen al puerto y se recupera solo.
     * (v3: un NaN en `duck` quedaba en `vol` y dejaba muda la consola hasta bajar del auto) */
    const float malo[] = {NAN, INFINITY, -INFINITY, 1e30f};
    for (int k = 0; k < 4; k++) {
        setup(RS_MODE_SUMAR);
        st.chime_ms = 0;
        hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
        stop_after = 60;
        thread_entry(0);
        st.duck = st.vol = st.lp1 = st.lp2 = st.last[0] = st.fade = st.gain[RS_LFE] = malo[k];
        ring[2 * ((st.wpos - 100) & (RS_RING - 1))] = malo[k];
        st.quit = 0, nsent = 0, stop_after = 10;
        thread_entry(0);
        int inval = 0;
        for (int b = 0; b < 10; b++)
            for (int i = 0; i < 256; i++)
                for (int c = 0; c < 8; c++) { const float v = at(b, i, c); inval += !(v >= -1.0f && v <= 1.0f); }
        CHECK(inval == 0, "valor invalido %d: %d muestras invalidas al puerto", k, inval);
        st.duck = 1.0f, st.gain[RS_LFE] = 1.0f;
        for (int i = 0; i < 2 * (int)RS_RING; i++) if (!isfinite(ring[i]) || fabsf(ring[i]) > 8) ring[i] = 0;
        st.quit = 0, nsent = 0, stop_after = 120;
        thread_entry(0);
        float pc = 0, plfe = 0;
        for (int i = 0; i < 256; i++) pc = fmaxf(pc, fabsf(at(119, i, RS_C))), plfe = fmaxf(plfe, fabsf(at(119, i, RS_LFE)));
        CHECK(pc > 0.05f && plfe > 0.001f, "valor invalido %d: no volvio el sonido (C %.3f, LFE %.4f)", k, pc, plfe);
    }

    /* 13. margen automatico: con el buffer en 6 ms y ticks que llegan tarde, los cortes se terminan solos */
    setup(RS_MODE_SUMAR);
    st.chime_ms = 0, st.latency = 288, hueco = 50;
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    stop_after = 3000;
    thread_entry(0);
    {
        const unsigned u0 = st.under, j0 = st.jitters;
        CHECK(u0 > 0 && j0 > 0 && st.lat_extra > 0, "margen: faltantes %u, cortos %u, extra %u", u0, j0, st.lat_extra);
        st.quit = 0, nsent = 0;
        thread_entry(0);
        CHECK(st.under == u0, "margen: siguieron los cortes (%u y despues %u)", u0, st.under - u0);
        printf("margen automatico: %u cortes al principio, 0 despues; quedo en +%u frames\n", u0, st.lat_extra);
        /* una pausa no cuenta como atraso */
        const unsigned e0 = st.lat_extra;
        hueco = 0;
        for (int i = 0; i < 400; i++) rs_render();
        for (int i = 0; i < 12; i++) hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
        rs_render();
        CHECK(st.under == u0 + 1 && st.lat_extra == e0 && st.playing, "margen: una pausa lo cambio (%u -> %u)", e0, st.lat_extra);
    }

    /* 14. vibracion: sigue a los golpes, calla en silencio y respeta la del juego */
    setup(RS_MODE_SUMAR);
    st.chime_ms = 0, st.vib_on = 1, st.vib_gain = 1.0f, st.pad_handle = 7, st.fn_usleep = (rs_u64)(uintptr_t)fake_sleep, bombo = 1, vib_threads = 0;
    st.fn_vib = (rs_u64)(uintptr_t)fake_vib;
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    CHECK(vib_threads == 1 && st.vib_entry && st.vthr_flag == RS_THR_OK, "vibracion: %d hilos", vib_threads);
    for (int i = 0; i < 4; i++) hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
    {
        int golpes = 0, alto = 0, minimo = 255, maximo = 0;
        for (int b = 0; b < 1875; b++) {            /* 10 s = 20 golpes */
            rs_render();
            hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0);
            if (b < 375) continue;                  /* 2 s para tomar el nivel */
            const int v = (int)st.rumble;
            if (!alto && v > 150) alto = 1, golpes++;
            if (alto && v < 60) alto = 0;
            minimo = v < minimo ? v : minimo, maximo = v > maximo ? v : maximo;
        }
        CHECK(golpes >= 15 && golpes <= 17 && minimo == 0, "vibracion: %d golpes en 8 s (deberian ser 16), entre %d y %d", golpes, minimo, maximo);
        printf("vibracion: %d golpes en 8 s, entre %d y %d\n", golpes, minimo, maximo);
        st.running = 1, st.rumble = 120;
        unsigned char suave[2] = {40, 9}, fuerte[2] = {250, 3};
        vib_hook(7, suave);
        CHECK(vib_l == 120 && vib_s == 9, "vibracion: con una suave del juego salio %d/%d", vib_l, vib_s);
        vib_hook(7, fuerte);
        CHECK(vib_l == 250 && vib_s == 3, "vibracion: con una fuerte del juego salio %d/%d", vib_l, vib_s);
        vib_hook(8, suave);
        CHECK(vib_l == 40, "vibracion: toco otro mando");
        st.vib_on = 0;
        vib_hook(7, suave);
        CHECK(vib_l == 40, "vibracion: apagada y suma igual");
        st.vib_on = 1, st.vib_gain = NAN, st.venv = NAN, st.vavg = INFINITY, st.vmax = NAN;
        rs_render();
        CHECK(st.rumble == 0, "vibracion: con valores invalidos da %u", st.rumble);
        st.vib_gain = 1.0f, bombo = 2;
        for (int b = 0; b < 400; b++) { hook((rs_u64)(uintptr_t)wp1, 0, 0, 0, 0, 0); rs_render(); }
        CHECK(st.rumble == 0, "vibracion: en silencio da %u", st.rumble);
        bombo = 0;
    }

    printf("%s (%d fallas)\n", fails ? "MAL" : "todo bien", fails);
    return fails != 0;
}
