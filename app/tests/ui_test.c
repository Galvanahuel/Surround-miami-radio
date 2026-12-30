/* Surround Test - la app entera en la PC, sin consola.
 *
 * Incluye main.c tal cual: la pantalla es un buffer en memoria, los botones se
 * llaman a mano y sceAudioOut mide lo que le mandan, a la velocidad de verdad.
 * La red es tests/net_server.py. Recorre la pagina "En linea" y la del celular
 * como lo haria una persona, y guarda capturas (.ppm) en la carpeta indicada.
 *
 *   ui_test <carpeta de trabajo>
 */
#define main app_main
#include "../src/main.c"
#undef main

#include <arpa/inet.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>

/* ------------------------------------------------------------- consola */

static uint32_t fb[VID_W * VID_H];
static unsigned long out_of_screen;

int  vid_init(int *rc) { *rc = 0; return 0; }
void vid_begin(void) {}
int  vid_end(void) { return 0; }
void vid_clear(uint32_t c) { for (int i = 0; i < VID_W * VID_H; i++) fb[i] = c; }
void vid_notify(const char *m) { (void)m; }
void vid_rect(int x, int y, int w, int h, uint32_t c) {
    if (x < 0 || y < 0 || x + w > VID_W || y + h > VID_H) out_of_screen++;
    for (int j = y < 0 ? 0 : y; j < y + h && j < VID_H; j++)
        for (int i = x < 0 ? 0 : x; i < x + w && i < VID_W; i++) fb[j * VID_W + i] = c;
}

int    diag_init(const char *d, const char *v) { (void)d; (void)v; return 0; }
void   diag_step(const char *s) { (void)s; }
int    diag_write(const char *n, const char *t) { (void)n; (void)t; return 0; }
double diag_uptime(void) { return 0; }
int    surround_elevate(const char *h, const char **how) { (void)h; *how = "none"; return 1; }
int    sceUserServiceInitialize(void *p) { (void)p; return 0; }
int    sceUserServiceGetForegroundUser(uint32_t *u) { *u = 1; return 0; }
size_t sceKernelGetDirectMemorySize(void) { return 0; }
int    sceNetSocket(const char *n, int d, int t, int p) { (void)n; (void)d; (void)t; (void)p; return -1; }
int    sceNetConnect(int s, const void *a, uint32_t l) { (void)s; (void)a; (void)l; return -1; }
int    sceNetSend(int s, const void *d, size_t l, int f) { (void)s; (void)d; (void)l; (void)f; return -1; }
int    sceNetSetsockopt(int s, int a, int o, const void *v, uint32_t l) { (void)s; (void)a; (void)o; (void)v; (void)l; return -1; }
int    sceNetSocketClose(int s) { (void)s; return 0; }

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static double loud;         /* nivel del ultimo bloque, promediado */

int32_t sceAudioOutInit(void) { return 0; }
int32_t sceAudioOutOpen(int32_t u, int32_t type, int32_t i, uint32_t l, uint32_t f, uint32_t p) {
    (void)u; (void)i; (void)l; (void)f; (void)p;
    return type == 4 ? 2 : 1;
}
int32_t sceAudioOutClose(int32_t h) { (void)h; return 0; }
int32_t sceAudioOutSetVolume(int32_t h, int32_t f, int32_t *v) { (void)h; (void)f; (void)v; return 0; }
int32_t sceAudioOutGetPortState(int32_t h, void *st) { (void)h; ((uint8_t *)st)[2] = 8; return 0; }
int32_t sceAudioOutOutput(int32_t h, const void *p) {
    if (h == 1 && p && !au_fmt_is_float(C.fmt)) {
        const int16_t *b = p;
        double s = 0;
        const unsigned n = AU_GRAIN * (unsigned)au_fmt_nch(C.fmt);
        for (unsigned i = 0; i < n; i++) s += b[i] / 32767.0 * (b[i] / 32767.0);
        pthread_mutex_lock(&mx);
        loud = loud * 0.8 + sqrt(s / n) * 0.2;
        pthread_mutex_unlock(&mx);
    }
    usleep(AU_GRAIN * 1000000u / 48000u);
    return 0;
}
typedef struct { int32_t handle; const void *ptr; } out_param_t;
int32_t sceAudioOutOutputs(out_param_t *op, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) if (op[i].handle == 1) return sceAudioOutOutput(1, op[i].ptr);
    return 0;
}
static double level(void) { pthread_mutex_lock(&mx); const double v = loud; pthread_mutex_unlock(&mx); return v; }

/* ------------------------------------------------------------ ayudantes */

static int fails, shots;
static const char *dir;

static void check(int ok, const char *what) {
    printf("  [%s] %s\n", ok ? "ok" : "FALLA", what);
    fflush(stdout);
    if (!ok) fails++;
}

static void frame(void) { nv_poll(); vid_begin(); draw(); vid_end(); }

static void shot(const char *name) {
    char p[300];
    out_of_screen = 0;
    frame();
    snprintf(p, sizeof p, "%s/%02d_%s.ppm", dir, ++shots, name);
    FILE *f = fopen(p, "wb");
    if (!f) { check(0, p); return; }
    fprintf(f, "P6\n%d %d\n255\n", VID_W, VID_H);
    for (int i = 0; i < VID_W * VID_H; i++) {
        const unsigned char c[3] = { (unsigned char)fb[i], (unsigned char)(fb[i] >> 8), (unsigned char)(fb[i] >> 16) };
        fwrite(c, 1, 3, f);
    }
    fclose(f);
    snprintf(p, sizeof p, "%s: nada queda fuera de la pantalla", name);
    check(!out_of_screen, p);
}

/* Cuadros hasta que se cumpla la condicion. */
#define WAIT(cond, seconds) wait_for_(({ int ok_ = 0; for (int i_ = 0; i_ < (seconds) * 50 && !ok_; i_++) { frame(); ok_ = (cond); usleep(20000); } ok_; }))
static int wait_for_(int ok) { return ok; }

static st_status_t stream(void) { st_status_t s; st_get(&s); return s; }

static void press(const char *key) {
    for (int s = 0; s < 2; s++) for (int r = 0; r < 5; r++) for (int c = 0; c < 11; c++) {
        if (strcmp(k_kb[s][r][c], key) != 0) continue;
        if (kb_shift != s) on_button(B_L1);
        while (kb_r != r) on_button(B_DOWN);
        while (kb_c != c) on_button(B_RIGHT);
        on_button(B_CROSS);
        return;
    }
}

/* Escribe con el teclado en pantalla, moviendose tecla por tecla. */
static void type(const char *t) {
    while (*t) {
        char ch[5] = { 0 };
        const int len = (*t & 0x80) ? 2 : 1;
        memcpy(ch, t, (size_t)len);
        t += len;
        if (ch[0] == ' ') { on_button(B_TRIANGLE); continue; }
        press(ch);
    }
}

/* Un pedido HTTP a la pagina del celular. */
static char body[200000];
static int phone(const char *method, const char *path, const char *extra) {
    int port = 0;
    const char *colon = strrchr(nv_phone, ':');
    if (colon) port = atoi(colon + 1);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(0x7F000001) };
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    body[0] = 0;
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) { close(s); return -1; }
    char r[1500];
    const int n = snprintf(r, sizeof r, "%s %s HTTP/1.1\r\n%s\r\n", method, path, extra);
    if (send(s, r, (size_t)n, MSG_NOSIGNAL) != n) { close(s); return -1; }
    size_t w = 0;
    ssize_t k;
    while (w + 1 < sizeof body && (k = recv(s, body + w, sizeof body - 1 - w, 0)) > 0) w += (size_t)k;
    body[w] = 0;
    close(s);
    return strncmp(body, "HTTP/1.1 ", 9) == 0 ? atoi(body + 9) : -1;
}
#define HOST "Host: 127.0.0.1:8090\r\n"
#define OURS HOST "X-Surround: 1\r\n"

int main(int argc, char **argv) {
    dir = argc > 1 ? argv[1] : "build/ui";
    char p[300];
    snprintf(g_data_dir, sizeof g_data_dir, "%s", dir);
    snprintf(g_cfg_path, sizeof g_cfg_path, "%s/config.txt", dir);
    snprintf(p, sizeof p, "%s/log.txt", dir);
    lg_open(p);
    snprintf(p, sizeof p, "%s/favoritos.txt", dir);
    remove(p);
    g_tracks = calloc(AU_MAX_TRACKS, AU_PATH_MAX);
    cfg_load();
    C.fmt = AU_FMT_S16_8CH;
    if (!g_tracks || au_start(&C) != 0) return 1;
    nv_init();

    puts("1) las paginas de siempre");
    for (int i = 0; i < PG_COUNT; i++) {
        char name[32];
        g_page = i;
        snprintf(name, sizeof name, "pagina%d", i);
        shot(name);
    }

    puts("2) buscar con el teclado en pantalla");
    g_page = PG_NET;
    on_button(B_CROSS);
    check(kb_on && kb_what == Q_YOUTUBE, "X abre el teclado");
    type("Canción de Ñu 80x");
    on_button(B_SQUARE);
    check(!strcmp(kb_text, "Canción de Ñu 80"), kb_text);
    shot("teclado");
    on_button(B_OPTIONS);
    check(!kb_on && nv_list && WAIT(!nv_s.busy, 15) && nv_n == 4, "Options busca, y llegan los resultados");
    shot("resultados");

    puts("3) reproducir, seguir con el proximo y saltear el que no abre");
    on_button(B_CROSS);
    check(WAIT(stream().state == ST_PLAYING, 15), "X reproduce");
    check(WAIT(level() > 0.05, 3), "se escucha por los parlantes");
    shot("sonando");
    check(WAIT(!strcmp(stream().item.ref, "corto2_____") && stream().state == ST_PLAYING, 15), "al terminar sigue el segundo");
    check(WAIT(!strcmp(stream().item.ref, "largo______") && stream().state == ST_PLAYING, 25), "el tercero no existe: pasa al cuarto");
    on_button(B_L1);
    on_button(B_R1);
    check(g_page == PG_NET, "L1 y R1 cambian de pagina");
    on_button(B_SQUARE);
    check(WAIT(level() < 0.001, 3) && stream().state == ST_IDLE, "cuadrado para");

    puts("4) favoritos");
    nv_sel = 0;
    on_button(B_TRIANGLE);
    on_button(B_DOWN);
    on_button(B_TRIANGLE);
    check(nv_nfavs == 2, "triangulo agrega");
    nv_nfavs = 0;
    nv_favs_load();
    check(nv_nfavs == 2 && !strcmp(nv_favs[0].ref, "corto______") && !strcmp(nv_favs[1].title, "Segundo"), "quedan guardados en favoritos.txt");
    nv_open_favs();
    shot("favoritos");
    on_button(B_TRIANGLE);
    check(nv_nfavs == 1 && nv_n == 1, "triangulo de nuevo quita");
    on_button(B_CIRCLE);
    check(!nv_list, "circulo vuelve al menu");

    puts("5) la pagina del celular");
    check(phone("GET", "/", HOST) == 200 && strstr(body, "<html") != NULL, "la pagina abre");
    check(phone("GET", "/", "Host: malo.example\r\n") == 403, "con un nombre ajeno, no");
    check(phone("GET", "/registro/log.txt", HOST) == 200 && strstr(body, "celular: atendiendo") != NULL, "el registro se lee por la red");
    check(phone("GET", "/registro/config.txt", HOST) == 404 && phone("GET", "/registro/../config.txt", HOST) == 404, "otros archivos, no");
    check(phone("POST", "/api?op=parar", HOST) == 404, "una accion sin la cabecera, no");
    check(phone("POST", "/api?op=cualquiera", OURS) == 400, "una accion que no existe, no");
    check(phone("POST", "/api?op=buscar&a=3&t=AR", OURS) == 200 && WAIT(!strcmp(nv_s.heading, "Radios de Argentina") && !nv_s.busy, 15) && nv_n == 2,
          "buscar radios");
    check(phone("GET", "/api?gen=0", HOST) == 200 && strstr(body, "\"t\":\"Radio Uno\"") && strstr(body, "192 kbps"), "la lista llega al celular");
    snprintf(p, sizeof p, "/api?op=tocar&a=0&gen=%u", nv_view_gen);
    check(phone("POST", p, OURS) == 200 && WAIT(stream().state == ST_PLAYING && stream().now[0], 15), "tocar una radio");
    check(phone("GET", "/api?gen=0", HOST) == 200 && strstr(body, "Artista - Tema"), "dice lo que suena");
    shot("radio");
    check(phone("POST", "/api?op=volumen&a=0", OURS) == 200 && WAIT(level() < 0.001, 4), "volumen en cero");
    check(phone("POST", "/api?op=volumen&a=70", OURS) == 200 && WAIT(level() > 0.05, 4), "y otra vez arriba");
    check(phone("POST", "/api?op=buscar&a=5&t=https%3A%2F%2Fyoutu.be%2Fcorto______", OURS) == 200 &&
          WAIT(!strcmp(stream().item.ref, "corto______") && stream().state == ST_PLAYING, 15), "un enlace pegado suena solo");
    check(WAIT(!strcmp(nv_items[0].title, "Tema corto"), 3), "y toma su titulo de YouTube");
    check(phone("POST", "/api?op=parar", OURS) == 200 && WAIT(stream().state == ST_IDLE, 3), "parar");
    snprintf(p, sizeof p, "/api?op=tocar&a=0&gen=%u", nv_view_gen - 1);
    check(phone("POST", p, OURS) == 200 && !WAIT(stream().state != ST_IDLE, 1), "un pedido sobre una lista vieja no hace nada");

    puts("6) errores a la vista");
    nv_search(Q_LINK, TEST_SERVER "/pagina");
    check(WAIT(stream().state == ST_ERROR, 15) && strstr(stream().err, "web"), stream().err);
    shot("error");
    write_status();

    printf("interfaz: %s (%d fallas)\n", fails ? "HAY FALLAS" : "todo bien", fails);
    fflush(stdout);
    _exit(fails != 0);
}
