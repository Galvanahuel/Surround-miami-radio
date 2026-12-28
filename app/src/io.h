/* Surround Test - de donde salen los bytes de un archivo de audio: del disco o
 * de la red (net/source.cpp). Los decodificadores (decode.c) solo ven esto. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>      /* SEEK_SET, SEEK_CUR, SEEK_END */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct io io_t;
struct io {
    size_t  (*read)(io_t *, void *, size_t);    /* espera; menos de lo pedido = final */
    int     (*seek)(io_t *, int64_t, int);      /* 0 = ok */
    int64_t (*tell)(io_t *);
    void    (*close)(io_t *);
    int     net;        /* 1 = por la red: leer en orden, sin ir hasta el final */
    int     live;       /* 1 = transmision: no tiene final ni se puede volver atras */
    int     failed;     /* 1 = el final fue un corte, no el final de verdad */
};

static inline size_t  io_read(io_t *io, void *p, size_t n)      { return io->read(io, p, n); }
static inline int     io_seek(io_t *io, int64_t off, int wh)    { return io->seek(io, off, wh); }
static inline int64_t io_tell(io_t *io)                         { return io->tell(io); }
static inline void    io_close(io_t *io)                        { if (io) io->close(io); }

io_t *io_open_file(const char *path);       /* NULL = no abre (errno) */

/* Una transmision: lee con 'read' (>0 bytes, 0 final, <0 error) y guarda el
 * comienzo, para poder mirar el formato y volver a cero antes de decodificar.
 * Hacia adelante se avanza leyendo. 'close' suelta ctx. */
io_t *io_open_live(int (*read)(void *ctx, void *p, size_t n), void (*close)(void *ctx), void *ctx);

#ifdef __cplusplus
}
#endif
