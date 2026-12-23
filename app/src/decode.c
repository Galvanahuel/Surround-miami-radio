/* Surround Test - decodificacion y resampleo. Ver decode.h. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Sin SIMD: dr_mp3.h:59 y dr_flac.h:101 documentan estas macros. El codigo
 * escalar es de sobra rapido para un solo stream y evita depender de los
 * intrinsics del compilador del SDK. */
#define DR_MP3_NO_SIMD
#define DR_FLAC_NO_SIMD
/* assert() de la libc del SDK llama a __assert, que la libc del sistema no
 * exporta (exporta _Assert): en una app nativa no enlazaria. dr_libs deja
 * reemplazar su macro; los asserts quedan desactivados, como con NDEBUG. */
#define DRWAV_ASSERT(expression)  ((void)0)
#define DRMP3_ASSERT(expression)  ((void)0)
#define DRFLAC_ASSERT(expression) ((void)0)

#define DR_WAV_IMPLEMENTATION
#include "../third_party/dr_wav.h"
#define DR_MP3_IMPLEMENTATION
#include "../third_party/dr_mp3.h"
#define DR_FLAC_IMPLEMENTATION
#include "../third_party/dr_flac.h"

#include "decode.h"
#include "audio.h"

enum { K_WAV, K_MP3, K_FLAC };

#define CHUNK 1024u     /* frames decodificados por lectura */

struct dec {
    int       kind;
    drwav    *wav;
    drmp3    *mp3;
    drflac   *flac;
    int       ch;
    unsigned  rate;
    uint64_t  total;

    float     chunk[CHUNK * DEC_MAX_CH];
    unsigned  chunk_n, chunk_pos;
    int       eof;

    /* resampleo lineal entre 'prev' y 'next' */
    double    step;      /* rate / 48000 */
    double    frac;
    float     prev[DEC_MAX_CH], next[DEC_MAX_CH];
    int       primed;
    uint64_t  out_frames;
};

int dec_is_supported(const char *name) {
    size_t n = strlen(name);
    if (n >= 4 && !strcasecmp(name + n - 4, ".wav"))  return 1;
    if (n >= 4 && !strcasecmp(name + n - 4, ".mp3"))  return 1;
    if (n >= 5 && !strcasecmp(name + n - 5, ".flac")) return 1;
    return 0;
}

static unsigned raw_read(dec_t *d, float *dst, unsigned frames) {
    switch (d->kind) {
        case K_WAV:  return (unsigned)drwav_read_pcm_frames_f32(d->wav, frames, dst);
        case K_MP3:  return (unsigned)drmp3_read_pcm_frames_f32(d->mp3, frames, dst);
        case K_FLAC: return (unsigned)drflac_read_pcm_frames_f32(d->flac, frames, dst);
    }
    return 0;
}

/* Un frame de la frecuencia original. Devuelve 0 al final. */
static int fetch(dec_t *d, float *f) {
    if (d->chunk_pos >= d->chunk_n) {
        if (d->eof) return 0;
        d->chunk_n = raw_read(d, d->chunk, CHUNK);
        d->chunk_pos = 0;
        if (d->chunk_n < CHUNK) d->eof = 1;
        if (d->chunk_n == 0) return 0;
    }
    memcpy(f, d->chunk + (size_t)d->chunk_pos * d->ch, sizeof(float) * (size_t)d->ch);
    d->chunk_pos++;
    return 1;
}

dec_t *dec_open(const char *path, char *err, int errlen) {
    dec_t *d = calloc(1, sizeof *d);
    if (!d) { snprintf(err, errlen, "sin memoria"); return NULL; }

    size_t n = strlen(path);
    if (n >= 4 && !strcasecmp(path + n - 4, ".wav")) {
        d->kind = K_WAV;
        d->wav = malloc(sizeof *d->wav);
        if (!d->wav || !drwav_init_file(d->wav, path, NULL)) {
            free(d->wav); d->wav = NULL;
            snprintf(err, errlen, "WAV no valido o formato no soportado");
            goto fail;
        }
        d->ch = d->wav->channels;
        d->rate = d->wav->sampleRate;
        d->total = d->wav->totalPCMFrameCount;
    } else if (n >= 4 && !strcasecmp(path + n - 4, ".mp3")) {
        d->kind = K_MP3;
        d->mp3 = malloc(sizeof *d->mp3);
        if (!d->mp3 || !drmp3_init_file(d->mp3, path, NULL)) {
            free(d->mp3); d->mp3 = NULL;
            snprintf(err, errlen, "MP3 no valido");
            goto fail;
        }
        d->ch = (int)d->mp3->channels;
        d->rate = d->mp3->sampleRate;
        d->total = 0;   /* drmp3_get_pcm_frame_count decodifica todo: no vale la pena */
    } else if (n >= 5 && !strcasecmp(path + n - 5, ".flac")) {
        d->kind = K_FLAC;
        d->flac = drflac_open_file(path, NULL);
        if (!d->flac) { snprintf(err, errlen, "FLAC no valido"); goto fail; }
        d->ch = d->flac->channels;
        d->rate = d->flac->sampleRate;
        d->total = d->flac->totalPCMFrameCount;
    } else {
        snprintf(err, errlen, "extension no soportada");
        goto fail;
    }

    if (d->ch < 1 || d->ch > DEC_MAX_CH) {
        snprintf(err, errlen, "%d canales: soportados 1 a %d", d->ch, DEC_MAX_CH);
        goto fail;
    }
    if (d->rate < 8000 || d->rate > 192000) {
        snprintf(err, errlen, "frecuencia %u Hz fuera de rango", d->rate);
        goto fail;
    }
    d->step = (double)d->rate / (double)AU_RATE;
    return d;

fail:
    dec_close(d);
    return NULL;
}

void dec_close(dec_t *d) {
    if (!d) return;
    if (d->wav)  { drwav_uninit(d->wav); free(d->wav); }
    if (d->mp3)  { drmp3_uninit(d->mp3); free(d->mp3); }
    if (d->flac) drflac_close(d->flac);
    free(d);
}

unsigned dec_read48k(dec_t *d, float *out, unsigned frames) {
    int ch = d->ch;
    unsigned w = 0;

    /* A 48 kHz exactos no hace falta interpolar: copia directa. */
    if (d->rate == AU_RATE) {
        while (w < frames && fetch(d, out + (size_t)w * ch)) w++;
        d->out_frames += w;
        return w;
    }

    if (!d->primed) {
        if (!fetch(d, d->prev)) return 0;
        if (!fetch(d, d->next)) memcpy(d->next, d->prev, sizeof d->prev);
        d->frac = 0.0;
        d->primed = 1;
    }

    while (w < frames) {
        while (d->frac >= 1.0) {
            memcpy(d->prev, d->next, sizeof d->prev);
            if (!fetch(d, d->next)) { d->out_frames += w; return w; }
            d->frac -= 1.0;
        }
        float t = (float)d->frac;
        float *o = out + (size_t)w * ch;
        for (int c = 0; c < ch; c++) o[c] = d->prev[c] + (d->next[c] - d->prev[c]) * t;
        w++;
        d->frac += d->step;
    }
    d->out_frames += w;
    return w;
}

int         dec_channels(const dec_t *d)     { return d->ch; }
unsigned    dec_rate(const dec_t *d)         { return d->rate; }
uint64_t    dec_total_frames(const dec_t *d) { return d->total; }
uint64_t    dec_out_frames(const dec_t *d)   { return d->out_frames; }

const char *dec_kind(const dec_t *d) {
    switch (d->kind) {
        case K_WAV:  return "WAV";
        case K_MP3:  return "MP3";
        case K_FLAC: return "FLAC";
    }
    return "?";
}
