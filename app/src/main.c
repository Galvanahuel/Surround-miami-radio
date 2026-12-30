/* Surround Test - app nativa de PS5 que reproduce musica y senales de prueba
 * por todos los parlantes del sistema.
 *
 * Se arma como una app instalable (eboot.bin + sce_sys/) con la plantilla
 * ps5-native-app-boilerplate de BlackBearReloaded, y se instala sola en el
 * menu con ShadowMount+ al copiar su carpeta a /data/homebrew/. Es el mismo
 * camino que siguen ProsperoStore y OliSe Player.
 *
 * Como en OliSe Player (src/main.cpp, un reproductor hecho con la misma
 * plantilla y la SDL2 de pacbrew):
 *  - SDL solo para el mando, los eventos y el reloj; la pantalla va por
 *    VideoOut directo (video.c), porque el video de SDL no anda en una app;
 *  - nunca se vuelve de main ni se llama a exit: la plantilla avisa que eso
 *    cuelga la app (docs/TROUBLESHOOTING.md). Se cierra con el boton PS.
 * El audio NO pasa por SDL: su backend de PS5 solo abre mono o estereo
 * (SDL_ps5audio.c), asi que audio.c usa sceAudioOut directo.
 */

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <SDL2/SDL.h>

#include "audio.h"
#include "decode.h"
#include "formats.h"
#include "diag.h"
#include "online.h"
#include "phone.h"
#include "video.h"
#include "elevation/elevate_c.h"
#include "walk.h"

#include "../third_party/font8x8_basic.h"
#include "../third_party/font8x8_ext_latin.h"

#define APP_VERSION "0.8.3"
/* Tiene que coincidir con titleId de sce_sys/param.json (el build lo revisa). */
#define TITLE_ID    "PPSA99515"

#define SCR_W VID_W
#define SCR_H VID_H

int sceUserServiceInitialize(void *);
size_t sceKernelGetDirectMemorySize(void);

/* Botones del joystick de SDL-PS5: indice en btn_map[] de
 * src/joystick/ps5/SDL_ps5joystick.c (los mismos que usa OliSe, src/app.h) */
enum {
    B_CROSS = 0, B_CIRCLE = 1, B_SQUARE = 2, B_TRIANGLE = 3,
    B_OPTIONS = 6, B_L1 = 9, B_R1 = 10,
    B_UP = 11, B_DOWN = 12, B_LEFT = 13, B_RIGHT = 14,
    B_L2 = 15, B_R2 = 16, B_MAX = 17
};
/* L2 y R2 llegan como botones 15 y 16 y ademas como ejes 4 y 5
 * (SDL_ps5joystick.c): se usan solo los botones. */

/* ----------------------------------------------------------- colores */

typedef uint32_t rgb_t;
#define C_BG     VID_RGB(0x10, 0x14, 0x18)
#define C_PANEL  VID_RGB(0x1c, 0x23, 0x2b)
#define C_SEL    VID_RGB(0x24, 0x3b, 0x55)
#define C_TEXT   VID_RGB(0xe6, 0xe6, 0xe6)
#define C_DIM    VID_RGB(0x8a, 0x96, 0xa3)
#define C_ACCENT VID_RGB(0x4f, 0xc3, 0xf7)
#define C_GREEN  VID_RGB(0x66, 0xbb, 0x6a)
#define C_RED    VID_RGB(0xef, 0x53, 0x50)
#define C_YELLOW VID_RGB(0xff, 0xca, 0x28)

/* ------------------------------------------------------------- texto */

/* Siguiente codepoint UTF-8 (solo hasta U+00FF; el resto sale como '?'). */
static int utf8_next(const char **p) {
    const unsigned char *s = (const unsigned char *)*p;
    int cp;
    if (s[0] < 0x80) { cp = s[0]; *p += 1; }
    else if ((s[0] & 0xE0) == 0xC0 && s[1]) { cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F); *p += 2; }
    else if ((s[0] & 0xF0) == 0xE0 && s[1] && s[2]) { cp = '?'; *p += 3; }
    else if ((s[0] & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) { cp = '?'; *p += 4; }
    else { cp = '?'; *p += 1; }
    if (cp > 0xFF || (cp >= 0x80 && cp < 0xA0)) cp = '?';
    return cp;
}

static int utf8_len(const char *s) {
    int n = 0;
    while (*s) { utf8_next(&s); n++; }
    return n;
}

static const char *glyph(int cp) {
    if (cp < 128) return font8x8_basic[cp];
    if (cp >= 0xA0) return font8x8_ext_latin[cp - 0xA0];
    return font8x8_basic['?'];
}

/* font8x8: bit 0 es el pixel de la izquierda. Cada tramo horizontal de bits
 * encendidos se dibuja como un solo rectangulo. */
static int text(int x, int y, int scale, rgb_t c, const char *s) {
    int x0 = x;
    while (*s) {
        const char *g = glyph(utf8_next(&s));
        for (int row = 0; row < 8; row++) {
            unsigned bits = (unsigned char)g[row];
            int col = 0;
            while (col < 8) {
                if (!((bits >> col) & 1)) { col++; continue; }
                int start = col;
                while (col < 8 && ((bits >> col) & 1)) col++;
                vid_rect(x + start * scale, y + row * scale, (col - start) * scale, scale, c);
            }
        }
        x += 8 * scale;
        if (x >= SCR_W) break;
    }
    return x - x0;
}

static int textf(int x, int y, int scale, rgb_t c, const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));
static int textf(int x, int y, int scale, rgb_t c, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return text(x, y, scale, c, buf);
}

static void rect(int x, int y, int w, int h, rgb_t c) {
    vid_rect(x, y, w, h, c);
}

/* ------------------------------------------------- texto de diagnostico */

/* Buffer donde se arma system.txt, tracks.txt y status.txt. */
typedef struct { char b[16384]; size_t n; } sbuf_t;

static void sb_printf(sbuf_t *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_printf(sbuf_t *s, const char *fmt, ...) {
    if (s->n >= sizeof s->b - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(s->b + s->n, sizeof s->b - s->n, fmt, ap);
    va_end(ap);
    if (w > 0) s->n += (size_t)w;
    if (s->n > sizeof s->b - 1) s->n = sizeof s->b - 1;
}

static sbuf_t g_sys;       /* system.txt: se completa durante el arranque */
static sbuf_t g_trk;       /* tracks.txt: se rehace en cada busqueda */

/* "existe / no existe (errno)" de una ruta, para system.txt */
static void sb_stat(sbuf_t *s, const char *path) {
    struct stat st;
    if (stat(path, &st) == 0) {
        DIR *d = S_ISDIR(st.st_mode) ? opendir(path) : NULL;
        int lerr = d ? 0 : errno;
        if (d) closedir(d);
        sb_printf(s, "  %-40s %s%s\n", path, S_ISDIR(st.st_mode) ? "carpeta" : "archivo",
                  S_ISDIR(st.st_mode) ? (d ? ", se puede listar" : (lerr == EPERM ? ", NO se puede listar (EPERM)" : ", NO se puede listar")) : "");
    } else {
        sb_printf(s, "  %-40s no existe (errno %d)\n", path, errno);
    }
}

/* ------------------------------------------------------------ carpetas */

/* Donde guardar config y log. ShadowMount+ monta /data dentro del sandbox
 * de la app (src/sm_fakelib.c, mount_sandbox_directory(..., "/data")); si
 * no se puede escribir ahi, queda /download0, que es de la app
 * (downloadDataSize en param.json, docs/PLATFORM_NOTES.md de la plantilla). */
static char g_data_dir[64] = "/data/surround-test";
static char g_log_path[96], g_cfg_path[96];

/* La carpeta de la app (donde esta eboot.bin). Metodo de ProsperoStore
 * (src/system/app_folder.cpp) y OliSe (src/appdir.cpp): probar candidatos
 * buscando el eboot.bin propio. */
static char g_app_dir[96] = "/app0";

static int has_eboot(const char *dir) {
    char p[160];
    struct stat st;
    snprintf(p, sizeof p, "%s/eboot.bin", dir);
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void find_app_dir(void) {
    static const char *cand[] = {
        "/app0", "/system_ex/app/" TITLE_ID, "/mnt/sandbox/" TITLE_ID "_000/app0",
    };
    sb_printf(&g_sys, "\n[carpeta de la app]\n");
    int found = 0;
    for (size_t i = 0; i < sizeof cand / sizeof cand[0]; i++) {
        int e = has_eboot(cand[i]);
        sb_printf(&g_sys, "  %-40s %s\n", cand[i], e ? "tiene eboot.bin" : "sin eboot.bin");
        if (e && !found) {
            snprintf(g_app_dir, sizeof g_app_dir, "%s", cand[i]);
            found = 1;
        }
    }
    if (found) lg("carpeta de la app: %s", g_app_dir);
    else lg("no encontre eboot.bin en los candidatos; uso %s", g_app_dir);
    sb_printf(&g_sys, "  usada: %s\n", g_app_dir);
}

static int g_prev_crash;   /* la ejecucion anterior dejo crash.txt */

/* El log de la ejecucion anterior pasa a log.prev.txt y su crash.txt a
 * crash.prev.txt, para que no se pierdan al arrancar de nuevo. */
static int open_log_in(const char *dir) {
    char a[128], b[128];
    snprintf(a, sizeof a, "%s/log.txt", dir);
    snprintf(b, sizeof b, "%s/log.prev.txt", dir);
    rename(a, b);
    snprintf(g_log_path, sizeof g_log_path, "%s", a);
    return lg_open(g_log_path);
}

static void pick_data_dir(void) {
    mkdir("/data/surround-test", 0777);
    if (open_log_in(g_data_dir) != 0) {
        snprintf(g_data_dir, sizeof g_data_dir, "/download0/surround-test");
        mkdir(g_data_dir, 0777);
        if (open_log_in(g_data_dir) != 0) {
            snprintf(g_data_dir, sizeof g_data_dir, "/download0");
            open_log_in(g_data_dir);
        }
    }
    char a[128], b[128];
    snprintf(a, sizeof a, "%s/crash.txt", g_data_dir);
    snprintf(b, sizeof b, "%s/crash.prev.txt", g_data_dir);
    g_prev_crash = rename(a, b) == 0;
    int dr = diag_init(g_data_dir, APP_VERSION " (" __DATE__ " " __TIME__ ")");
    snprintf(g_cfg_path, sizeof g_cfg_path, "%s/config.txt", g_data_dir);
    char music[96];
    snprintf(music, sizeof music, "%s/music", g_data_dir);
    mkdir(music, 0777);
    sb_printf(&g_sys, "[carpeta de datos]\n  %s\n  log: %s\n  config: %s\n  informe de crash: %s\n",
              g_data_dir, g_log_path, g_cfg_path, dr == 0 ? "instalado" : "NO se pudo instalar");
    if (g_prev_crash) sb_printf(&g_sys, "  la ejecucion anterior se cayo: ver crash.prev.txt\n");
}

/* Dentro del sandbox, ShadowMount+ deja abrir archivos pero no listar
 * carpetas (EPERM). OliSe Player lo resuelve pidiendole a etaHEN el
 * "jailbreak a pedido": escribir el pid en /download0/etahen_jailbreak y
 * esperar a que /data se pueda listar (src/main.cpp, rama OLISE_GL). */
static int g_can_list;
static int g_elev_status = -1;      /* -1 = no hizo falta; 0 = ok; si no, elevation::Status */
static char g_elev_how[16] = "-";

static void request_listing(void) {
    DIR *d = opendir("/data");
    if (d) { closedir(d); g_can_list = 1; lg("listar /data: ya se puede"); return; }
    FILE *req = fopen("/download0/etahen_jailbreak", "w");
    if (!req) { lg("no pude escribir /download0/etahen_jailbreak (%d)", errno); return; }
    fprintf(req, "%d", (int)getpid());
    fclose(req);
    for (int i = 0; i < 40 && !g_can_list; i++) {
        SDL_Delay(50);
        d = opendir("/data");
        if (d) { closedir(d); g_can_list = 1; }
    }
    lg("pedido a etaHEN para listar carpetas: %s", g_can_list ? "concedido" : "sin respuesta en 2 s");
    if (g_can_list) return;

    /* Respaldo, como OliSe Player (src/main.cpp): el cliente de elevacion de
     * la plantilla le pasa lapy.elf al elfldr local (puerto 9021). */
    char helper[128];
    snprintf(helper, sizeof helper, "%s/lapy.elf", g_app_dir);
    const char *how = "none";
    diag_step("elevacion (lapy.elf)");
    int st = surround_elevate(helper, &how);
    d = opendir("/data");
    if (d) { closedir(d); g_can_list = 1; }
    g_elev_status = st;
    snprintf(g_elev_how, sizeof g_elev_how, "%s", how);
    lg("elevacion de la plantilla (%s): estado %d via %s -> listar %s", helper, st, how,
       g_can_list ? "SI" : "no");
}

/* -------------------------------------------------------- config */

static au_cfg_t C;
static int g_pend_fmt, g_pend_user;    /* se aplican al reabrir el puerto */

static void parse_ints(const char *v, int *dst, int n) {
    for (int i = 0; i < n && *v; i++) {
        dst[i] = atoi(v);
        const char *c = strchr(v, ',');
        if (!c) break;
        v = c + 1;
    }
}

static void parse_floats(const char *v, float *dst, int n) {
    for (int i = 0; i < n && *v; i++) {
        dst[i] = (float)atof(v);
        const char *c = strchr(v, ',');
        if (!c) break;
        v = c + 1;
    }
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static float clampf(float v, float lo, float hi) {
    if (!(v >= lo)) return lo;      /* tambien atrapa NaN */
    return v > hi ? hi : v;
}

static void cfg_sanitize(au_cfg_t *c) {
    if (!au_fmt_valid(c->fmt)) c->fmt = AU_FMT_S16_8CH;
    c->user_mode = clampi(c->user_mode, 0, USER_COUNT - 1);
    for (int i = 0; i < AU_NCH; i++) {
        c->map8[i]   = clampi(c->map8[i], -1, AU_NCH - 1);
        c->mapstd[i] = clampi(c->mapstd[i], -1, AU_NCH - 1);
        c->gain[i]   = clampf(c->gain[i], 0.0f, 2.0f);
        c->mute[i]   = c->mute[i] ? 1 : 0;
    }
    c->master   = clampf(c->master, 0.0f, 1.0f);
    c->mix_mode = clampi(c->mix_mode, 0, MIX_COUNT - 1);
    c->rear_ms  = clampi(c->rear_ms, 0, 40);
    c->signal   = clampi(c->signal, 0, SIG_COUNT - 1);
    c->pad_mode = clampi(c->pad_mode, 0, PAD_COUNT - 1);
    c->pad_gain = clampf(c->pad_gain, 0.0f, 2.0f);
    c->tone_phys = -1;      /* nunca arrancar haciendo ruido */
    c->tone_auto = 0;
}

static void cfg_load(void) {
    au_default_cfg(&C);
    FILE *f = fopen(g_cfg_path, "r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            char *eq = strchr(line, '=');
            if (!eq || line[0] == '#') continue;
            *eq = 0;
            char *k = line, *v = eq + 1;
            v[strcspn(v, "\r\n")] = 0;
            if      (!strcmp(k, "fmt"))     C.fmt = atoi(v);
            else if (!strcmp(k, "user"))    C.user_mode = atoi(v);
            else if (!strcmp(k, "map8"))    parse_ints(v, C.map8, AU_NCH);
            else if (!strcmp(k, "mapstd"))  parse_ints(v, C.mapstd, AU_NCH);
            else if (!strcmp(k, "gain"))    parse_floats(v, C.gain, AU_NCH);
            else if (!strcmp(k, "mute"))    parse_ints(v, C.mute, AU_NCH);
            else if (!strcmp(k, "master"))  C.master = (float)atof(v);
            else if (!strcmp(k, "mix"))     C.mix_mode = atoi(v);
            else if (!strcmp(k, "rear_ms")) C.rear_ms = atoi(v);
            else if (!strcmp(k, "signal"))  C.signal = atoi(v);
            else if (!strcmp(k, "pad"))     C.pad_mode = atoi(v);
            else if (!strcmp(k, "pad_gain")) C.pad_gain = (float)atof(v);
        }
        fclose(f);
        lg("config leida de %s", g_cfg_path);
    }
    cfg_sanitize(&C);
    g_pend_fmt = C.fmt;
    g_pend_user = C.user_mode;
}

static int cfg_save(void) {
    FILE *f = fopen(g_cfg_path, "w");
    if (!f) { lg("no se pudo escribir %s: %d", g_cfg_path, errno); return -1; }
    fprintf(f, "# Surround Test " APP_VERSION "\n");
    fprintf(f, "fmt=%d\nuser=%d\n", C.fmt, C.user_mode);
    fprintf(f, "map8=");   for (int i = 0; i < AU_NCH; i++) fprintf(f, "%d%s", C.map8[i], i < AU_NCH - 1 ? "," : "\n");
    fprintf(f, "mapstd="); for (int i = 0; i < AU_NCH; i++) fprintf(f, "%d%s", C.mapstd[i], i < AU_NCH - 1 ? "," : "\n");
    fprintf(f, "gain=");   for (int i = 0; i < AU_NCH; i++) fprintf(f, "%.2f%s", (double)C.gain[i], i < AU_NCH - 1 ? "," : "\n");
    fprintf(f, "mute=");   for (int i = 0; i < AU_NCH; i++) fprintf(f, "%d%s", C.mute[i], i < AU_NCH - 1 ? "," : "\n");
    fprintf(f, "master=%.2f\nmix=%d\nrear_ms=%d\nsignal=%d\n", (double)C.master, C.mix_mode, C.rear_ms, C.signal);
    fprintf(f, "pad=%d\npad_gain=%.2f\n", C.pad_mode, (double)C.pad_gain);
    fclose(f);
    lg("config guardada en %s", g_cfg_path);
    return 0;
}

/* ---------------------------------------------------------- pistas */

static char (*g_tracks)[AU_PATH_MAX];
static int  g_ntracks;
static void toast(const char *msg);

static int cmp_path(const void *a, const void *b) {
    return strcasecmp((const char *)a, (const char *)b);
}

static void add_track(const char *path) {
    if (g_ntracks >= AU_MAX_TRACKS) return;
    snprintf(g_tracks[g_ntracks], AU_PATH_MAX, "%s", path);
    g_ntracks++;
}

static void on_walk_track(void *ctx, const char *path) { (void)ctx; add_track(path); }

static int scan_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) {
        if (errno != ENOENT) sb_printf(&g_trk, "  %-40s no se pudo listar (errno %d)\n", dir, errno);
        return -1;
    }
    struct dirent *e;
    int before = g_ntracks;
    while ((e = readdir(d)) && g_ntracks < AU_MAX_TRACKS) {
        if (e->d_name[0] == '.') continue;
        if (!dec_is_supported(e->d_name)) continue;
        snprintf(g_tracks[g_ntracks], AU_PATH_MAX, "%s/%s", dir, e->d_name);
        g_ntracks++;
    }
    closedir(d);
    if (g_ntracks > before) lg("  %s: %d archivos", dir, g_ntracks - before);
    sb_printf(&g_trk, "  %-40s listada: %d archivos de musica\n", dir, g_ntracks - before);
    return g_ntracks - before;
}

/* <carpeta>/index.txt: un nombre de archivo por linea. Es el respaldo de
 * OliSe (src/library.cpp, read_index) para cuando no se puede listar la
 * carpeta: abrir un archivo por su nombre si funciona. */
static void read_index(const char *dir) {
    char path[AU_PATH_MAX];
    snprintf(path, sizeof path, "%s/index.txt", dir);
    FILE *f = fopen(path, "r");
    if (!f) { sb_printf(&g_trk, "  %-40s sin index.txt (errno %d)\n", dir, errno); return; }
    char line[256];
    int before = g_ntracks, missing = 0;
    while (fgets(line, sizeof line, f) && g_ntracks < AU_MAX_TRACKS) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' ')) line[--n] = 0;
        if (!n || line[0] == '#' || !dec_is_supported(line)) continue;
        snprintf(g_tracks[g_ntracks], AU_PATH_MAX, "%s/%s", dir, line);
        FILE *probe = fopen(g_tracks[g_ntracks], "rb");
        if (!probe) { sb_printf(&g_trk, "    index.txt: no abre \"%s\" (errno %d)\n", line, errno); missing++; continue; }
        fclose(probe);
        g_ntracks++;
    }
    fclose(f);
    lg("  %s: %d archivos (por index.txt)", dir, g_ntracks - before);
    sb_printf(&g_trk, "  %-40s index.txt: %d archivos, %d no abren\n", dir, g_ntracks - before, missing);
}

/* ------------------------------------------------- carpetas a escanear */

/* carpetas.txt: las carpetas donde se busca musica, con todas sus
 * subcarpetas. Se eligen en la pagina Carpetas o editando el archivo. */
#define MAX_ROOTS 64
#define MAX_AVAIL 96
static char g_roots[MAX_ROOTS][AU_PATH_MAX];
static int  g_root_count[MAX_ROOTS];        /* pistas de la ultima busqueda; -1 = no existe; -2 = sin dato */
static int  g_nroots;
static char g_avail[MAX_AVAIL][AU_PATH_MAX]; /* disponibles.txt: USB y discos conectados */
static int  g_navail;
static char g_roots_path[96];

static int find_root(const char *p) {
    for (int i = 0; i < g_nroots; i++) if (!strcmp(g_roots[i], p)) return i;
    return -1;
}

static void add_root(const char *p) {
    if (g_nroots >= MAX_ROOTS || p[0] != '/' || find_root(p) >= 0) return;
    snprintf(g_roots[g_nroots], AU_PATH_MAX, "%s", p);
    g_root_count[g_nroots] = -2;
    g_nroots++;
}

static void del_root(int i) {
    for (int k = i; k < g_nroots - 1; k++) {
        memcpy(g_roots[k], g_roots[k + 1], AU_PATH_MAX);
        g_root_count[k] = g_root_count[k + 1];
    }
    g_nroots--;
}

/* Quita espacios y barras del final y espacios del principio. */
static char *trim_path(char *line) {
    size_t n = strlen(line);
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' ' || line[n - 1] == '/'))
        line[--n] = 0;
    while (*line == ' ' || *line == '\t') line++;
    return line;
}

static int roots_save(void) {
    FILE *f = fopen(g_roots_path, "w");
    if (!f) { lg("no se pudo escribir %s: %d", g_roots_path, errno); return -1; }
    fprintf(f, "# Surround Test: carpetas donde buscar musica, con\n"
               "# todas sus subcarpetas. Una por linea; las que empiezan con # no se usan.\n"
               "# Se eligen en la pagina Carpetas de la app. /mnt/usb0 es todo el primer USB.\n");
    for (int i = 0; i < g_nroots; i++) fprintf(f, "%s\n", g_roots[i]);
    fclose(f);
    return 0;
}

static void roots_load(void) {
    snprintf(g_roots_path, sizeof g_roots_path, "%s/carpetas.txt", g_data_dir);
    g_nroots = 0;
    FILE *f = fopen(g_roots_path, "r");
    if (!f) {
        /* Por defecto: la carpeta de datos y los dos primeros USB enteros. */
        char d[AU_PATH_MAX];
        snprintf(d, sizeof d, "%s/music", g_data_dir);
        add_root(d);
        add_root("/mnt/usb0");
        add_root("/mnt/usb1");
        roots_save();
        lg("carpetas.txt creado con las carpetas por defecto");
        return;
    }
    char line[AU_PATH_MAX];
    while (fgets(line, sizeof line, f)) {
        char *p = trim_path(line);
        if (*p && *p != '#') add_root(p);
    }
    fclose(f);
    lg("carpetas a escanear: %d (%s)", g_nroots, g_roots_path);
}

static void on_avail(void *ctx, const char *path) {
    (void)ctx;
    if (g_navail < MAX_AVAIL) snprintf(g_avail[g_navail++], AU_PATH_MAX, "%s", path);
}

static void avail_load(void) {
    char p[128], line[AU_PATH_MAX];
    snprintf(p, sizeof p, "%s/disponibles.txt", g_data_dir);
    FILE *f = fopen(p, "r");
    if (!f) return;
    g_navail = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = trim_path(line);
        if (*s == '/') on_avail(NULL, s);
    }
    fclose(f);
}

/* ------------------------------------------------- el escaner (payload) */

/* La app no puede listar carpetas, pero un payload si. Como ProsperoStore
 * (src/system/worker_launch.cpp) con store-worker.elf: la app abre su
 * music-scan.elf y se lo manda al cargador de payloads de 127.0.0.1:9021.
 * El escaner deja biblioteca.txt en la carpeta de datos y la app lo lee. */
struct net_sockaddr_in {
    uint8_t  length, family;
    uint16_t port;
    uint32_t address;
    uint16_t virtual_port;
    uint8_t  zero[6];
};
int sceNetSocket(const char *name, int domain, int type, int protocol);
int sceNetConnect(int s, const void *addr, uint32_t len);
int sceNetSend(int s, const void *data, size_t len, int flags);
int sceNetSetsockopt(int s, int level, int opt, const void *val, uint32_t len);
int sceNetSocketClose(int s);

#define SCAN_ELF     "music-scan.elf"
#define SCAN_WAIT_MS 40000

static int    g_scan_wait;          /* 1 = esperando la respuesta del escaner */
static long   g_scan_id;            /* numero del ultimo pedido */
static Uint32 g_scan_deadline;
static char   g_scan_msg[160];      /* lo que se muestra en la pagina Carpetas */
static long   g_lib_id = -1;        /* pedido de la biblioteca cargada */
static time_t g_lib_mtime;
static long   g_lib_size = -1;
static int    g_lib_tracks, g_lib_dirs, g_lib_cut;

static int send_scanner(char *err, size_t errn) {
    char path[160];
    snprintf(path, sizeof path, "%s/" SCAN_ELF, g_app_dir);
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errn, "falta %s (errno %d)", path, errno); return -1; }
    int s = sceNetSocket("surround_scan", 2, 1, 6);
    if (s < 0) { fclose(f); snprintf(err, errn, "sceNetSocket %#x", (unsigned)s); return -1; }
    const int io_us = 5000000, connect_us = 3000000;
    sceNetSetsockopt(s, 0xffff, 0x1105, &io_us, sizeof io_us);
    sceNetSetsockopt(s, 0xffff, 0x1106, &io_us, sizeof io_us);
    sceNetSetsockopt(s, 0xffff, 0x1109, &connect_us, sizeof connect_us);
    const uint16_t port = 9021;
    struct net_sockaddr_in a = { sizeof a, 2, (uint16_t)((port << 8) | (port >> 8)), 0x0100007f, 0, {0} };
    int rc = sceNetConnect(s, &a, sizeof a);
    if (rc < 0) {
        fclose(f);
        sceNetSocketClose(s);
        snprintf(err, errn, "el cargador de payloads (9021) no contesto: %#x", (unsigned)rc);
        return -1;
    }
    static unsigned char buf[16384];
    size_t total = 0, n;
    int ok = 1;
    while (ok && (n = fread(buf, 1, sizeof buf, f)) > 0) {
        size_t off = 0;
        while (off < n) {
            int w = sceNetSend(s, buf + off, n - off, 0);
            if (w <= 0) { ok = 0; snprintf(err, errn, "se corto al mandar (%#x)", (unsigned)w); break; }
            off += (size_t)w;
        }
        total += off;
    }
    fclose(f);
    sceNetSocketClose(s);
    if (ok) snprintf(err, errn, "%zu bytes", total);
    return ok ? 0 : -1;
}

static void launch_scanner(void) {
    char p[128], err[160];
    if (!g_scan_id) g_scan_id = (long)time(NULL);
    g_scan_id++;
    snprintf(p, sizeof p, "%s/escaneo-pedido.txt", g_data_dir);
    FILE *f = fopen(p, "w");
    if (f) { fprintf(f, "%ld\n", g_scan_id); fclose(f); }
    int rc = send_scanner(err, sizeof err);
    lg("escaner: pedido %ld -> %s (%s)", g_scan_id, rc == 0 ? "enviado" : "NO enviado", err);
    sb_printf(&g_sys, "  escaner %s, pedido %ld: %s (%s)\n", SCAN_ELF, g_scan_id,
              rc == 0 ? "enviado" : "NO enviado", err);
    if (rc == 0) {
        g_scan_wait = 1;
        g_scan_deadline = SDL_GetTicks() + SCAN_WAIT_MS;
        snprintf(g_scan_msg, sizeof g_scan_msg, "Buscando música en las carpetas elegidas...");
    } else {
        g_scan_wait = 0;
        snprintf(g_scan_msg, sizeof g_scan_msg, "No se pudo lanzar el escáner: %.90s", err);
    }
}

/* Lee biblioteca.txt (lo deja el escaner). Devuelve el pedido, o -1. */
static long load_library(void) {
    char p[128], line[AU_PATH_MAX + 32];
    snprintf(p, sizeof p, "%s/biblioteca.txt", g_data_dir);
    FILE *f = fopen(p, "r");
    if (!f) { sb_printf(&g_trk, "  %-40s todavia no existe (errno %d)\n", p, errno); return -1; }
    long id = -1;
    int before = g_ntracks;
    g_lib_dirs = g_lib_cut = 0;
    for (int i = 0; i < g_nroots; i++) g_root_count[i] = -2;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '/') { add_track(line); continue; }
        if (!strncmp(line, "#pedido ", 8)) id = strtol(line + 8, NULL, 10);
        else if (!strncmp(line, "#carpeta ", 9)) {
            char *sp = strchr(line + 9, ' ');
            if (sp) {
                int i = find_root(sp + 1);
                if (i >= 0) g_root_count[i] = atoi(line + 9);
            }
        } else if (!strncmp(line, "#fin ", 5)) {
            int t = 0, d = 0, u = 0, c = 0;
            sscanf(line + 5, "%d %d %d %d", &t, &d, &u, &c);
            g_lib_dirs = d;
            g_lib_cut = c;
        }
    }
    fclose(f);
    g_lib_tracks = g_ntracks - before;
    sb_printf(&g_trk, "  %-40s escaner (pedido %ld): %d pistas en %d carpetas%s\n", p, id,
              g_lib_tracks, g_lib_dirs, g_lib_cut ? ", cortado por tiempo" : "");
    return id;
}

/* Solo el numero de pedido de biblioteca.txt (segunda linea). */
static long peek_library_id(void) {
    char p[128], line[64];
    snprintf(p, sizeof p, "%s/biblioteca.txt", g_data_dir);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    long id = -1;
    for (int i = 0; i < 2 && fgets(line, sizeof line, f); i++)
        if (!strncmp(line, "#pedido ", 8)) id = strtol(line + 8, NULL, 10);
    fclose(f);
    return id;
}

static int lib_stat(time_t *mt, long *sz) {
    char p[128];
    struct stat st;
    snprintf(p, sizeof p, "%s/biblioteca.txt", g_data_dir);
    if (stat(p, &st) != 0) return -1;
    *mt = st.st_mtime;
    *sz = (long)st.st_size;
    return 0;
}

/* Arma la lista: la carpeta music/ de la app, y las carpetas de
 * carpetas.txt (recorridas aca si se puede listar, o por el escaner). */
static void rebuild_tracks(void) {
    char dir[AU_PATH_MAX];
    g_ntracks = 0;
    g_trk.n = 0;
    g_trk.b[0] = 0;
    sb_printf(&g_trk, "Surround Test %s - lista de musica a los %.1f s\n", APP_VERSION, diag_uptime());
    sb_printf(&g_trk, "se pueden listar carpetas: %s\n\n[carpetas]\n", g_can_list ? "si" : "no (se usa el escaner)");

    /* 1. la carpeta music/ de la app */
    snprintf(dir, sizeof dir, "%s/music", g_app_dir);
    if (scan_dir(dir) <= 0) read_index(dir);

    /* 2. las carpetas elegidas */
    if (g_can_list) {
        walk_t w = { on_walk_track, NULL, 0, 0, 0, 0, time(NULL), NULL };
        for (int i = 0; i < g_nroots; i++) {
            int before = g_ntracks;
            int r = walk_root(&w, g_roots[i]);
            g_root_count[i] = r < 0 ? -1 : g_ntracks - before;
            sb_printf(&g_trk, "  %-40s %d pistas (con subcarpetas)\n", g_roots[i], g_root_count[i]);
        }
        g_lib_dirs = w.dirs;
        g_lib_cut = w.cut;
        g_navail = 0;
        walk_available(on_avail, NULL);
    } else {
        g_lib_id = load_library();
        lib_stat(&g_lib_mtime, &g_lib_size);
        avail_load();
    }

    qsort(g_tracks, (size_t)g_ntracks, AU_PATH_MAX, cmp_path);
    int w = 0;                       /* duplicados (iguales sin mayusculas) */
    for (int i = 0; i < g_ntracks; i++) {
        if (w > 0 && !strcasecmp(g_tracks[w - 1], g_tracks[i])) continue;
        if (w != i) memcpy(g_tracks[w], g_tracks[i], AU_PATH_MAX);
        w++;
    }
    g_ntracks = w;
    g_lib_tracks = w;                /* lo que se anuncia es lo que esta en la lista */
    au_set_tracks(g_tracks, g_ntracks);
    lg("pistas: %d", g_ntracks);
    sb_printf(&g_trk, "\n[pistas: %d]\n", g_ntracks);
    for (int i = 0; i < g_ntracks; i++) sb_printf(&g_trk, "  %3d  %s\n", i, g_tracks[i]);
    diag_write("tracks.txt", g_trk.b);
}

/* Buscar de nuevo: la lista conocida al instante y, si la app no puede
 * listar, el escaner en segundo plano (poll_scanner recoge el resultado). */
static void scan_tracks(void) {
    diag_step("buscando musica");
    rebuild_tracks();
    if (g_can_list) {
        snprintf(g_scan_msg, sizeof g_scan_msg, "%d pistas en %d carpetas%s", g_lib_tracks, g_lib_dirs,
                 g_lib_cut ? " (búsqueda cortada por tiempo)" : "");
    } else {
        launch_scanner();
    }
}

/* En el bucle principal: si biblioteca.txt cambio (el escaner termino, o se
 * cargo music-scan.elf a mano con PLDMGR), rehacer la lista. */
static void poll_scanner(void) {
    static Uint32 last;
    Uint32 now = SDL_GetTicks();
    if (g_can_list || now - last < 500) return;
    last = now;
    time_t mt;
    long sz;
    int changed = lib_stat(&mt, &sz) == 0 && (mt != g_lib_mtime || sz != g_lib_size);
    if (!changed && g_scan_wait && g_lib_id != g_scan_id) changed = peek_library_id() == g_scan_id;
    if (changed) {
        rebuild_tracks();
        char msg[160];
        snprintf(msg, sizeof msg, "%d pistas en %d carpetas%s", g_lib_tracks, g_lib_dirs,
                 g_lib_cut ? " (búsqueda cortada por tiempo)" : "");
        snprintf(g_scan_msg, sizeof g_scan_msg, "Última búsqueda: %s", msg);
        if (g_scan_wait && g_lib_id == g_scan_id) g_scan_wait = 0;
        char t[160];
        snprintf(t, sizeof t, "Música: %s", msg);
        toast(t);
        return;
    }
    if (g_scan_wait && (Sint32)(now - g_scan_deadline) > 0) {
        g_scan_wait = 0;
        lg("escaner: sin respuesta en %d s (pedido %ld)", SCAN_WAIT_MS / 1000, g_scan_id);
        snprintf(g_scan_msg, sizeof g_scan_msg,
                 "El escáner no respondió. Probá cargar music-scan.elf con PLDMGR (la lista se actualiza sola).");
        toast("El escáner de música no respondió");
    }
}

/* Al enchufar un USB o un disco con la app abierta, buscar de nuevo sola. La
 * app no puede listar carpetas, pero si preguntar si una existe. */
static void poll_drives(void) {
    static Uint32 last, since;
    static int known = -1, seen;
    Uint32 now = SDL_GetTicks();
    if (now - last < 1000) return;
    last = now;
    int m = 0;
    struct stat st;
    for (size_t i = 0; i < sizeof k_walk_roots / sizeof k_walk_roots[0]; i++)
        if (stat(k_walk_roots[i], &st) == 0) m |= 1 << i;
    if (known < 0) { known = seen = m; return; }
    if (m != seen) { seen = m; since = now; return; }
    if (m == known || now - since < 2000 || g_scan_wait) return;   /* esperar a que se estabilice */
    const int added = m & ~known;
    known = m;
    if (!added) return;
    lg("unidad nueva conectada: busco musica de nuevo");
    scan_tracks();
}

/* ------------------------------------------------------------ paginas */

enum { PG_SPK, PG_MUSIC, PG_NET, PG_DIRS, PG_MIX, PG_PORT, PG_COUNT };
static const char *k_pg_name[PG_COUNT] = { "Parlantes", "Música", "En línea", "Carpetas", "Mezcla", "Puerto" };

static int  g_page;
static int  g_fmt_view = AU_FMT_S16_8CH;   /* formato del puerto abierto (o el configurado) */
static int  g_sel[PG_COUNT];
static int  g_scroll[PG_COUNT];
static char g_toast[160];
static Uint32 g_toast_until;

static void toast(const char *msg) {
    snprintf(g_toast, sizeof g_toast, "%s", msg);
    g_toast_until = SDL_GetTicks() + 3500;
}

/* filas de la pagina Mezcla */
enum { MX_MODE, MX_MASTER, MX_REAR, MX_GAIN0, MX_PAD = MX_GAIN0 + AU_NCH, MX_PADGAIN,
       MX_MAP0, MX_RESETMAP = MX_MAP0 + AU_NCH, MX_ROWS };
/* filas de la pagina Puerto */
enum { PT_FMT, PT_USER, PT_APPLY, PT_SAVE, PT_ROWS };

/* Filas de la pagina Carpetas: primero las elegidas (carpetas.txt), despues
 * las unidades conectadas y sus carpetas que todavia no estan elegidas. */
static int dir_rows(void) {
    int n = g_nroots;
    for (int i = 0; i < g_navail; i++) if (find_root(g_avail[i]) < 0) n++;
    return n;
}

static const char *dir_row(int r, int *active) {
    if (r < g_nroots) { *active = 1; return g_roots[r]; }
    r -= g_nroots;
    for (int i = 0; i < g_navail; i++) {
        if (find_root(g_avail[i]) >= 0) continue;
        if (r-- == 0) { *active = 0; return g_avail[i]; }
    }
    *active = 0;
    return NULL;
}

static int page_rows(int pg) {
    switch (pg) {
        case PG_SPK:   return AU_NCH + 1;      /* + el altavoz del mando */
        case PG_MUSIC: return g_ntracks;
        case PG_NET:   return 0;               /* se maneja aparte: net_ui.h */
        case PG_DIRS:  return dir_rows();
        case PG_MIX:   return MX_ROWS;
        case PG_PORT:  return PT_ROWS;
    }
    return 0;
}

/* medidas de las paginas */
#define LINE 34
#define BODY 3
#define SMALL 2
#define LIST_Y 236
#define LIST_ROWS 16

static void row_bg(int i, int y, int selected);
static void keep_visible(int pg, int rows, int visible);
static void idle_forever(void);

#include "net_ui.h"

static int *active_map_rw(void) {
    return au_fmt_is_std(g_fmt_view) ? C.mapstd : C.map8;
}

static void on_button(int b) {
    int rows = page_rows(g_page);
    int *sel = &g_sel[g_page];

    if (kb_on) { kb_button(b); return; }
    if (g_page == PG_NET && b != B_L1 && b != B_R1) { nv_button(b); return; }
    switch (b) {
        case B_L1: g_page = (g_page + PG_COUNT - 1) % PG_COUNT; return;
        case B_R1: g_page = (g_page + 1) % PG_COUNT; return;
        case B_UP:   if (rows) *sel = (*sel + rows - 1) % rows; return;
        case B_DOWN: if (rows) *sel = (*sel + 1) % rows; return;
        case B_TRIANGLE:                       /* en cualquier pagina: cambia la senal */
            C.signal = (C.signal + 1) % SIG_COUNT;
            au_set_cfg(&C);
            return;
    }

    if (g_page == PG_SPK) {
        if (b == B_CROSS) {
            C.tone_auto = 0;
            int target = *sel == AU_NCH ? AU_PAD : *sel;
            C.tone_phys = C.tone_phys == target ? -1 : target;
        } else if (b == B_SQUARE) {
            C.tone_auto = !C.tone_auto;
            C.tone_phys = -1;
        } else if (b == B_CIRCLE) {
            C.tone_auto = 0;
            C.tone_phys = -1;
        }
        au_set_cfg(&C);
    } else if (g_page == PG_MUSIC) {
        if (b == B_CROSS && g_ntracks) {
            C.tone_auto = 0; C.tone_phys = -1;   /* que la prueba no tape la musica */
            au_set_cfg(&C);
            play_local(*sel);
        } else if (b == B_CIRCLE) play_stop();
        else if (b == B_SQUARE) {
            scan_tracks();
            *sel = 0;
            g_scroll[PG_MUSIC] = 0;
            toast(g_can_list ? "Lista de música actualizada" : "Buscando música...");
        }
        else if (b == B_L2) play_step(-1);
        else if (b == B_R2) play_step(+1);
    } else if (g_page == PG_DIRS) {
        if (b == B_CROSS && rows) {
            int active;
            const char *p = dir_row(*sel, &active);
            if (p) {
                char path[AU_PATH_MAX], t[AU_PATH_MAX + 40];
                snprintf(path, sizeof path, "%s", p);
                if (active) del_root(*sel);
                else add_root(path);
                if (roots_save() != 0) toast("No se pudo guardar carpetas.txt");
                else {
                    snprintf(t, sizeof t, "%s %.60s", active ? "Quitada:" : "Agregada:", path);
                    toast(t);
                }
                scan_tracks();
            }
        } else if (b == B_SQUARE) {
            scan_tracks();
            toast(g_can_list ? "Lista de música actualizada" : "Buscando música...");
        }
    } else if (g_page == PG_MIX) {
        int d = b == B_RIGHT ? 1 : b == B_LEFT ? -1 : 0;
        int r = *sel;
        if (r == MX_MODE && d) C.mix_mode = (C.mix_mode + MIX_COUNT + d) % MIX_COUNT;
        else if (r == MX_MASTER && d) C.master = clampf(C.master + 0.05f * d, 0.0f, 1.0f);
        else if (r == MX_REAR && d) C.rear_ms = clampi(C.rear_ms + d, 0, 40);
        else if (r >= MX_GAIN0 && r < MX_GAIN0 + AU_NCH) {
            int k = r - MX_GAIN0;
            if (d) C.gain[k] = clampf(C.gain[k] + 0.05f * d, 0.0f, 2.0f);
            if (b == B_CROSS) C.mute[k] = !C.mute[k];
        } else if (r == MX_PAD && d) {
            C.pad_mode = (C.pad_mode + PAD_COUNT + d) % PAD_COUNT;
        } else if (r == MX_PADGAIN && d) {
            C.pad_gain = clampf(C.pad_gain + 0.05f * d, 0.0f, 2.0f);
        } else if (r >= MX_MAP0 && r < MX_MAP0 + AU_NCH && d) {
            int *m = active_map_rw();
            int k = r - MX_MAP0;
            m[k] = m[k] + d;
            if (m[k] > AU_NCH - 1) m[k] = -1;
            if (m[k] < -1) m[k] = AU_NCH - 1;
        } else if (r == MX_RESETMAP && b == B_CROSS) {
            au_default_map(g_fmt_view, active_map_rw());
            toast("Mapa restablecido al orden por defecto del formato");
        }
        au_set_cfg(&C);
    } else if (g_page == PG_PORT) {
        int d = b == B_RIGHT ? 1 : b == B_LEFT ? -1 : 0;
        int r = *sel;
        if (r == PT_FMT && d) {
            static const int fmts[] = { AU_FMT_S16_STEREO, AU_FMT_S16_8CH, AU_FMT_S16_8CH_STD,
                                        AU_FMT_FLOAT_STEREO, AU_FMT_FLOAT_8CH, AU_FMT_FLOAT_8CH_STD };
            const int nf = (int)(sizeof fmts / sizeof fmts[0]);
            int i = 0;
            while (i < nf && fmts[i] != g_pend_fmt) i++;
            g_pend_fmt = fmts[((i % nf) + nf + d) % nf];
        } else if (r == PT_USER && d) {
            g_pend_user = (g_pend_user + USER_COUNT + d) % USER_COUNT;
        } else if (r == PT_APPLY && b == B_CROSS) {
            C.fmt = g_pend_fmt;
            C.user_mode = g_pend_user;
            au_set_cfg(&C);
            au_request_reopen();
            toast("Reabriendo el puerto...");
        } else if (r == PT_SAVE && b == B_CROSS) {
            toast(cfg_save() == 0 ? "Configuración guardada" : "No se pudo guardar la configuración");
        }
    }
}

/* ------------------------------------------------------------- dibujo */

static const char *output_name(unsigned o) {
    if (o & 0x01) return "primaria";
    if (o & 0x02) return "secundaria";
    if (o & 0x04) return "terciaria";
    if (o & 0x40) return "auriculares";
    if (o & 0x80) return "externa";
    return "ninguna";
}

static void fmt_time(char *b, size_t n, double s) {
    int t = (int)s;
    snprintf(b, n, "%02d:%02d", t / 60, t % 60);
}

static void keep_visible(int pg, int rows, int visible) {
    int *sel = &g_sel[pg], *sc = &g_scroll[pg];
    if (*sel >= rows) *sel = rows ? rows - 1 : 0;
    if (*sel < *sc) *sc = *sel;
    if (*sel >= *sc + visible) *sc = *sel - visible + 1;
    if (*sc < 0) *sc = 0;
}

static void row_bg(int i, int y, int selected) {
    rect(40, y - 5, SCR_W - 80, LINE, selected ? C_SEL : (i % 2 ? C_PANEL : C_BG));
}

static void draw_header(const au_status_t *st) {
    text(40, 24, 4, C_ACCENT, "SURROUND TEST");
    textf(40 + 14 * 32, 40, SMALL, C_DIM, "v" APP_VERSION "  ·  L1/R1 cambian de página  ·  triángulo cambia la señal");

    int y = 80;
    if (st->port >= 0) {
        textf(40, y, SMALL, C_GREEN, "Puerto ABIERTO  handle %#x  ·  %s  ·  usuario %#x  ·  aperturas %d",
              (unsigned)st->port, au_fmt_name(st->fmt_open), (unsigned)st->user_open, st->opens);
    } else {
        textf(40, y, SMALL, C_RED, "Puerto CERRADO  ·  sceAudioOutInit %#x  ·  sceAudioOutOpen %#x",
              (unsigned)st->init_rc, (unsigned)st->open_rc);
    }
    y += 26;
    if (st->port >= 0) {
        if (st->ps_rc == 0)
            textf(40, y, SMALL, st->ps_channel >= 6 ? C_GREEN : C_YELLOW,
                  "Salida del sistema: %u canales  ·  %s (%#x)  ·  bloques %lu  ·  fallos %lu",
                  st->ps_channel, output_name(st->ps_output), st->ps_output, st->blocks, st->out_err);
        else
            textf(40, y, SMALL, C_YELLOW, "sceAudioOutGetPortState -> %#x  ·  bloques %lu  ·  fallos %lu",
                  (unsigned)st->ps_rc, st->blocks, st->out_err);
    }
    y += 26;
    if (st->err[0]) textf(40, y, SMALL, C_RED, "%.110s", st->err);

    /* pestanas */
    int x = 40;
    for (int i = 0; i < PG_COUNT; i++) {
        char lab[32];
        snprintf(lab, sizeof lab, " %s ", k_pg_name[i]);
        int w = utf8_len(lab) * 8 * BODY;
        rect(x, 166, w, 40, i == g_page ? C_ACCENT : C_PANEL);
        text(x, 174, BODY, i == g_page ? C_BG : C_TEXT, lab);
        x += w + 16;
    }
}

static void draw_meters(const au_status_t *st) {
    int y0 = 868, h = 130, w = 200, gap = 26;
    int fmt = g_fmt_view;
    int nch = st->nch ? st->nch : au_fmt_nch(fmt);
    rect(0, y0 - 18, SCR_W, SCR_H - y0 + 18, C_PANEL);
    for (int k = 0; k < AU_NCH; k++) {
        int x = 40 + k * (w + gap);
        rect(x, y0, w, h, C_BG);
        if (k < nch) {
            double pk = st->peak[k];
            double lv = pk > 0.000001 ? (20.0 * SDL_log10(pk) + 60.0) / 60.0 : 0.0;
            if (lv < 0) lv = 0;
            if (lv > 1) lv = 1;
            int bh = (int)(lv * h);
            rgb_t col = pk > 0.98 ? C_RED : (st->tone_now == k ? C_YELLOW : C_GREEN);
            rect(x, y0 + h - bh, w, bh, col);
        }
        textf(x, y0 + h + 10, SMALL, k < nch ? C_TEXT : C_DIM, "%d %.12s", k, au_phys_name(fmt, k));
    }
}

static void draw_page_spk(const au_status_t *st) {
    int fmt = g_fmt_view;
    int nch = st->nch ? st->nch : au_fmt_nch(fmt);
    const int *map = au_map_for(&C, fmt);

    textf(40, LIST_Y - 6, SMALL, C_DIM, "Señal: %s   ·   recorrido automático: %s",
          au_signal_name(C.signal), C.tone_auto ? "SÍ" : "no");
    int y = LIST_Y + 30;
    for (int k = 0; k < AU_NCH; k++, y += LINE + 8) {
        int sel = g_sel[PG_SPK] == k;
        row_bg(k, y, sel);
        int exists = k < nch;
        rgb_t col = exists ? C_TEXT : C_DIM;
        textf(56, y, BODY, sel ? C_ACCENT : col, "%s %d", sel ? ">" : " ", k);
        text(56 + 5 * 24, y, BODY, col, au_phys_name(fmt, k));

        char recv[96] = "";
        if (!exists) snprintf(recv, sizeof recv, "(no existe en estéreo)");
        else if (nch == 2) snprintf(recv, sizeof recv, "música: downmix estéreo");
        else {
            for (int l = 0; l < AU_NCH; l++) if (map[l] == k) {
                if (recv[0]) strncat(recv, ", ", sizeof recv - strlen(recv) - 1);
                strncat(recv, au_logical_name(l), sizeof recv - strlen(recv) - 1);
            }
            if (!recv[0]) snprintf(recv, sizeof recv, "(nada mapeado)");
        }
        textf(56 + 26 * 24, y + 4, SMALL, C_DIM, "música: %.50s", recv);
        if (st->tone_now == k) text(SCR_W - 260, y, BODY, C_YELLOW, "SONANDO");
    }
    {   /* el altavoz del mando, como un parlante mas */
        int sel = g_sel[PG_SPK] == AU_NCH;
        row_bg(AU_NCH, y, sel);
        textf(56, y, BODY, sel ? C_ACCENT : C_TEXT, "%s M", sel ? ">" : " ");
        text(56 + 5 * 24, y, BODY, C_TEXT, "Altavoz del mando");
        char info[120];
        if (st->pad_port >= 0) snprintf(info, sizeof info, "abierto · música: %s", au_pad_name(C.pad_mode));
        else if (st->pad_rc == 0) snprintf(info, sizeof info, "se abre al usarlo (X o página Mezcla)");
        else if (st->pad_rc == -1) snprintf(info, sizeof info, "sin usuario en primer plano");
        else snprintf(info, sizeof info, "no abrió (%#x)", (unsigned)st->pad_rc);
        textf(56 + 26 * 24, y + 4, SMALL, st->pad_port >= 0 ? C_DIM : C_YELLOW, "%.60s", info);
        if (st->tone_now == AU_PAD) text(SCR_W - 260, y, BODY, C_YELLOW, "SONANDO");
        y += LINE + 8;
    }
    if (nch == 2)
        text(40, y + 6, SMALL, C_YELLOW, "El puerto está en estéreo: solo existen 0 y 1. Cambialo en la página Puerto.");
}

static void draw_page_music(const au_status_t *st) {
    char pos[16], len[16];
    fmt_time(pos, sizeof pos, st->pos_s);
    fmt_time(len, sizeof len, st->len_s);
    if (st->playing)
        textf(40, LIST_Y - 6, SMALL, C_GREEN, "Sonando: %s  ·  %s  ·  %s / %s", nv_show(st->src, 55), st->info, pos,
              st->len_s > 0 ? len : "--:--");
    else
        text(40, LIST_Y - 6, SMALL, C_DIM, "Nada sonando.");
    if (C.tone_phys >= 0 || C.tone_auto)
        text(40, LIST_Y + 18, SMALL, C_YELLOW, "(la prueba de parlantes está pausando la música: círculo en Parlantes)");

    if (!g_ntracks) {
        int y = LIST_Y + 40;
        text(56, y, BODY, C_TEXT, "No encontré música. Formatos: " FMT_NAMES "."); y += LINE * 2;
        if (g_scan_wait) { text(56, y, SMALL, C_YELLOW, "Buscando en las carpetas elegidas..."); y += LINE; }
        else if (g_scan_msg[0]) { textf(56, y, SMALL, C_YELLOW, "%.100s", g_scan_msg); y += LINE; }
        text(56, y, SMALL, C_DIM, "Se busca en la carpeta music/ de la app y en las carpetas de la página Carpetas,"); y += LINE;
        textf(56, y, SMALL, C_DIM, "con sus subcarpetas. Por defecto: %s/music y los USB enteros.", g_data_dir); y += LINE;
        text(56, y, SMALL, C_DIM, "En Carpetas podés agregar o quitar carpetas del USB con X."); y += LINE;
        y += LINE;
        text(56, y, SMALL, C_DIM, "Un FLAC o WAV de 6 u 8 canales se reproduce con sus canales originales.");
        return;
    }
    const int vis = LIST_ROWS - 1;           /* la primera linea es el encabezado */
    keep_visible(PG_MUSIC, g_ntracks, vis);
    int y = LIST_Y + 30;
    for (int i = g_scroll[PG_MUSIC]; i < g_ntracks && i < g_scroll[PG_MUSIC] + vis; i++, y += LINE) {
        int sel = g_sel[PG_MUSIC] == i;
        row_bg(i, y, sel);
        const char *base = strrchr(g_tracks[i], '/');
        base = base ? base + 1 : g_tracks[i];
        rgb_t col = st->track == i ? C_GREEN : (sel ? C_ACCENT : C_TEXT);
        textf(56, y, BODY, col, "%s %.72s", st->track == i ? ">" : " ", base);
    }
}

static void draw_page_dirs(void) {
    if (g_scan_wait) text(40, LIST_Y - 6, SMALL, C_YELLOW, "Buscando música en las carpetas elegidas...");
    else textf(40, LIST_Y - 6, SMALL, C_DIM, "%.110s", g_scan_msg[0] ? g_scan_msg : "Sin búsquedas todavía.");
    int rows = dir_rows();
    if (!rows) {
        text(56, LIST_Y + 40, BODY, C_TEXT, "No hay carpetas elegidas ni USB detectados.");
        return;
    }
    const int vis = LIST_ROWS - 1;
    keep_visible(PG_DIRS, rows, vis);
    int y = LIST_Y + 30;
    for (int r = g_scroll[PG_DIRS]; r < rows && r < g_scroll[PG_DIRS] + vis; r++, y += LINE) {
        int sel = g_sel[PG_DIRS] == r, active;
        const char *p = dir_row(r, &active);
        if (!p) break;
        row_bg(r, y, sel);
        textf(56, y, BODY, sel ? C_ACCENT : (active ? C_TEXT : C_DIM), "%s %.52s", active ? "[x]" : "[ ]", p);
        if (active && r < g_nroots) {
            int c = g_root_count[r];
            if (c >= 0) textf(SCR_W - 400, y + 4, SMALL, c ? C_GREEN : C_DIM, "%d pistas", c);
            else if (c == -1) text(SCR_W - 400, y + 4, SMALL, C_YELLOW, "no está (¿USB desconectado?)");
        }
    }
}

static void draw_page_mix(const au_status_t *st) {
    (void)st;
    keep_visible(PG_MIX, MX_ROWS, LIST_ROWS);
    const int *map = au_map_for(&C, g_fmt_view);
    int y = LIST_Y;
    for (int r = g_scroll[PG_MIX]; r < MX_ROWS && r < g_scroll[PG_MIX] + LIST_ROWS; r++, y += LINE) {
        int sel = g_sel[PG_MIX] == r;
        row_bg(r, y, sel);
        rgb_t col = sel ? C_ACCENT : C_TEXT;
        char b[160];
        if (r == MX_MODE) snprintf(b, sizeof b, "Modo:  < %s >", au_mix_name(C.mix_mode));
        else if (r == MX_MASTER) snprintf(b, sizeof b, "Volumen general:  %d%%", (int)(C.master * 100 + 0.5f));
        else if (r == MX_REAR) snprintf(b, sizeof b, "Retardo de los surround:  %d ms (los traseros +10 ms)", C.rear_ms);
        else if (r >= MX_GAIN0 && r < MX_GAIN0 + AU_NCH) {
            int k = r - MX_GAIN0;
            snprintf(b, sizeof b, "Ganancia %-16s %3d%% %s", au_logical_name(k),
                     (int)(C.gain[k] * 100 + 0.5f), C.mute[k] ? " [SILENCIADO]" : "");
        } else if (r == MX_PAD) {
            snprintf(b, sizeof b, "Altavoz del mando:  < %s >", au_pad_name(C.pad_mode));
        } else if (r == MX_PADGAIN) {
            snprintf(b, sizeof b, "Volumen del altavoz del mando:  %d%%", (int)(C.pad_gain * 100 + 0.5f));
        } else if (r >= MX_MAP0 && r < MX_MAP0 + AU_NCH) {
            int k = r - MX_MAP0;
            if (map[k] < 0) snprintf(b, sizeof b, "Mapa %-16s -> apagado", au_logical_name(k));
            else snprintf(b, sizeof b, "Mapa %-16s -> índice %d (%s)", au_logical_name(k), map[k],
                          au_phys_name(g_fmt_view, map[k]));
        } else snprintf(b, sizeof b, "[ Restablecer el mapa al orden del formato ]");
        text(56, y, BODY, col, b);
    }
    textf(40, LIST_Y + LIST_ROWS * LINE + 4, SMALL, C_DIM,
          "El mapa que se edita es el del puerto abierto (%s).", au_fmt_name(g_fmt_view));
}

static void draw_page_port(const au_status_t *st) {
    int y = LIST_Y;
    for (int r = 0; r < PT_ROWS; r++, y += LINE + 10) {
        int sel = g_sel[PG_PORT] == r;
        row_bg(r, y, sel);
        rgb_t col = sel ? C_ACCENT : C_TEXT;
        switch (r) {
            case PT_FMT:   textf(56, y, BODY, col, "Formato:  < %s >", au_fmt_name(g_pend_fmt)); break;
            case PT_USER:  textf(56, y, BODY, col, "Usuario:  < %s >", au_user_name(g_pend_user)); break;
            case PT_APPLY: text(56, y, BODY, col, "[ Aplicar: cerrar y reabrir el puerto ]"); break;
            case PT_SAVE:  text(56, y, BODY, col, "[ Guardar configuración ]"); break;
        }
    }
    y += 20;
    if (g_pend_fmt != C.fmt || g_pend_user != C.user_mode) {
        text(56, y, SMALL, C_YELLOW, "Hay cambios sin aplicar: tocá Aplicar para reabrir el puerto.");
        y += 30;
    }
    textf(56, y, SMALL, C_DIM, "sceAudioOutInit -> %#x   ·   último sceAudioOutOpen -> %#x   ·   SetVolume -> %#x",
          (unsigned)st->init_rc, (unsigned)st->open_rc, (unsigned)st->vol_rc); y += 28;
    if (st->user_rc == 0) textf(56, y, SMALL, C_DIM, "Usuario en primer plano: %#x", (unsigned)st->fg_user);
    else textf(56, y, SMALL, C_DIM, "sceUserServiceGetForegroundUser -> %#x", (unsigned)st->user_rc);
    y += 28;
    textf(56, y, SMALL, C_DIM, "Último sceAudioOutOutput -> %#x", (unsigned)st->last_out_rc);
    y += 28;
    textf(56, y, SMALL, C_DIM, "Log: %.60s   ·   config: %.60s", g_log_path, g_cfg_path);
    y += 40;
    text(56, y, SMALL, C_DIM, "Si no se oye nada: probá primero S16 estéreo con el tono. Si eso suena,");
    y += 26;
    text(56, y, SMALL, C_DIM, "el proceso puede sacar audio y el problema es solo el formato de 8 canales.");
    y += 40;
    text(56, y, SMALL, C_DIM, "Para salir: botón PS y cerrar la app desde el menú de la consola.");
}

static void draw_footer(void) {
    const char *h = "";
    switch (g_page) {
        case PG_SPK:   h = "X: tono en el canal elegido   Cuadrado: recorrer todos   Círculo: parar"; break;
        case PG_MUSIC: h = "X: reproducir   Círculo: parar   Cuadrado: buscar de nuevo   L2/R2: pista anterior/siguiente"; break;
        case PG_NET:
            h = kb_on ? "" : nv_list ? "X: escuchar   Triángulo: favorito   Círculo: volver   Cuadrado: parar   L2/R2: anterior/siguiente"
                                     : "X: elegir   Cuadrado: parar   L2/R2: anterior/siguiente";
            break;
        case PG_DIRS:  h = "X: agregar o quitar la carpeta (con sus subcarpetas)   Cuadrado: buscar de nuevo"; break;
        case PG_MIX:   h = "Izq/Der: cambiar valor   X: silenciar canal / restablecer mapa"; break;
        case PG_PORT:  h = "Izq/Der: cambiar   X: ejecutar"; break;
    }
    text(40, 822, SMALL, C_DIM, h);
    if (g_toast[0] && SDL_GetTicks() < g_toast_until) {
        /* a la derecha de las pestanas, donde no tapa ninguna lista */
        int w = utf8_len(g_toast) * 8 * SMALL + 40;
        rect(SCR_W - w - 40, 164, w, 44, C_ACCENT);
        text(SCR_W - w - 20, 178, SMALL, C_BG, g_toast);
    }
}

static void draw(void) {
    au_status_t st;
    au_get_status(&st);
    g_fmt_view = st.port >= 0 && st.fmt_open ? st.fmt_open : C.fmt;

    vid_clear(C_BG);
    draw_header(&st);
    switch (g_page) {
        case PG_SPK:   draw_page_spk(&st); break;
        case PG_MUSIC: draw_page_music(&st); break;
        case PG_NET:   draw_page_net(); break;
        case PG_DIRS:  draw_page_dirs(); break;
        case PG_MIX:   draw_page_mix(&st); break;
        case PG_PORT:  draw_page_port(&st); break;
    }
    draw_footer();
    draw_meters(&st);
}

/* ---------------------------------------------------------------- main */

/* -------------------------------------------------------- status.txt */

static unsigned long g_frames, g_frame_fail;
static int g_joysticks, g_last_button = -1;
static int g_vstep, g_vrc;

static void write_status(void) {
    static sbuf_t sb;
    au_status_t st;
    au_get_status(&st);
    sb.n = 0;
    sb.b[0] = 0;
    sb_printf(&sb, "Surround Test %s - estado a los %.1f s\n\n", APP_VERSION, diag_uptime());
    sb_printf(&sb, "[app]\n  pagina %s, cuadros %lu, cuadros fallidos %lu, VideoOut paso %d rc %#x\n",
              k_pg_name[g_page], g_frames, g_frame_fail, g_vstep, (unsigned)g_vrc);
    sb_printf(&sb, "  mandos %d, ultimo boton %d, pistas %d, listar carpetas %s\n",
              g_joysticks, g_last_button, g_ntracks, g_can_list ? "si" : "no");
    sb_printf(&sb, "  elevacion (lapy.elf): estado %d via %s\n", g_elev_status, g_elev_how);
    sb_printf(&sb, "  escaner: pedido %ld, esperando %d, biblioteca del pedido %ld (%d pistas, %d carpetas%s)\n",
              g_scan_id, g_scan_wait, g_lib_id, g_lib_tracks, g_lib_dirs, g_lib_cut ? ", cortada" : "");
    sb_printf(&sb, "  %s\n", g_scan_msg);
    sb_printf(&sb, "\n[puerto]\n  sceAudioOutInit %#x, sceUserServiceGetForegroundUser %#x (usuario %#x)\n",
              (unsigned)st.init_rc, (unsigned)st.user_rc, (unsigned)st.fg_user);
    sb_printf(&sb, "  ultimo sceAudioOutOpen %#x, SetVolume %#x, aperturas %d\n",
              (unsigned)st.open_rc, (unsigned)st.vol_rc, st.opens);
    if (st.port >= 0)
        sb_printf(&sb, "  ABIERTO: handle %#x, %s, usuario %#x, %d canales\n",
                  (unsigned)st.port, au_fmt_name(st.fmt_open), (unsigned)st.user_open, st.nch);
    else
        sb_printf(&sb, "  CERRADO\n");
    sb_printf(&sb, "  GetPortState %#x: salida %#x (%s), %u canales, volumen %d\n",
              (unsigned)st.ps_rc, st.ps_output, output_name(st.ps_output), st.ps_channel, st.ps_volume);
    sb_printf(&sb, "  bloques %lu, fallos de sceAudioOutOutput %lu, ultimo rc %#x\n",
              st.blocks, st.out_err, (unsigned)st.last_out_rc);
    sb_printf(&sb, "  picos por indice fisico:");
    for (int k = 0; k < AU_NCH; k++) sb_printf(&sb, " %d=%.3f", k, (double)st.peak[k]);
    sb_printf(&sb, "\n  tono sonando en el indice %d (%d = altavoz del mando)\n", st.tone_now, AU_PAD);
    sb_printf(&sb, "\n[altavoz del mando]\n  sceAudioOutOpen(PADSPK) %#x, puerto %#x, usuario %#x, SetVolume %#x\n",
              (unsigned)st.pad_rc, (unsigned)st.pad_port, (unsigned)st.pad_user, (unsigned)st.pad_vol_rc);
    sb_printf(&sb, "  modo %s, volumen %.2f, pico %.3f, fallos de sceAudioOutOutputs %lu\n",
              au_pad_name(C.pad_mode), (double)C.pad_gain, (double)st.pad_peak, st.pad_err);
    sb_printf(&sb, "\n[musica]\n  %s pista %d: %s\n  %s  %.1f / %.1f s\n",
              st.playing ? "sonando" : "parada", st.track, st.src, st.info, st.pos_s, st.len_s);
    sb_printf(&sb, "  ultimo error: %s\n", st.err[0] ? st.err : "(ninguno)");
    {
        static st_status_t o;
        st_get(&o);
        sb_printf(&sb, "\n[en linea]\n  %s: %s (%s)\n  %s, %s, ahora \"%s\"\n", st_state_name(o.state), o.item.title,
                  o.item.ref, o.what, o.info, o.now);
        sb_printf(&sb, "  %.1f / %.1f s, adelantado %.1f s, cortes %u, error: %s\n", o.pos_s, o.len_s, o.buffer_s, o.cuts,
                  o.err[0] ? o.err : "(ninguno)");
        sb_printf(&sb, "  busqueda \"%s\": %d resultados, %s\n  celular: %s\n", nv_s.heading, nv_s.n,
                  nv_s.err[0] ? nv_s.err : nv_s.busy ? "buscando" : "ok", nv_phone[0] ? nv_phone : "no atiende");
    }
    sb_printf(&sb, "\n[config en uso]\n  formato %s, usuario %s (pendientes: %s, %s)\n",
              au_fmt_name(C.fmt), au_user_name(C.user_mode), au_fmt_name(g_pend_fmt), au_user_name(g_pend_user));
    sb_printf(&sb, "  senal %s, tono en %d, recorrido %d, mezcla %s, volumen %.2f, retardo %d ms\n",
              au_signal_name(C.signal), C.tone_phys, C.tone_auto, au_mix_name(C.mix_mode),
              (double)C.master, C.rear_ms);
    sb_printf(&sb, "  map8:  ");
    for (int k = 0; k < AU_NCH; k++) sb_printf(&sb, " %d", C.map8[k]);
    sb_printf(&sb, "\n  mapstd:");
    for (int k = 0; k < AU_NCH; k++) sb_printf(&sb, " %d", C.mapstd[k]);
    sb_printf(&sb, "\n  ganancia:");
    for (int k = 0; k < AU_NCH; k++) sb_printf(&sb, " %.2f%s", (double)C.gain[k], C.mute[k] ? "(M)" : "");
    sb_printf(&sb, "\n");
    diag_write("status.txt", sb.b);
}

/* La plantilla: volver de main o llamar a exit cuelga la app. */
static void idle_forever(void) {
    diag_step("en espera (sin interfaz)");
    for (;;) { write_status(); SDL_Delay(2000); }
}

int main(int argc, char *argv[]) {
    (void)argc; (void)argv;

    /* Como OliSe (src/main.cpp): main es el punto de entrada real. */
    SDL_SetMainReady();

    pick_data_dir();
    diag_step("primera linea del log");
    lg("==== Surround Test " APP_VERSION " (" __DATE__ " " __TIME__ ") pid %d ====", (int)getpid());
    lg("datos en %s", g_data_dir);
    if (g_prev_crash) lg("la ejecucion anterior se cayo: ver crash.prev.txt");
    diag_step("carpeta de la app");
    find_app_dir();

    /* El user service antes que el audio, con NULL como hacen websrv (sys.c),
     * SDL-PS5 (SDL_ps5joystick.c, que acepta 0x80960003 = ya inicializado),
     * Nativehbl (bootstrap.c) y el sample audio-wav de OpenOrbis. */
    diag_step("sceUserServiceInitialize");
    int urc = sceUserServiceInitialize(NULL);
    lg("sceUserServiceInitialize -> %#x", (unsigned)urc);

    /* Pantalla primero (oculta el splash). */
    diag_step("VideoOut");
    int vrc = 0, vstep = vid_init(&vrc);
    g_vstep = vstep;
    g_vrc = vrc;
    static const char *k_vsteps[] = { "ok", "sceVideoOutOpen", "memoria directa insuficiente (MiB)",
                                      "sceKernelAllocateDirectMemory", "sceKernelMapDirectMemory",
                                      "sceVideoOutRegisterBuffers2", "primer sceVideoOutSubmitFlip",
                                      "primer sceVideoOutWaitVblank" };
    if (vstep != 0) lg("VideoOut fallo en el paso %d, %s (%#x)", vstep, k_vsteps[vstep], (unsigned)vrc);
    else lg("VideoOut ok");

    /* SDL de a un subsistema, como OliSe, para saber cual falla. */
    diag_step("SDL_Init");
    const char *sdl_fail = NULL;
    if (SDL_Init(0) != 0) sdl_fail = "SDL_Init(0)";
    else if (SDL_InitSubSystem(SDL_INIT_TIMER) != 0) sdl_fail = "SDL_INIT_TIMER";
    else if (SDL_InitSubSystem(SDL_INIT_EVENTS) != 0) sdl_fail = "SDL_INIT_EVENTS";
    int sdl_ok = sdl_fail == NULL;
    char sdl_err[160] = "";
    if (!sdl_ok) {
        snprintf(sdl_err, sizeof sdl_err, "%s: %s", sdl_fail, SDL_GetError());
        lg("SDL fallo en %s", sdl_err);
    } else {
        diag_step("SDL joystick");
        if (SDL_InitSubSystem(SDL_INIT_JOYSTICK) != 0) {
            snprintf(sdl_err, sizeof sdl_err, "SDL_INIT_JOYSTICK: %s", SDL_GetError());
            lg("SDL joystick: %s", sdl_err);
        } else {
            g_joysticks = SDL_NumJoysticks();
            lg("joysticks: %d", g_joysticks);
            for (int i = 0; i < g_joysticks; i++) SDL_JoystickOpen(i);
        }
    }

    diag_step("pedido a etaHEN para listar");
    request_listing();

    /* system.txt: la foto del arranque */
    {
        SDL_version sv;
        SDL_GetVersion(&sv);
        sb_printf(&g_sys, "\n[arranque]\n  version %s (%s %s), pid %d\n", APP_VERSION, __DATE__, __TIME__, (int)getpid());
        sb_printf(&g_sys, "  sceUserServiceInitialize -> %#x\n", (unsigned)urc);
        sb_printf(&g_sys, "  memoria directa: %zu MiB\n", sceKernelGetDirectMemorySize() >> 20);
        sb_printf(&g_sys, "  VideoOut: paso %d (%s), rc %#x\n", vstep, k_vsteps[vstep], (unsigned)vrc);
        sb_printf(&g_sys, "  SDL %d.%d.%d: %s\n", sv.major, sv.minor, sv.patch, sdl_err[0] ? sdl_err : "ok");
        sb_printf(&g_sys, "  mandos: %d\n", g_joysticks);
        sb_printf(&g_sys, "  listar carpetas: %s (etaHEN; si no, lapy.elf: estado %d via %s)\n",
                  g_can_list ? "si" : "no", g_elev_status, g_elev_how);
        sb_printf(&g_sys, "\n[rutas]\n");
        static const char *paths[] = {
            "/app0", "/app0/music", "/app0/music/index.txt", "/data", "/data/homebrew",
            "/data/surround-test", "/download0", "/mnt/usb0", "/mnt/usb1", "/mnt/ext0",
        };
        for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) sb_stat(&g_sys, paths[i]);
    }

    g_tracks = calloc(AU_MAX_TRACKS, AU_PATH_MAX);
    if (!g_tracks) { lg("sin memoria para la lista de pistas"); vid_notify("Surround Test: sin memoria"); idle_forever(); }

    diag_step("config");
    cfg_load();
    roots_load();
    sb_printf(&g_sys, "\n[escaner de musica]\n  carpetas a escanear: %d (%s)\n", g_nroots, g_roots_path);
    scan_tracks();

    /* El puerto de audio se abre recien ahora, con la pantalla lista: el
     * mismo orden que Nativehbl y OliSe (video y despues audio). */
    diag_step("au_start");
    int arc = au_start(&C);
    if (arc != 0) lg("no arranco el hilo de audio");
    diag_step("en linea");
    nv_init();
    diag_step("audio al arrancar");
    SDL_Delay(300);      /* que el hilo de audio intente abrir el puerto */
    {
        au_status_t st;
        au_get_status(&st);
        sb_printf(&g_sys, "\n[audio al arrancar]\n  hilo: %s\n  sceAudioOutInit %#x, sceAudioOutOpen %#x, puerto %d (%s)\n",
                  arc == 0 ? "ok" : "NO arranco", (unsigned)st.init_rc, (unsigned)st.open_rc, st.port,
                  st.port >= 0 ? au_fmt_name(st.fmt_open) : "cerrado");
        sb_printf(&g_sys, "  GetPortState %#x: %u canales en la salida\n", (unsigned)st.ps_rc, st.ps_channel);
        diag_write("system.txt", g_sys.b);
    }
    write_status();

    if (vstep != 0 || !sdl_ok) {
        /* Sin pantalla o sin mando igual sirve: recorre los canales con tono. */
        char msg[128];
        snprintf(msg, sizeof msg, "Surround Test: sin %s (paso %d, %#x). Recorro los canales con tono.",
                 vstep ? "pantalla" : "mando", vstep, (unsigned)vrc);
        vid_notify(msg);
        C.tone_auto = 1;
        C.signal = SIG_TONE_440;
        au_set_cfg(&C);
        idle_forever();
    }

    int held = -1;
    Uint32 held_since = 0, last_rep = 0, last_status = SDL_GetTicks();
    diag_step("bucle principal");

    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
                case SDL_JOYDEVICEADDED:
                    SDL_JoystickOpen(e.jdevice.which);
                    g_joysticks = SDL_NumJoysticks();
                    lg("mando conectado (%d)", e.jdevice.which);
                    break;
                case SDL_JOYDEVICEREMOVED:
                    held = -1;            /* que no quede repitiendo una direccion */
                    lg("mando desconectado");
                    break;
                case SDL_JOYBUTTONDOWN:
                    if (e.jbutton.button < B_MAX) {
                        g_last_button = e.jbutton.button;
                        on_button(e.jbutton.button);
                        if (e.jbutton.button >= B_UP && e.jbutton.button <= B_RIGHT) {
                            held = e.jbutton.button;
                            held_since = last_rep = SDL_GetTicks();
                        }
                    }
                    break;
                case SDL_JOYBUTTONUP:
                    if (e.jbutton.button == held) held = -1;
                    break;
            }
        }
        /* repeticion al mantener el pad direccional */
        Uint32 now = SDL_GetTicks();
        if (held >= 0 && now - held_since > 400 && now - last_rep > 70) {
            on_button(held);
            last_rep = now;
        }
        poll_scanner();
        poll_drives();
        nv_poll();
        vid_begin();
        draw();
        if (vid_end() != 0) {
            static int logged;      /* una sola vez: que el log no crezca sin limite */
            if (!logged) { lg("fallo la presentacion de un cuadro (sigo intentando)"); logged = 1; }
            g_frame_fail++;
            SDL_Delay(100);
        } else {
            g_frames++;
        }
        if (now - last_status >= 2000) {
            write_status();
            last_status = now;
        }
    }
}
