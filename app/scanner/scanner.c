/* Surround Test - escaner de musica (music-scan.elf).
 *
 * La app corre en un sandbox que no deja listar carpetas (EPERM), pero si
 * abrir archivos por su ruta. Este payload corre fuera del sandbox: la app se
 * lo manda al cargador de payloads (127.0.0.1:9021), igual que ProsperoStore
 * manda store-worker.elf y la plantilla su self-updater.elf. Tambien se puede
 * cargar a mano con PLDMGR: la app ve el resultado igual.
 *
 * Lee   /data/surround-test/carpetas.txt         carpetas a recorrer, una por linea
 *       /data/surround-test/escaneo-pedido.txt   numero de pedido de la app (opcional)
 * Deja  /data/surround-test/biblioteca.txt       las pistas, una ruta por linea
 *       /data/surround-test/disponibles.txt      USB y discos conectados y sus carpetas
 *
 * No escribe nada en la salida estandar: con el cargador de ps5-payload-dev
 * es el socket de la app, que ya se cerro.
 */
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#include "walk.h"

#define DIR_DATA   "/data/surround-test"
#define MAX_TRACKS 2000
#define MAX_ROOTS  64

int sceKernelSendNotificationRequest(int device, void *request, size_t size, int blocking);

static void notify(const char *fmt, ...) {
    static struct { uint8_t reserved[45]; char message[3075]; } req;
    memset(&req, 0, sizeof req);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(req.message, sizeof req.message, fmt, ap);
    va_end(ap);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

/* Las carpetas por defecto, si la app todavia no escribio carpetas.txt. */
static const char *const k_default_roots[] = {
    DIR_DATA "/music", "/mnt/usb0", "/mnt/usb1",
};

static char g_roots[MAX_ROOTS][WALK_PATH];
static int  g_nroots;

static void add_root(const char *p) {
    if (g_nroots >= MAX_ROOTS || p[0] != '/') return;
    for (int i = 0; i < g_nroots; i++) if (!strcmp(g_roots[i], p)) return;
    snprintf(g_roots[g_nroots++], WALK_PATH, "%s", p);
}

static void read_roots(void) {
    FILE *f = fopen(DIR_DATA "/carpetas.txt", "r");
    if (!f) {
        for (size_t i = 0; i < sizeof k_default_roots / sizeof k_default_roots[0]; i++)
            add_root(k_default_roots[i]);
        return;
    }
    char line[WALK_PATH];
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' ' || line[n - 1] == '/'))
            line[--n] = 0;
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p && *p != '#') add_root(p);
    }
    fclose(f);
}

/* El archivo se arma en .tmp y se renombra: la app nunca lee uno a medias.
 * Permisos 0666: lo crea root y lo tiene que poder leer la app. */
static FILE *open_tmp(const char *tmp) {
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return NULL;
    fchmod(fd, 0666);
    FILE *f = fdopen(fd, "w");
    if (!f) close(fd);
    return f;
}

static int finish(FILE *f, const char *tmp, const char *path) {
    int bad = ferror(f);
    if (fclose(f) != 0) bad = 1;
    if (bad) { unlink(tmp); return -1; }
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    chmod(path, 0666);
    return 0;
}

typedef struct { FILE *f; int n; } out_t;

static void on_track(void *ctx, const char *path) {
    out_t *o = ctx;
    if (o->n >= MAX_TRACKS) return;
    if (strchr(path, '\n') || strchr(path, '\r')) return;
    fprintf(o->f, "%s\n", path);
    o->n++;
}

static void on_dir(void *ctx, const char *path) {
    fprintf((FILE *)ctx, "%s\n", path);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    mkdir(DIR_DATA, 0777);

    long pedido = 0;
    FILE *pf = fopen(DIR_DATA "/escaneo-pedido.txt", "r");
    if (pf) {
        char b[32] = "";
        if (fgets(b, sizeof b, pf)) pedido = strtol(b, NULL, 10);
        fclose(pf);
    }
    read_roots();

    /* 1. Las unidades conectadas, para elegir carpetas desde la app. */
    FILE *av = open_tmp(DIR_DATA "/disponibles.tmp");
    if (av) {
        fprintf(av, "#surround-test-disponibles 1\n");
        walk_available(on_dir, av);
        finish(av, DIR_DATA "/disponibles.tmp", DIR_DATA "/disponibles.txt");
    }

    /* 2. Las pistas. Un resumen por carpeta en lineas que empiezan con #. */
    FILE *f = open_tmp(DIR_DATA "/biblioteca.tmp");
    if (!f) {
        notify("Surround Test: el escaner no pudo escribir en " DIR_DATA " (%d)", errno);
        return 1;
    }
    out_t o = { f, 0 };
    walk_t w = { on_track, &o, 0, 0, 0, 0, time(NULL) };
    fprintf(f, "#surround-test-biblioteca 1\n#pedido %ld\n", pedido);
    for (int i = 0; i < g_nroots; i++) {
        int before = o.n;
        int r = walk_root(&w, g_roots[i]);
        fprintf(f, "#carpeta %d %s\n", r < 0 ? -1 : o.n - before, g_roots[i]);
    }
    fprintf(f, "#fin %d %d %d %d\n", o.n, w.dirs, w.unreadable, w.cut);
    if (finish(f, DIR_DATA "/biblioteca.tmp", DIR_DATA "/biblioteca.txt") != 0) {
        notify("Surround Test: el escaner no pudo guardar la lista");
        return 1;
    }
    notify("Surround Test: %d canciones en %d carpetas%s", o.n, w.dirs,
           w.cut ? " (busqueda cortada por tiempo)" : "");
    return 0;
}
