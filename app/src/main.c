/* Surround Test - app homebrew para PS5 que reproduce musica y senales de
 * prueba por todos los parlantes del sistema.
 *
 * Se lanza desde el Homebrew Launcher de websrv (ps5-payload-dev/websrv), que
 * arranca una app real con el usuario en primer plano y ejecuta este ELF
 * dentro (src/ps5/hbldr.c). La interfaz es SDL2 de ps5-payload-dev
 * (rama release-2.30.x-ps5) con renderer por software, como Nativehbl.
 * En PS5 SDL no renombra main a SDL_main (include/SDL_main.h no tiene rama
 * PS5), asi que este main es el punto de entrada real: hacemos a mano lo que
 * haria src/main/ps5/SDL_ps5_main.c (ocultar el splash, LoadExec "exit").
 * El audio NO pasa por SDL: su backend de PS5 solo abre mono o estereo
 * (SDL_ps5audio.c), asi que audio.c usa sceAudioOut directo.
 */

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <SDL.h>

#include "audio.h"
#include "decode.h"

#include "../third_party/font8x8_basic.h"
#include "../third_party/font8x8_ext_latin.h"

#define APP_VERSION "0.1"
#define DATA_DIR    "/data/surround-test"
#define LOG_PATH    DATA_DIR "/log.txt"
#define CFG_PATH    DATA_DIR "/config.txt"

#define SCR_W 1920
#define SCR_H 1080

int sceUserServiceInitialize(void *);
int sceSystemServiceHideSplashScreen(void);
int sceSystemServiceLoadExec(const char *, const char **);   /* SDL_ps5_main.c */

/* Botones del joystick de SDL-PS5: indice en btn_map[] de
 * src/joystick/ps5/SDL_ps5joystick.c */
enum {
    B_CROSS = 0, B_CIRCLE = 1, B_SQUARE = 2, B_TRIANGLE = 3,
    B_OPTIONS = 6, B_L1 = 9, B_R1 = 10,
    B_UP = 11, B_DOWN = 12, B_LEFT = 13, B_RIGHT = 14,
    B_L2 = 15, B_R2 = 16, B_MAX = 17
};

/* ----------------------------------------------------------- colores */

typedef struct { Uint8 r, g, b; } rgb_t;
static const rgb_t C_BG     = { 0x10, 0x14, 0x18 };
static const rgb_t C_PANEL  = { 0x1c, 0x23, 0x2b };
static const rgb_t C_SEL    = { 0x24, 0x3b, 0x55 };
static const rgb_t C_TEXT   = { 0xe6, 0xe6, 0xe6 };
static const rgb_t C_DIM    = { 0x8a, 0x96, 0xa3 };
static const rgb_t C_ACCENT = { 0x4f, 0xc3, 0xf7 };
static const rgb_t C_GREEN  = { 0x66, 0xbb, 0x6a };
static const rgb_t C_RED    = { 0xef, 0x53, 0x50 };
static const rgb_t C_YELLOW = { 0xff, 0xca, 0x28 };

static SDL_Window   *g_win;
static SDL_Renderer *g_ren;
static SDL_Texture  *g_font;

/* ------------------------------------------------------------- texto */

static int font_build(void) {
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 128, 128, 32, SDL_PIXELFORMAT_RGBA8888);
    if (!s) return -1;
    SDL_LockSurface(s);
    for (int cp = 0; cp < 256; cp++) {
        const char *g = NULL;
        if (cp < 128) g = font8x8_basic[cp];
        else if (cp >= 0xA0) g = font8x8_ext_latin[cp - 0xA0];
        if (!g) continue;
        int gx = (cp % 16) * 8, gy = (cp / 16) * 8;
        for (int y = 0; y < 8; y++) {
            Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + (size_t)(gy + y) * s->pitch);
            for (int x = 0; x < 8; x++)                       /* bit 0 = pixel izquierdo */
                row[gx + x] = ((unsigned char)g[y] >> x) & 1 ? 0xFFFFFFFFu : 0x00000000u;
        }
    }
    SDL_UnlockSurface(s);
    g_font = SDL_CreateTextureFromSurface(g_ren, s);
    SDL_FreeSurface(s);
    if (!g_font) return -1;
    SDL_SetTextureBlendMode(g_font, SDL_BLENDMODE_BLEND);
    return 0;
}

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

static int text(int x, int y, int scale, rgb_t c, const char *s) {
    SDL_SetTextureColorMod(g_font, c.r, c.g, c.b);
    int x0 = x;
    while (*s) {
        int cp = utf8_next(&s);
        SDL_Rect src = { (cp % 16) * 8, (cp / 16) * 8, 8, 8 };
        SDL_Rect dst = { x, y, 8 * scale, 8 * scale };
        SDL_RenderCopy(g_ren, g_font, &src, &dst);
        x += 8 * scale;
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
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, 255);
    SDL_Rect r = { x, y, w, h };
    SDL_RenderFillRect(g_ren, &r);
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
    c->tone_phys = -1;      /* nunca arrancar haciendo ruido */
    c->tone_auto = 0;
}

static void cfg_load(void) {
    au_default_cfg(&C);
    FILE *f = fopen(CFG_PATH, "r");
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
        }
        fclose(f);
        lg("config leida de %s", CFG_PATH);
    }
    cfg_sanitize(&C);
    g_pend_fmt = C.fmt;
    g_pend_user = C.user_mode;
}

static int cfg_save(void) {
    FILE *f = fopen(CFG_PATH, "w");
    if (!f) { lg("no se pudo escribir %s: %d", CFG_PATH, errno); return -1; }
    fprintf(f, "# Surround Test " APP_VERSION "\n");
    fprintf(f, "fmt=%d\nuser=%d\n", C.fmt, C.user_mode);
    fprintf(f, "map8=");   for (int i = 0; i < AU_NCH; i++) fprintf(f, "%d%s", C.map8[i], i < AU_NCH - 1 ? "," : "\n");
    fprintf(f, "mapstd="); for (int i = 0; i < AU_NCH; i++) fprintf(f, "%d%s", C.mapstd[i], i < AU_NCH - 1 ? "," : "\n");
    fprintf(f, "gain=");   for (int i = 0; i < AU_NCH; i++) fprintf(f, "%.2f%s", (double)C.gain[i], i < AU_NCH - 1 ? "," : "\n");
    fprintf(f, "mute=");   for (int i = 0; i < AU_NCH; i++) fprintf(f, "%d%s", C.mute[i], i < AU_NCH - 1 ? "," : "\n");
    fprintf(f, "master=%.2f\nmix=%d\nrear_ms=%d\nsignal=%d\n", (double)C.master, C.mix_mode, C.rear_ms, C.signal);
    fclose(f);
    lg("config guardada en %s", CFG_PATH);
    return 0;
}

/* ---------------------------------------------------------- pistas */

static char (*g_tracks)[AU_PATH_MAX];
static int  g_ntracks;

static int cmp_path(const void *a, const void *b) {
    return strcasecmp((const char *)a, (const char *)b);
}

static void scan_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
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
}

static void scan_tracks(void) {
    char dir[AU_PATH_MAX], cwd[AU_PATH_MAX];
    /* Solo en minusculas: el USB suele ser exFAT/FAT, que no distingue
     * mayusculas, y "Music" y "music" darian cada archivo dos veces. */
    static const char *subs[] = { "surround", "music", "musica" };
    g_ntracks = 0;
    lg("buscando musica...");
    for (int i = 0; i < 8; i++) {
        static const char *roots[] = { "/mnt/usb%d", "/mnt/ext%d" };
        for (int r = 0; r < 2; r++) {
            char root[64];
            snprintf(root, sizeof root, roots[r], i);
            for (size_t s = 0; s < sizeof subs / sizeof subs[0]; s++) {
                snprintf(dir, sizeof dir, "%s/%s", root, subs[s]);
                scan_dir(dir);
            }
        }
    }
    scan_dir(DATA_DIR "/music");
    if (getcwd(cwd, sizeof cwd)) {
        snprintf(dir, sizeof dir, "%s/music", cwd);
        scan_dir(dir);
    }
    qsort(g_tracks, (size_t)g_ntracks, AU_PATH_MAX, cmp_path);
    int w = 0;                       /* duplicados (iguales sin mayusculas) */
    for (int i = 0; i < g_ntracks; i++) {
        if (w > 0 && !strcasecmp(g_tracks[w - 1], g_tracks[i])) continue;
        if (w != i) memcpy(g_tracks[w], g_tracks[i], AU_PATH_MAX);
        w++;
    }
    g_ntracks = w;
    au_set_tracks(g_tracks, g_ntracks);
    lg("pistas encontradas: %d", g_ntracks);
}

/* ------------------------------------------------------------ paginas */

enum { PG_SPK, PG_MUSIC, PG_MIX, PG_PORT, PG_COUNT };
static const char *k_pg_name[PG_COUNT] = { "Parlantes", "Música", "Mezcla", "Puerto" };

static int  g_page;
static int  g_fmt_view = AU_FMT_S16_8CH;   /* formato del puerto abierto (o el configurado) */
static int  g_sel[PG_COUNT];
static int  g_scroll[PG_COUNT];
static int  g_quit;
static char g_toast[160];
static Uint32 g_toast_until;

static void toast(const char *msg) {
    snprintf(g_toast, sizeof g_toast, "%s", msg);
    g_toast_until = SDL_GetTicks() + 3500;
}

/* filas de la pagina Mezcla */
enum { MX_MODE, MX_MASTER, MX_REAR, MX_GAIN0, MX_MAP0 = MX_GAIN0 + AU_NCH,
       MX_RESETMAP = MX_MAP0 + AU_NCH, MX_ROWS };
/* filas de la pagina Puerto */
enum { PT_FMT, PT_USER, PT_APPLY, PT_SAVE, PT_EXIT, PT_ROWS };

static int page_rows(int pg) {
    switch (pg) {
        case PG_SPK:   return AU_NCH;
        case PG_MUSIC: return g_ntracks;
        case PG_MIX:   return MX_ROWS;
        case PG_PORT:  return PT_ROWS;
    }
    return 0;
}

static int *active_map_rw(void) {
    return au_fmt_is_std(g_fmt_view) ? C.mapstd : C.map8;
}

static void on_button(int b) {
    int rows = page_rows(g_page);
    int *sel = &g_sel[g_page];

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
            C.tone_phys = C.tone_phys == *sel ? -1 : *sel;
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
            au_play(*sel);
        } else if (b == B_CIRCLE) au_stop();
        else if (b == B_SQUARE) { scan_tracks(); *sel = 0; g_scroll[PG_MUSIC] = 0; toast("Lista de música actualizada"); }
        else if (b == B_L2) au_next(-1);
        else if (b == B_R2) au_next(+1);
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
            toast(cfg_save() == 0 ? "Configuración guardada en " CFG_PATH : "No se pudo guardar la configuración");
        } else if (r == PT_EXIT && b == B_CROSS) {
            g_quit = 1;
        }
    }
}

/* ------------------------------------------------------------- dibujo */

#define LINE 34
#define BODY 3
#define SMALL 2
#define LIST_Y 236
#define LIST_ROWS 16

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
    if (nch == 2)
        text(40, y + 6, SMALL, C_YELLOW, "El puerto está en estéreo: solo existen 0 y 1. Cambialo en la página Puerto.");
}

static void draw_page_music(const au_status_t *st) {
    char pos[16], len[16];
    fmt_time(pos, sizeof pos, st->pos_s);
    fmt_time(len, sizeof len, st->len_s);
    if (st->playing)
        textf(40, LIST_Y - 6, SMALL, C_GREEN, "Sonando: %.55s  ·  %s  ·  %s / %s", st->src, st->info, pos,
              st->len_s > 0 ? len : "--:--");
    else
        text(40, LIST_Y - 6, SMALL, C_DIM, "Nada sonando.");
    if (C.tone_phys >= 0 || C.tone_auto)
        text(40, LIST_Y + 18, SMALL, C_YELLOW, "(la prueba de parlantes está pausando la música: círculo en Parlantes)");

    if (!g_ntracks) {
        int y = LIST_Y + 40;
        text(56, y, BODY, C_TEXT, "No encontré archivos de música (WAV, MP3 o FLAC)."); y += LINE * 2;
        text(56, y, SMALL, C_DIM, "Ponelos en una de estas carpetas y tocá cuadrado:"); y += LINE;
        text(76, y, SMALL, C_TEXT, "USB: /surround, /music o /musica"); y += LINE;
        text(76, y, SMALL, C_TEXT, DATA_DIR "/music"); y += LINE;
        text(76, y, SMALL, C_TEXT, "la carpeta de la app: music/"); y += LINE * 2;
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
            case PT_EXIT:  text(56, y, BODY, col, "[ Salir de la app ]"); break;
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
    textf(56, y, SMALL, C_DIM, "Último sceAudioOutOutput -> %#x   ·   log: " LOG_PATH, (unsigned)st->last_out_rc);
    y += 40;
    text(56, y, SMALL, C_DIM, "Si no se oye nada: probá primero S16 estéreo con el tono. Si eso suena,");
    y += 26;
    text(56, y, SMALL, C_DIM, "el proceso puede sacar audio y el problema es solo el formato de 8 canales.");
}

static void draw_footer(void) {
    const char *h = "";
    switch (g_page) {
        case PG_SPK:   h = "X: tono en el canal elegido   Cuadrado: recorrer todos   Círculo: parar"; break;
        case PG_MUSIC: h = "X: reproducir   Círculo: parar   Cuadrado: buscar de nuevo   L2/R2: pista anterior/siguiente"; break;
        case PG_MIX:   h = "Izq/Der: cambiar valor   X: silenciar canal / restablecer mapa"; break;
        case PG_PORT:  h = "Izq/Der: cambiar   X: ejecutar"; break;
    }
    text(40, 822, SMALL, C_DIM, h);
    if (g_toast[0] && SDL_GetTicks() < g_toast_until) {
        int w = utf8_len(g_toast) * 8 * SMALL + 40;
        rect(SCR_W - w - 40, 752, w, 44, C_ACCENT);
        text(SCR_W - w - 20, 766, SMALL, C_BG, g_toast);
    }
}

static void draw(void) {
    au_status_t st;
    au_get_status(&st);
    g_fmt_view = st.port >= 0 && st.fmt_open ? st.fmt_open : C.fmt;

    SDL_SetRenderDrawColor(g_ren, C_BG.r, C_BG.g, C_BG.b, 255);
    SDL_RenderClear(g_ren);
    draw_header(&st);
    switch (g_page) {
        case PG_SPK:   draw_page_spk(&st); break;
        case PG_MUSIC: draw_page_music(&st); break;
        case PG_MIX:   draw_page_mix(&st); break;
        case PG_PORT:  draw_page_port(&st); break;
    }
    draw_footer();
    draw_meters(&st);
    SDL_RenderPresent(g_ren);
}

/* ---------------------------------------------------------------- main */

/* Sin pantalla igual sirve: recorre los canales con tono durante un minuto. */
static void headless_test(void) {
    lg("sin video: hago el recorrido automatico de canales durante 60 s");
    if (au_start(&C) != 0) return;
    C.tone_auto = 1;
    C.signal = SIG_TONE_440;
    au_set_cfg(&C);
    for (int i = 0; i < 60; i++) sleep(1);
}

/* Salida como la de SDL_ps5_main.c: volver al menu de la consola. */
static int app_exit(int code) {
    lg("saliendo (%d)", code);
    au_shutdown();
    sceSystemServiceLoadExec("exit", 0);
    return code;
}

int main(int argc, char *argv[]) {
    (void)argc; (void)argv;

    /* Lo primero que hace SDL_ps5_main.c. SDL_ps5video.c tambien lo llama al
     * iniciar el video; aca cubre el caso sin video. */
    sceSystemServiceHideSplashScreen();

    mkdir(DATA_DIR, 0777);
    mkdir(DATA_DIR "/music", 0777);
    lg_open(LOG_PATH);
    lg("==== Surround Test " APP_VERSION " (" __DATE__ " " __TIME__ ") pid %d ====", (int)getpid());

    /* El user service antes que nada, con NULL como hacen websrv (sys.c),
     * SDL-PS5 (SDL_ps5joystick.c, que acepta 0x80960003 = ya inicializado),
     * Nativehbl (bootstrap.c) y el sample audio-wav de OpenOrbis. */
    int urc = sceUserServiceInitialize(NULL);
    lg("sceUserServiceInitialize -> %#x", (unsigned)urc);

    g_tracks = calloc(AU_MAX_TRACKS, AU_PATH_MAX);
    if (!g_tracks) { lg("sin memoria para la lista de pistas"); return app_exit(1); }

    cfg_load();
    scan_tracks();

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_EVENTS) != 0) {
        lg("SDL_Init: %s", SDL_GetError());
        headless_test();
        return app_exit(1);
    }
    g_win = SDL_CreateWindow("Surround Test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                             SCR_W, SCR_H, SDL_WINDOW_FULLSCREEN);
    if (g_win) g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_SOFTWARE);
    if (!g_win || !g_ren || font_build() != 0) {
        lg("video: %s", SDL_GetError());
        headless_test();
        SDL_Quit();
        return app_exit(1);
    }
    SDL_RenderSetLogicalSize(g_ren, SCR_W, SCR_H);
    lg("video ok, joysticks: %d", SDL_NumJoysticks());
    for (int i = 0; i < SDL_NumJoysticks(); i++) SDL_JoystickOpen(i);

    /* El puerto de audio se abre recien ahora, con la ventana creada y el
     * splash oculto: el mismo orden que Nativehbl (video y despues audio). */
    if (au_start(&C) != 0) lg("no arranco el hilo de audio");

    int held = -1;
    Uint32 held_since = 0, last_rep = 0;

    while (!g_quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
                case SDL_QUIT:
                    g_quit = 1;
                    break;
                case SDL_JOYDEVICEADDED:
                    SDL_JoystickOpen(e.jdevice.which);
                    lg("mando conectado (%d)", e.jdevice.which);
                    break;
                case SDL_JOYDEVICEREMOVED:
                    held = -1;            /* que no quede repitiendo una direccion */
                    lg("mando desconectado");
                    break;
                case SDL_JOYBUTTONDOWN:
                    if (e.jbutton.button < B_MAX) {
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
        draw();
        SDL_Delay(16);
    }

    au_shutdown();
    SDL_DestroyTexture(g_font);
    SDL_DestroyRenderer(g_ren);
    SDL_DestroyWindow(g_win);
    SDL_Quit();
    return app_exit(0);
}
