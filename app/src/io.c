/* Surround Test - archivos y transmisiones. Ver io.h. */

#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "io.h"

/* ------------------------------------------------------------- archivo */

typedef struct { io_t io; FILE *f; } file_io;

static size_t  f_read(io_t *io, void *p, size_t n)   { return fread(p, 1, n, ((file_io *)io)->f); }
static int     f_seek(io_t *io, int64_t off, int wh) { return fseeko(((file_io *)io)->f, (off_t)off, wh); }
static int64_t f_tell(io_t *io)                      { return (int64_t)ftello(((file_io *)io)->f); }
static void    f_close(io_t *io)                     { fclose(((file_io *)io)->f); free(io); }

io_t *io_open_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    file_io *x = calloc(1, sizeof *x);
    if (!x) { fclose(f); return NULL; }
    x->io = (io_t){ f_read, f_seek, f_tell, f_close, 0, 0, 0 };
    x->f = f;
    return &x->io;
}

/* --------------------------------------------------------- transmision */

#define HEAD (128u * 1024u)

typedef struct {
    io_t    io;
    int   (*rd)(void *, void *, size_t);
    void  (*cl)(void *);
    void   *ctx;
    unsigned char *head;        /* los primeros HEAD bytes */
    size_t  head_n;
    int64_t pos;                /* donde lee el decodificador */
    int64_t got;                /* bytes recibidos en total */
    int     end;
} live_io;

static size_t l_read(io_t *io, void *p, size_t n) {
    live_io *x = (live_io *)io;
    unsigned char *out = p;
    size_t w = 0;
    while (w < n) {
        if (x->pos < x->got) {                              /* releyendo el comienzo */
            size_t k = x->head_n - (size_t)x->pos;
            if (k > n - w) k = n - w;
            memcpy(out + w, x->head + x->pos, k);
            x->pos += (int64_t)k;
            w += k;
            continue;
        }
        if (x->end) break;
        const int r = x->rd(x->ctx, out + w, n - w);
        if (r <= 0) { x->end = 1; break; }
        if ((size_t)x->got == x->head_n && x->head_n < HEAD) {
            size_t k = HEAD - x->head_n < (size_t)r ? HEAD - x->head_n : (size_t)r;
            memcpy(x->head + x->head_n, out + w, k);
            x->head_n += k;
        }
        x->got += r;
        x->pos = x->got;
        w += (size_t)r;
    }
    return w;
}

static int l_seek(io_t *io, int64_t off, int wh) {
    live_io *x = (live_io *)io;
    if (wh == SEEK_END) return -1;
    if (wh == SEEK_CUR) off += x->pos;
    if (off < 0) return -1;
    if (off < x->pos) {                         /* atras: solo si todo sigue guardado */
        if ((size_t)x->got != x->head_n) return -1;
        x->pos = off;
        return 0;
    }
    unsigned char skip[2048];
    while (x->pos < off) {
        size_t k = off - x->pos < (int64_t)sizeof skip ? (size_t)(off - x->pos) : sizeof skip;
        if (l_read(io, skip, k) != k) return -1;
    }
    return 0;
}

static int64_t l_tell(io_t *io) { return ((live_io *)io)->pos; }

static void l_close(io_t *io) {
    live_io *x = (live_io *)io;
    if (x->cl) x->cl(x->ctx);
    free(x->head);
    free(x);
}

io_t *io_open_live(int (*rd)(void *, void *, size_t), void (*cl)(void *), void *ctx) {
    live_io *x = calloc(1, sizeof *x);
    if (x) x->head = malloc(HEAD);
    if (!x || !x->head) { free(x); return NULL; }
    x->io = (io_t){ l_read, l_seek, l_tell, l_close, 1, 1, 0 };
    x->rd = rd;
    x->cl = cl;
    x->ctx = ctx;
    return &x->io;
}
