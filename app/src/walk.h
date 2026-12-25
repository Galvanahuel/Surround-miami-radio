/* Surround Test - recorrido de carpetas en busca de musica.
 *
 * Lo comparten el escaner (scanner/scanner.c, un payload que la app le manda al
 * cargador de payloads porque la app no puede listar carpetas) y la app
 * misma cuando la consola si la deja listar. Solo usa opendir/readdir/lstat.
 *
 * Reglas:
 *  - entra en subcarpetas hasta WALK_MAX_DEPTH niveles;
 *  - no sigue enlaces simbolicos (no hay ciclos);
 *  - saltea carpetas ocultas y las de sistema;
 *  - de las carpetas de juegos o apps (PPSA01234, CUSA01234) mira solo la musica
 *    suelta y una carpeta music adentro: un USB con juegos tiene cientos de miles
 *    de archivos que no son musica, pero PPSA99515/music es la de esta app;
 *  - para a los WALK_MAX_DIRS carpetas o a los WALK_MAX_SECONDS segundos.
 */
#pragma once

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "formats.h"

#define WALK_PATH        512
#define WALK_MAX_DEPTH   12
#define WALK_MAX_DIRS    30000
#define WALK_MAX_SECONDS 25

/* Carpetas que nunca tienen musica y pueden tener muchisimos archivos. */
static inline int walk_skip_dir(const char *name) {
    if (name[0] == '.' || name[0] == '$') return 1;      /* ocultas, $RECYCLE.BIN */
    if (!strcasecmp(name, "System Volume Information")) return 1;
    if (!strcasecmp(name, "sce_sys") || !strcasecmp(name, "sce_module")) return 1;
    return 0;
}

/* Carpeta de un juego o app: PPSA01234, CUSA01234-app...: cuatro letras y cinco digitos. */
static inline int walk_is_game(const char *name) {
    if (strlen(name) >= 9) {
        int ok = 1;
        for (int i = 0; i < 4 && ok; i++) ok = (name[i] >= 'A' && name[i] <= 'Z');
        for (int i = 4; i < 9 && ok; i++) ok = (name[i] >= '0' && name[i] <= '9');
        if (ok && (name[9] == 0 || name[9] == '-' || name[9] == '_' || name[9] == ' ')) return 1;
    }
    return 0;
}

/* Nombres comunes de la carpeta de musica dentro de la de una app. */
static inline int walk_is_music_dir(const char *name) {
    static const char *const k[] = { "music", "musica", "música", "songs", "canciones", "audio" };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) if (!strcasecmp(name, k[i])) return 1;
    return 0;
}

typedef struct {
    void (*on_track)(void *ctx, const char *path);
    void *ctx;
    int tracks, dirs, unreadable, cut;    /* cut: se corto por un limite */
    time_t t0;
    /* para el registro (opcional): cada carpeta vista o salteada */
    void (*on_note)(void *ctx, const char *what, const char *path, int music, int other, const char *example);
} walk_t;

static inline int walk_limit(walk_t *w) {
    if (w->dirs >= WALK_MAX_DIRS) return 1;
    if (time(NULL) - w->t0 > WALK_MAX_SECONDS) return 1;
    return 0;
}

/* 1 = carpeta, 0 = archivo comun, -1 = otra cosa (enlace, dispositivo). */
static inline int walk_kind(const char *path, const struct dirent *e) {
#ifdef DT_DIR
    if (e->d_type == DT_DIR) return 1;
    if (e->d_type == DT_REG) return 0;
    if (e->d_type != DT_UNKNOWN) return -1;
#else
    (void)e;
#endif
    struct stat st;
    if (lstat(path, &st) != 0) return -1;
    if (S_ISDIR(st.st_mode)) return 1;
    if (S_ISREG(st.st_mode)) return 0;
    return -1;
}

static inline void walk_note(walk_t *w, const char *what, const char *path, int music, int other, const char *ex) {
    if (w->on_note) w->on_note(w->ctx, what, path, music, other, ex);
}

/* game: la carpeta es de un juego (solo musica suelta y su carpeta music) */
static inline void walk_dir_ex(walk_t *w, const char *dir, int depth, int game) {
    if (w->cut || walk_limit(w)) { w->cut = 1; return; }
    DIR *d = opendir(dir);
    if (!d) { w->unreadable++; walk_note(w, "no se pudo abrir", dir, 0, 0, ""); return; }
    w->dirs++;
    struct dirent *e;
    char path[WALK_PATH], ex[80] = "";
    int music = 0, other = 0;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        int n = snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (n <= 0 || n >= (int)sizeof path) continue;    /* ruta demasiado larga */
        int k = walk_kind(path, e);
        if (k == 0 && e->d_name[0] != '.' && fmt_is_music(e->d_name)) {
            w->tracks++, music++;
            w->on_track(w->ctx, path);
        } else if (k == 1) {
            if (depth >= WALK_MAX_DEPTH || walk_skip_dir(e->d_name) || (game && !walk_is_music_dir(e->d_name))) {
                if (!game) walk_note(w, "salteada", path, 0, 0, "");
                continue;
            }
            walk_dir_ex(w, path, depth + 1, walk_is_game(e->d_name));
            if (w->cut) break;
        } else {
            if (!other++) snprintf(ex, sizeof ex, "%s", e->d_name);
        }
    }
    closedir(d);
    walk_note(w, game ? "de un juego" : "vista", dir, music, other, ex);
}

/* Recorre una carpeta (sin la barra final) y todo lo que tiene adentro.
 * Devuelve las pistas encontradas, o -1 si la carpeta no se pudo abrir. */
static inline int walk_root(walk_t *w, const char *root) {
    char dir[WALK_PATH];
    snprintf(dir, sizeof dir, "%s", root);
    size_t n = strlen(dir);
    while (n > 1 && dir[n - 1] == '/') dir[--n] = 0;
    int before = w->tracks, dirs = w->dirs;
    walk_dir_ex(w, dir, 0, 0);
    if (w->dirs == dirs && !w->cut) return -1;      /* no se pudo abrir la raiz */
    return w->tracks - before;
}

/* Las unidades que se pueden elegir en la app: cada USB y disco extendido
 * conectado, y sus carpetas de primer nivel. on_dir recibe cada ruta. */
static const char *const k_walk_roots[] = {
    "/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3",
    "/mnt/usb4", "/mnt/usb5", "/mnt/usb6", "/mnt/usb7",
    "/mnt/ext0", "/mnt/ext1",
};

static inline int walk_available(void (*on_dir)(void *ctx, const char *path), void *ctx) {
    int n = 0;
    for (size_t r = 0; r < sizeof k_walk_roots / sizeof k_walk_roots[0]; r++) {
        DIR *d = opendir(k_walk_roots[r]);
        if (!d) continue;
        on_dir(ctx, k_walk_roots[r]);
        n++;
        struct dirent *e;
        char path[WALK_PATH];
        int sub = 0;
        while ((e = readdir(d)) && sub < 64) {
            if (walk_skip_dir(e->d_name) || walk_is_game(e->d_name)) continue;
            snprintf(path, sizeof path, "%s/%s", k_walk_roots[r], e->d_name);
            if (walk_kind(path, e) != 1) continue;
            on_dir(ctx, path);
            n++;
            sub++;
        }
        closedir(d);
    }
    return n;
}
