/* Surround Test - decodificacion y resampleo. WAV, AIFF, MP3 y FLAC con
 * dr_libs; AAC (M4A y ADTS) con faad2; Vorbis y Opus (Ogg y WebM) con las de Xiph. Resampleo
 * lineal a 48 kHz (sceAudioOut solo se usa a 48000 en todo el codigo de
 * referencia: SDL_ps5audio.c fuerza spec.freq = 48000). */
#pragma once

#include <stdint.h>

#include "io.h"

#define DEC_MAX_CH 8

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dec dec_t;

dec_t   *dec_open(const char *path, char *err, int errlen);
/* Lo mismo desde cualquier io_t (la red). Se queda con el io, aunque falle. */
dec_t   *dec_open_io(io_t *io, const char *name, char *err, int errlen);
void     dec_close(dec_t *d);

/* Escribe hasta 'frames' frames intercalados de dec_channels(d) canales, ya a
 * 48 kHz. Devuelve los frames escritos; menos de 'frames' = fin del archivo. */
unsigned dec_read48k(dec_t *d, float *out, unsigned frames);

int         dec_channels(const dec_t *d);
unsigned    dec_rate(const dec_t *d);
const char *dec_kind(const dec_t *d);
uint64_t    dec_total_frames(const dec_t *d);   /* en la frecuencia original; 0 = desconocido */
uint64_t    dec_out_frames(const dec_t *d);     /* frames de 48 kHz entregados */

int dec_is_supported(const char *name);         /* por extension */

#ifdef __cplusplus
}
#endif
