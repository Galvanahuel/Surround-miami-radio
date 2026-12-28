/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * El payload completo (main.c, el mismo archivo) en una consola simulada: reloj, procesos,
 * memoria del juego, red. Se repiten las fallas vistas en la consola con la v4: el kernel
 * niega el permiso del bloque, la consola duerme y el menu web queda mudo, otro programa
 * usa el puerto, el hilo de audio se muere, se cierra el juego. El reloj es falso: las dos
 * horas de reposo no se esperan. */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int f_socket(int, int, int), f_bind(int, const void *, int), f_listen(int, int), f_accept(int, void *, void *);
static int f_connect(int, const void *, int), f_close(int), f_fcntl(int, int, ...), f_name(int, struct sockaddr *, void *);
static ssize_t f_send(int, const void *, size_t, int), f_recv(int, void *, size_t, int);
static int f_clock(struct timespec *), f_usleep(unsigned), f_rename(const char *, const char *), f_mkdir(const char *);
static void f_exit(int);

#define socket f_socket
#define bind(a, b, c) f_bind(a, b, (int)(c))
#define listen f_listen
#define accept(a, b, c) f_accept(a, b, c)
#define connect(a, b, c) f_connect(a, b, (int)(c))
#define setsockopt(a, b, c, d, e) ((void)(d), 0)
#define getsockname(a, b, c) f_name(a, b, c)
#define send f_send
#define recv f_recv
#define close f_close
#define fcntl f_fcntl
#define clock_gettime(a, b) f_clock(b)
#define usleep(n) f_usleep((unsigned)(n))
#define rename f_rename
#define mkdir(a, b) f_mkdir(a)
#define _exit f_exit
#define main mod_main
#define DIR_ "build/consola"
#include "../main.c"
#undef main
#undef close
#undef fcntl
#undef rename
#undef mkdir

static int fails;
#define CHECK(c, ...) do { const int ok_ = !!(c); printf("%s ", ok_ ? "ok   " : "FALLA"); printf(__VA_ARGS__); puts(""); fails += !ok_; } while (0)

/* ---- reloj, archivos */
static double T = 1000;
static jmp_buf fin;
static void paso(double dt);
static int f_clock(struct timespec *t) { t->tv_sec = (time_t)T; t->tv_nsec = (long)((T - (double)(time_t)T) * 1e9); return 0; }
static int f_usleep(unsigned us) { T += us / 1e6; paso(us / 1e6); return 0; }
static void f_exit(int c) { longjmp(fin, 100 + c); }
static int f_rename(const char *a, const char *b) { remove(b); return rename(a, b); }
static int f_mkdir(const char *p) {
#ifdef _WIN32
    return mkdir(p);
#else
    return mkdir(p, 0777);
#endif
}

/* ---- red: conexiones en memoria */
struct so { int uso, escucha, puerto, muda, rota, par, cerrado, cola[8], nc; char *in; size_t n, at; };
static struct so so[64];
static int ajeno;                        /* puerto que tiene otro programa */
#define SO(fd) (&so[(fd) - 1000])
static int f_socket(int a, int b, int c) {
    (void)a, (void)b, (void)c;
    for (int i = 0; i < 64; i++) if (!so[i].uso) { memset(&so[i], 0, sizeof so[i]); so[i].uso = 1, so[i].par = -1; return 1000 + i; }
    errno = EMFILE;
    return -1;
}
static struct so *oyente(int p) { for (int i = 0; i < 64; i++) if (so[i].uso && so[i].escucha && so[i].puerto == p) return &so[i]; return NULL; }
static int f_bind(int fd, const void *a, int n) {
    (void)n;
    const int p = ntohs(((const struct sockaddr_in *)a)->sin_port);
    if (oyente(p) || p == ajeno) { errno = EADDRINUSE; return -1; }
    SO(fd)->puerto = p;
    return 0;
}
static int f_listen(int fd, int n) { (void)n; SO(fd)->escucha = 1; return 0; }
static int f_accept(int fd, void *a, void *n) {
    (void)a, (void)n;
    struct so *s = SO(fd);
    if (s->rota) { errno = EBADF; return -1; }
    if (s->muda || !s->nc) { errno = EAGAIN; return -1; }
    const int c = s->cola[0];
    memmove(s->cola, s->cola + 1, sizeof s->cola - sizeof s->cola[0]);
    s->nc--;
    return c;
}
static int f_connect(int fd, const void *a, int n) {
    (void)n;
    const int p = ntohs(((const struct sockaddr_in *)a)->sin_port);
    if (p == 53) return 0;
    struct so *l = oyente(p);
    if (!l || l->rota || l->nc >= 8) { errno = ECONNREFUSED; return -1; }
    const int c = f_socket(0, 0, 0);
    SO(c)->par = fd, SO(fd)->par = c;
    l->cola[l->nc++] = c;
    return 0;
}
static int f_name(int fd, struct sockaddr *a, void *n) {
    (void)fd, (void)n;
    struct sockaddr_in *s = (struct sockaddr_in *)a;
    s->sin_addr.s_addr = htonl(0xC0A80132);
    return 0;
}
static int f_close(int fd) {
    if (fd < 1000) return close(fd);
    struct so *s = SO(fd);
    if (s->par >= 0) SO(s->par)->cerrado = 1, SO(s->par)->par = -1;
    while (s->nc) f_close(s->cola[--s->nc]);
    free(s->in);
    memset(s, 0, sizeof *s);
    return 0;
}
static int f_fcntl(int fd, int c, ...) { (void)fd, (void)c; return 0; }
static ssize_t f_send(int fd, const void *b, size_t n, int fl) {
    (void)fl;
    if (SO(fd)->par < 0) { errno = EPIPE; return -1; }
    struct so *p = SO(SO(fd)->par);
    p->in = realloc(p->in, p->n + n);
    memcpy(p->in + p->n, b, n), p->n += n;
    return (ssize_t)n;
}
static ssize_t f_recv(int fd, void *b, size_t n, int fl) {
    (void)fl;
    struct so *s = SO(fd);
    if (s->at == s->n) { errno = EAGAIN; return s->cerrado ? 0 : -1; }
    if (n > s->n - s->at) n = s->n - s->at;
    memcpy(b, s->in + s->at, n), s->at += n;
    return (ssize_t)n;
}

/* el celular */
static int cel = -1;
static void pedir(int puerto, const char *que) {
    char q[200];
    struct sockaddr_in a = {.sin_port = htons((uint16_t)puerto)};
    if (cel >= 0) f_close(cel);
    cel = f_socket(0, 0, 0);
    if (f_connect(cel, &a, 0) != 0) { f_close(cel), cel = -1; return; }
    snprintf(q, sizeof q, "GET %s HTTP/1.1\r\n\r\n", que);
    f_send(cel, q, strlen(q), 0);
}
static const char *respuesta(void) {     /* el cuerpo, o "" si no contesto */
    static char r[70000];
    r[0] = 0;
    if (cel < 0 || !SO(cel)->n) return r;
    const size_t n = SO(cel)->n < sizeof r - 1 ? SO(cel)->n : sizeof r - 1;
    memcpy(r, SO(cel)->in, n), r[n] = 0;
    const char *b = strstr(r, "\r\n\r\n");
    return b ? b + 4 : "";
}

/* ---- el juego */
#define BASE   0x400000ull
#define IMG    0xEC00000ull              /* modulo + bloques */
#define HEAP   0x1000000000ull
#define NHEAP  0x400000ull
static uint8_t *img, *heap;
static int pid_juego, negar_rwx, mmaps, avisos, soltar_hilo;
static char aviso[600];
static uint8_t mapeado[IMG >> 14], prot[IMG >> 14];
static uint8_t *va(uint64_t a, size_t n) {
    if (a >= HEAP && a + n <= HEAP + NHEAP) return heap + (a - HEAP);
    if (a < BASE || a + n > BASE + IMG) return NULL;
    if (!mapeado[(a - BASE) >> 14] || !mapeado[(a - BASE + n - 1) >> 14]) return NULL;
    return img + (a - BASE);
}
static void p64(uint64_t a, uint64_t v) { memcpy(va(a, 8), &v, 8); }
static uint64_t g64(uint64_t a) { uint64_t v = 0; memcpy(&v, va(a, 8), 8); return v; }
int mdbg_copyout(int p, intptr_t a, void *b, size_t n) { uint8_t *q = p == pid_juego && p ? va((uint64_t)a, n) : NULL; if (q) memcpy(b, q, n); return 0; }
int mdbg_copyin(int p, const void *b, intptr_t a, size_t n) { uint8_t *q = p == pid_juego && p ? va((uint64_t)a, n) : NULL; if (q) memcpy(q, b, n); return 0; }
int32_t kernel_proc_copyout(int p, intptr_t a, void *b, size_t n) { (void)p, (void)a, (void)b, (void)n; return -1; }
int32_t kernel_proc_copyin(int p, const void *b, intptr_t a, size_t n) { (void)p, (void)a, (void)b, (void)n; return -1; }
int32_t kernel_dynlib_handle(int p, const char *n, uint32_t *h) { (void)p; *h = !strcmp(n, "eboot.bin") ? 1 : 2; return 0; }
intptr_t kernel_dynlib_mapbase_addr(int p, uint32_t h) { (void)p, (void)h; return (intptr_t)BASE; }
intptr_t kernel_dynlib_resolve(int p, uint32_t h, const char *nid) {
    (void)p, (void)h;
    uint64_t v = 0x800000000ull;
    for (; *nid; nid++) v = v * 31 % 0xFFFFFFFFFFull + (uint8_t)*nid;
    return (intptr_t)(v | 0x800000000000ull);
}
int kernel_get_vmem_protection(int p, intptr_t a, size_t n) { (void)p; return va((uint64_t)a, n) ? prot[((uint64_t)a - BASE) >> 14] : -1; }
int kernel_set_vmem_protection(int p, intptr_t a, size_t n, int v) {
    (void)p;
    if (!va((uint64_t)a, n)) return -1;
    if (n == RS_BLOCK_SIZE && negar_rwx > 0) { negar_rwx--; return -1; }
    for (uint64_t o = 0; o < n; o += 0x4000) prot[((uint64_t)a + o - BASE) >> 14] = (uint8_t)v;
    return 0;
}
int sysctl(const int *m, unsigned k, void *out, size_t *len, const void *in, size_t il) {
    (void)m, (void)k, (void)in, (void)il;
    struct kinfo_proc p[2];
    memset(p, 0, sizeof p);
    p[0].ki_structsize = p[1].ki_structsize = sizeof p[0], p[0].ki_pid = 1, p[1].ki_pid = pid_juego;
    strcpy(p[0].ki_comm, "SceShellUI"), strcpy(p[1].ki_comm, "eboot.bin");
    *len = pid_juego ? sizeof p : sizeof p[0];
    if (out) memcpy(out, p, *len);
    return 0;
}
int sceKernelGetAppInfo(pid_t p, void *i) { if (p != pid_juego) return -1; memcpy((char *)i + 0x20, TITLE, 9); return 0; }
int sceKernelSendNotificationRequest(int a, notify_request_t *r, size_t n, int b) {
    (void)a, (void)n, (void)b;
    snprintf(aviso, sizeof aviso, "%.500s", r->message), avisos++;
    return 0;
}

#define MGR (HEAP + 0x1000)
#define STN (HEAP + 0x3000)
static struct rs_state *S(void) { return (struct rs_state *)va(g_block + RS_OFF_STATE, sizeof(struct rs_state)); }

static void abrir_juego(int pid) {
    memset(img, 0, IMG), memset(heap, 0, NHEAP), memset(mapeado, 0, sizeof mapeado), memset(prot, 3, sizeof prot);
    for (uint64_t o = 0; o < RVA_BSS_END; o += 0x4000) mapeado[o >> 14] = 1;
    for (size_t i = 0; i < NCHECKS; i++) p64(BASE + k_checks[i][0], BASE + k_checks[i][1]);
    p64(BASE + RVA_WP_VTABLE, BASE + RVA_WP_GENERATE);
    p64(BASE + RVA_GOT_MPROT, (uint64_t)kernel_dynlib_resolve(0, 0, NID_MPROTECT));
    p64(BASE + RVA_GOT_ERROR, (uint64_t)kernel_dynlib_resolve(0, 0, NID_ERROR));
    p64(BASE + RVA_GOT_VIB, (uint64_t)kernel_dynlib_resolve(0, 0, NID_PAD_VIBRATION));
    p64(BASE + RVA_MIXER, HEAP + 0x100), p64(BASE + RVA_RADIO_MGR, MGR);
    p64(MGR + OFF_TUNED, STN), *(uint16_t *)va(STN + OFF_STATION_ID, 2) = 31;
    pid_juego = pid;
}

/* lo que hace el juego en dt segundos: llama al slot 0, y el hilo de audio saca bloques */
static void juego(double dt) {
    if (!pid_juego) return;
    static double resto;
    const uint64_t v = g64(BASE + RVA_WP_VTABLE);
    if (v >= BASE + RVA_BSS_END && v < BASE + RVA_BSS_END + 0x4000) {     /* el bootstrap */
        uint8_t *g = va(v, sizeof kBoot);
        uint32_t f;
        memcpy(&f, g + kBootFlag, 4);
        if (f) return;
        uint64_t b;
        memcpy(&b, g + kBootBlk, 8);
        for (uint64_t o = 0; o < RS_BLOCK_SIZE; o += 0x4000) mapeado[(b + o - BASE) >> 14] = 1;
        f = 2, mmaps++;
        memcpy(g + kBootResult, &b, 8), memcpy(g + kBootFlag, &f, 4);
        return;
    }
    if (!g_block || !va(g_block, 8) || !is_ours(g_block)) return;
    struct rs_state *s = S();
    if (v == g_block) {
        s->calls += (uint32_t)(dt * 15000) + 1;
        if (s->enabled && s->thr_flag == RS_THR_NONE) {
            s->thr_flag = RS_THR_OK;
            if (soltar_hilo) soltar_hilo--, s->open_rc = (int)0x80260009;
            else s->running = 1, s->open_rc = 0x20000001, s->last_out_rc = 256;
        }
        if (s->enabled && s->vib_on && s->fn_vib && s->vthr_flag == RS_THR_NONE) s->vthr_flag = RS_THR_OK, s->vib_entry = g_block + 0x900;
    }
    if (s->running) {
        if (s->quit) { s->running = 0, s->open_rc = 0; return; }
        for (resto += dt; resto > 0.0053; resto -= 0.0053) s->blocks++, s->out_err += s->last_out_rc < 0;
    }
}

/* ---- el guion: cada escena espera a la anterior */
static int escena, lineas;
static double hasta;
static uint32_t cuenta;
static void botones(uint32_t b) { memcpy(va(BASE + WH_RVA_PAD0 + WH_PAD_HELD, 4), &b, 4); }
static void rueda_abierta(int si) {
    const uint64_t e[3] = {BASE + WH_RVA_CB_VT, 1, 0};
    memcpy(va(HEAP + 0x5000, 24), e, 24);
    p64(MGR + WH_MGR_CB + 8, HEAP + 0x5000);
    p64(MGR + WH_MGR_CB, 8 | (uint64_t)(si != 0) << 32);
}
static void guion(void) {
    if (T < hasta) return;
#define ESCENA(seg) hasta = T + (seg); escena++; return
    switch (escena) {
    case 0: pedir(8080, "/api/state"); ESCENA(1);
    case 1:
        CHECK(strstr(respuesta(), "esperando GTA VI"), "menu web antes de abrir el juego");
        CHECK(strstr(aviso, "http://192.168.1.50:8080"), "aviso: %s", aviso);
        negar_rwx = 30, soltar_hilo = 1;                /* recien abierto, el kernel lo niega un rato */
        abrir_juego(77);
        ESCENA(60);
    case 2:
        CHECK(g_block && g64(BASE + RVA_WP_VTABLE) == g_block, "permiso negado 30 veces: se instala igual");
        CHECK(mmaps == 1, "usando el mismo bloque (%d pedidos al juego)", mmaps);
        if (!g_block) longjmp(fin, 1);
        CHECK(S()->running == 1, "el puerto de audio no abrio al primer intento: se pide otro hilo");
        CHECK(S()->master > 0.2024f && S()->master < 0.2026f && S()->vib_on == 1, "volumen inicial 45, vibracion prendida");
        CHECK(S()->fn_vib && g64(BASE + RVA_GOT_VIB) == S()->vib_entry, "import de vibracion enganchado");
        *(int32_t *)va(BASE + WH_RVA_PAD0 + WH_PAD_HANDLE, 4) = 0x501;
        p64(MGR + OFF_VEHICLE, HEAP + 0x9000), *va(MGR + OFF_RADIO_ON, 1) = 1;
        ESCENA(2);
    case 3:
        CHECK(S()->active == 1 && S()->target == 31 && S()->pad_handle == 0x501, "en el auto: captura, y el mando es el 0x501");
        rueda_abierta(1);
        ESCENA(0.5);
    case 4: botones(WH_BTN_TRI); ESCENA(0.1);
    case 5: botones(0); ESCENA(2);
    case 6:
        CHECK(g_cfg.volume == 80 && S()->master > 0.63f, "rueda, triangulo: de Normal a Alto");
        CHECK(!strcmp(aviso, "Volumen de la radio: Alto (80)"), "si la rueda no lo muestra, avisa la consola: %s", aviso);
        botones(WH_BTN_SQ);
        ESCENA(0.1);
    case 7: botones(0); ESCENA(0.1);
    case 8:
        CHECK(S()->mix == RS_MIX_ENVOLVENTE, "rueda, cuadrado: envolvente");
        botones(WH_BTN_SQ);
        ESCENA(1.2);
    case 9:
        CHECK(S()->vib_on == 0 && S()->mix == RS_MIX_ENVOLVENTE, "rueda, cuadrado mantenido: vibracion apagada");
        botones(0), rueda_abierta(0);
        pedir(8080, "/api/set?volumen=20&vibracion=1&vibracion_nivel=35&espera_dialogo=6.5");
        ESCENA(0.2);
    case 10:
        CHECK(strstr(respuesta(), "\"volumen\":20") && S()->master > 0.039f && S()->master < 0.041f && S()->vib_on == 1 &&
              S()->vib_gain > 0.34f && g_cfg.hold == 6.5f, "menu: Bajo, vibracion al 35 %%, espera 6,5 s");
        { FILE *f = fopen("build/consola/estado.json", "wb"); if (f) fputs(respuesta(), f), fclose(f); }
        pedir(8080, "/");
        ESCENA(0.2);
    case 11:
        CHECK(strstr(respuesta(), "</html>"), "la pagina llega entera (%zu bytes)", strlen(respuesta()));
        { FILE *f = fopen("build/consola/pagina.html", "wb"); if (f) fputs(respuesta(), f), fclose(f); }
        pedir(8080, "/archivo/mod/config.txt");
        ESCENA(0.2);
    case 12:
        CHECK(strstr(respuesta(), "volumen=20") && strstr(respuesta(), "espera_dialogo=6.5") && strstr(respuesta(), "mapa=0,1,2"), "config.txt guardada");
        /* reposo de dos horas: el puerto queda mudo, el audio da error */
        T += 7200, SO(g_srv.fd)->muda = 1, SO(g_lock)->rota = 1, S()->last_out_rc = (int)0x80260003;
        ESCENA(15);
    case 13: pedir(8080, "/api/state"); ESCENA(0.2);
    case 14:
        CHECK(strstr(respuesta(), "\"instalado\":1"), "despues de dos horas de reposo el menu contesta");
        CHECK(S()->running == 1 && S()->last_out_rc > 0, "y el puerto de audio se volvio a abrir");
        CHECK(oyente(LOCK_PORT) != NULL, "y el candado tambien");
        SO(g_srv.fd)->muda = 1;                          /* mudo sin haber dormido */
        ESCENA(40);
    case 15: pedir(8080, "/api/state"); ESCENA(0.2);
    case 16:
        CHECK(strstr(respuesta(), "\"instalado\":1"), "el menu mudo sin motivo aparente: se da cuenta solo");
        SO(g_srv.fd)->rota = 1, ajeno = 8080;            /* y ademas otro programa toma el puerto */
        ESCENA(5);
    case 17:
        CHECK(strstr(aviso, "http://192.168.1.50:8081"), "8080 ocupado por otro: %s", aviso);
        pedir(8081, "/api/ping");
        ESCENA(0.2);
    case 18:
        CHECK(!strcmp(respuesta(), "ok"), "y contesta en el 8081");
        ajeno = 0, S()->running = 0, cuenta = S()->blocks;    /* el hilo de audio se muere */
        ESCENA(8);
    case 19:
        CHECK(S()->running == 1 && S()->blocks > cuenta, "el hilo de audio murio: se pidio otro");
        p64(BASE + RVA_WP_VTABLE, BASE + RVA_WP_GENERATE);
        ESCENA(6);
    case 20:
        CHECK(g64(BASE + RVA_WP_VTABLE) == g_block, "el slot volvio al original: se engancho de nuevo");
        pid_juego = 0;                                   /* se cierra el juego */
        ESCENA(10);
    case 21:
        CHECK(!g_block && strstr(aviso, "se cerro"), "juego cerrado: vuelve a esperar");
        abrir_juego(88);
        ESCENA(30);
    case 22:
        CHECK(g_block && S()->running == 1, "juego abierto otra vez: se instala solo");
        CHECK(g_srv.port == 8080, "y el menu volvio al 8080");
        CHECK(S()->fn_vib && g64(BASE + RVA_GOT_VIB) == S()->vib_entry, "con la vibracion enganchada en el juego nuevo");
        pedir(8080, "/api/set?volumen=100");
        ESCENA(0.2);
    case 23: CHECK(local_connect(LOCK_PORT) >= 0, "se carga otra instancia"); ESCENA(1);
    case 24: CHECK(0, "la instancia vieja no se fue"); longjmp(fin, 1);
    /* segunda parte: hay una v4 cargada, que solo entiende /api/salir */
    case 30:
        if (oyente(8080) && oyente(8080)->nc) {
            const int c = f_accept(1000 + (int)(oyente(8080) - so), 0, 0);
            char q[64] = "";
            f_recv(c, q, sizeof q - 1, 0);
            CHECK(!strncmp(q, "GET /api/salir", 14), "a la v4 se le pide que salga");
            f_close(1000 + (int)(oyente(8080) - so)), f_close(1000 + (int)(oyente(LOCK_PORT) - so)), f_close(c);
            ESCENA(20);
        }
        return;
    case 31:
        CHECK(g_block && S()->master == 1.0f, "la nueva toma el lugar, encuentra el bloque y sigue con la config guardada");
        CHECK(mmaps == 2, "sin instalarse dos veces (%d bloques en 2 juegos)", mmaps);
        longjmp(fin, 1);
    }
}
static void paso(double dt) {
    static int dentro;
    if (dentro) return;
    dentro = 1;
    juego(dt);
    dentro = 0;
    if (++lineas > 4000000) { CHECK(0, "el guion no avanza (escena %d)", escena); longjmp(fin, 1); }
    guion();
}

int main(void) {
    mkdir("build"
#ifndef _WIN32
          , 0777
#endif
    );
    remove(CFG_);
    img = malloc(IMG), heap = malloc(NHEAP);
    if (!img || !heap) return 1;
    int r = setjmp(fin);
    if (!r) mod_main();
    CHECK(r == 100, "la instancia vieja sale sola (escena %d)", escena);
    if (r == 100) {
        for (int i = 0; i < 64; i++) if (so[i].uso) f_close(1000 + i);
        struct sockaddr_in a = {.sin_port = htons(8080)}, b = {.sin_port = htons(LOCK_PORT)};
        int s = f_socket(0, 0, 0);
        f_bind(s, &a, 0), f_listen(s, 1);
        s = f_socket(0, 0, 0);
        f_bind(s, &b, 0), f_listen(s, 1);
        g_log = g_lock = -1, g_cfg_mtime = 0, g_block = 0, cel = -1, escena = 30, hasta = 0;
        memset(&g_cfg, 0, sizeof g_cfg);
        r = setjmp(fin);
        if (!r) mod_main();
    }
    printf(fails ? "main: %d FALLAS\n" : "main: todo bien (%d fallas)\n", fails);
    return fails != 0;
}
