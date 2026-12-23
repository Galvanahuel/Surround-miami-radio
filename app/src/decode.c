/* Surround Test - decodificacion y resampleo. Ver decode.h. */

#include <errno.h>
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

enum { K_WAV = 1, K_MP3, K_FLAC };   /* 0 = "no reconocido" en sniff() */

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

/* Formato segun el contenido, no la extension: un archivo puede llegar con
 * la extension cambiada (en la 0.3, "shadows.mp3" era un MP4/AAC: empieza
 * con "....ftypisom"). Las firmas son las de cada formato: RIFF/RF64 (WAV),
 * fLaC (FLAC), ID3 o sincronismo 0xFFE (MP3), ftyp en el byte 4 (MP4/M4A),
 * OggS (Ogg). Devuelve K_* o -1 si es un formato conocido pero no soportado
 * (con el mensaje en err), o 0 si no se reconoce. */
static int sniff(const char *path, char *err, int errlen) {
    unsigned char h[12] = { 0 };
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errlen, "no se puede abrir (errno %d)", errno); return -1; }
    size_t got = fread(h, 1, sizeof h, f);
    fclose(f);
    if (got < 4) { snprintf(err, errlen, "archivo vacio o muy corto"); return -1; }
    if (!memcmp(h, "RIFF", 4) || !memcmp(h, "RF64", 4) || !memcmp(h, "riff", 4)) return K_WAV;
    if (!memcmp(h, "fLaC", 4)) return K_FLAC;
    if (!memcmp(h, "ID3", 3) || (h[0] == 0xFF && (h[1] & 0xE0) == 0xE0)) return K_MP3;
    if (got >= 8 && !memcmp(h + 4, "ftyp", 4)) {
        snprintf(err, errlen, "es un M4A/MP4 (AAC), no un MP3/WAV/FLAC: convertilo a MP3 o FLAC");
        return -1;
    }
    if (!memcmp(h, "OggS", 4)) {
        snprintf(err, errlen, "es un OGG/Opus, no soportado: convertilo a MP3 o FLAC");
        return -1;
    }
    return 0;
}

static int kind_by_ext(const char *path) {
    size_t n = strlen(path);
    if (n >= 4 && !strcasecmp(path + n - 4, ".wav"))  return K_WAV;
    if (n >= 4 && !strcasecmp(path + n - 4, ".mp3"))  return K_MP3;
    if (n >= 5 && !strcasecmp(path + n - 5, ".flac")) return K_FLAC;
    return 0;
}

dec_t *dec_open(const char *path, char *err, int errlen) {
    int kind = sniff(path, err, errlen);
    if (kind < 0) return NULL;
    if (kind == 0) kind = kind_by_ext(path);    /* MP3 sin ID3 que no empieza en un frame */

    dec_t *d = calloc(1, sizeof *d);
    if (!d) { snprintf(err, errlen, "sin memoria"); return NULL; }

    if (kind == K_WAV) {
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
    } else if (kind == K_MP3) {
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
    } else if (kind == K_FLAC) {
        d->kind = K_FLAC;
        d->flac = drflac_open_file(path, NULL);
        if (!d->flac) { snprintf(err, errlen, "FLAC no valido"); goto fail; }
        d->ch = d->flac->channels;
        d->rate = d->flac->sampleRate;
        d->total = d->flac->totalPCMFrameCount;
    } else {
        snprintf(err, errlen, "formato no reconocido (se aceptan WAV, MP3 y FLAC)");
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
