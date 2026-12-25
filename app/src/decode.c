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

/* AAC, Ogg Vorbis y Opus: las librerias estaticas de pacbrew, el mismo paquete
 * del que sale la SDL2 (tools/build_native.sh). */
#include <neaacdec.h>
#include <ogg/ogg.h>
#include <opus/opus_multistream.h>
#include <vorbis/vorbisfile.h>

#include "decode.h"
#include "audio.h"
#include "formats.h"
#include "mp4.h"

enum { K_WAV = 1, K_MP3, K_FLAC, K_M4A, K_ADTS, K_VORBIS, K_OPUS };   /* 0 = "no reconocido" en sniff() */

#define CHUNK 1024u     /* frames decodificados por lectura */
#define PEND  5760u     /* frames de un paquete: 120 ms de Opus, el mas largo de todos */
#define AAC_IN 8192u    /* un paquete AAC nunca pasa de 8191 bytes (13 bits en ADTS) */

struct dec {
    int       kind;
    drwav    *wav;
    drmp3    *mp3;
    drflac   *flac;

    /* AAC (M4A o ADTS), Vorbis y Opus entregan paquetes de largo variable:
     * cada uno se deja en pend[], ya con los canales en orden WAVE. */
    FILE            *f;
    mp4_t            mp4;
    uint32_t         mp4_i;
    NeAACDecHandle   aac;
    OggVorbis_File  *vf;
    ogg_sync_state   oy;
    ogg_stream_state os;
    int              ogg_on;          /* oy y os inicializados */
    OpusMSDecoder   *opus;
    unsigned         opus_skip;       /* frames de arranque que se descartan */
    uint64_t         opus_left;       /* frames hasta el final, si se conoce */
    int              bad;             /* paquetes malos seguidos */
    float            pend[PEND * DEC_MAX_CH];
    unsigned         pend_n, pend_pos;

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

int dec_is_supported(const char *name) { return fmt_is_music(name); }

/* ------------------------------------------------ paquetes: AAC, Vorbis, Opus */

/* Orden de canales de Vorbis (y de Opus) -> orden WAVE, por cantidad de canales. */
static const unsigned char k_vorbis_order[DEC_MAX_CH + 1][DEC_MAX_CH] = {
    [1] = { 0 }, [2] = { 0, 1 }, [3] = { 0, 2, 1 }, [4] = { 0, 1, 2, 3 },
    [5] = { 0, 2, 1, 3, 4 }, [6] = { 0, 2, 1, 5, 3, 4 },
    [7] = { 0, 2, 1, 6, 5, 3, 4 }, [8] = { 0, 2, 1, 7, 5, 6, 3, 4 },
};

/* Deja 'n' frames en pend[]. order[k] = canal de origen del canal WAVE k. Si a
 * mitad del archivo cambia la cantidad de canales, se adapta a la del principio. */
static void pend_put(dec_t *d, const float *src, unsigned n, int ch, const unsigned char *order) {
    if (n > PEND) n = PEND;
    if (d->ch == 0) d->ch = ch;
    for (unsigned i = 0; i < n; i++, src += ch)
        for (int k = 0; k < d->ch; k++)
            d->pend[i * (unsigned)d->ch + (unsigned)k] =
                ch == 1 ? (k < 2 ? src[0] : 0.0f) : k < ch ? src[order[k]] : 0.0f;
    d->pend_n = n;
    d->pend_pos = 0;
}

/* Un paquete AAC en buf. Devuelve los bytes, 0 al final. */
static unsigned aac_packet(dec_t *d, unsigned char *buf) {
    if (d->kind == K_M4A) {
        if (d->mp4_i >= d->mp4.n) return 0;
        const mp4_sample *s = &d->mp4.s[d->mp4_i++];
        if (s->size == 0 || s->size > AAC_IN) return 1;       /* roto: que falle el decodificador */
        if (fseeko(d->f, (off_t)s->off, SEEK_SET) != 0) return 0;
        return fread(buf, 1, s->size, d->f) == s->size ? s->size : 0;
    }
    /* ADTS: cabecera de 7 bytes con el largo; si se pierde el sincronismo, buscarlo */
    if (fread(buf, 1, 7, d->f) != 7) return 0;
    for (;;) {
        const unsigned len = (unsigned)(buf[3] & 3) << 11 | (unsigned)buf[4] << 3 | buf[5] >> 5;
        if (buf[0] == 0xFF && (buf[1] & 0xF6) == 0xF0 && len > 7 && len <= AAC_IN)
            return fread(buf + 7, 1, len - 7, d->f) == len - 7 ? len : 0;
        memmove(buf, buf + 1, 6);
        int c = fgetc(d->f);
        if (c == EOF) return 0;
        buf[6] = (unsigned char)c;
    }
}

static int aac_next(dec_t *d) {
    unsigned char in[AAC_IN];
    for (;;) {
        unsigned n = aac_packet(d, in);
        if (n == 0) return 0;
        NeAACDecFrameInfo fi;
        memset(&fi, 0, sizeof fi);
        const float *pcm = NeAACDecDecode(d->aac, &fi, in, n);
        if (fi.error) {
            if (++d->bad > 100) return 0;
            continue;
        }
        d->bad = 0;
        const int ch = fi.channels;
        if (!pcm || fi.samples == 0 || ch < 1 || ch > DEC_MAX_CH) continue;  /* el primero sale vacio */
        /* faad entrega C,L,R,Ls,Rs,LFE: ordenar por la posicion que informa */
        static const unsigned char rank[] = {
            [FRONT_CHANNEL_LEFT] = 1, [FRONT_CHANNEL_RIGHT] = 2, [FRONT_CHANNEL_CENTER] = 3,
            [LFE_CHANNEL] = 4, [BACK_CHANNEL_LEFT] = 5, [BACK_CHANNEL_RIGHT] = 6,
            [BACK_CHANNEL_CENTER] = 7, [SIDE_CHANNEL_LEFT] = 8, [SIDE_CHANNEL_RIGHT] = 9,
        };
        unsigned char order[DEC_MAX_CH], key[DEC_MAX_CH];
        for (int k = 0; k < ch; k++) {
            const unsigned char p = fi.channel_position[k];
            const unsigned char r = p < sizeof rank && rank[p] ? rank[p] : 10;
            int j = k;
            for (; j > 0 && key[j - 1] > r; j--) key[j] = key[j - 1], order[j] = order[j - 1];
            key[j] = r, order[j] = (unsigned char)k;
        }
        if (d->rate == 0) d->rate = (unsigned)fi.samplerate;
        pend_put(d, pcm, (unsigned)fi.samples / (unsigned)ch, ch, order);
        return 1;
    }
}

static int vorbis_next(dec_t *d) {
    for (;;) {
        float **pcm;
        int sec = 0;
        long n = ov_read_float(d->vf, &pcm, 1024, &sec);
        if (n == 0) return 0;
        if (n < 0) {                                /* un hueco en el archivo: seguir */
            if (++d->bad > 100) return 0;
            continue;
        }
        d->bad = 0;
        const int ch = ov_info(d->vf, sec)->channels;
        if (ch < 1 || ch > DEC_MAX_CH) return 0;
        float tmp[1024 * DEC_MAX_CH];
        for (long i = 0; i < n; i++) for (int k = 0; k < ch; k++) tmp[i * ch + k] = pcm[k][i];
        pend_put(d, tmp, (unsigned)n, ch, k_vorbis_order[ch]);
        return 1;
    }
}

/* El siguiente paquete Ogg de la pista. 0 = fin del archivo. */
static int ogg_next(dec_t *d, ogg_packet *op) {
    for (;;) {
        int r = ogg_stream_packetout(&d->os, op);
        if (r == 1) return 1;
        if (r < 0) continue;                                    /* hueco */
        ogg_page og;
        while ((r = ogg_sync_pageout(&d->oy, &og)) != 1) {
            if (r < 0) continue;
            char *b = ogg_sync_buffer(&d->oy, 8192);
            size_t got = b ? fread(b, 1, 8192, d->f) : 0;
            if (got == 0) return 0;
            ogg_sync_wrote(&d->oy, (long)got);
        }
        if (!d->ogg_on) { ogg_stream_init(&d->os, ogg_page_serialno(&og)); d->ogg_on = 1; }
        ogg_stream_pagein(&d->os, &og);        /* ignora las paginas de otras pistas */
    }
}

static int opus_next(dec_t *d) {
    ogg_packet op;
    while (d->opus_left > 0 && ogg_next(d, &op)) {
        int n = opus_multistream_decode_float(d->opus, op.packet, (opus_int32)op.bytes, d->pend, (int)PEND, 0);
        if (n < 0) {
            if (++d->bad > 100) return 0;
            continue;
        }
        d->bad = 0;
        const unsigned skip = d->opus_skip < (unsigned)n ? d->opus_skip : (unsigned)n;
        d->opus_skip -= skip;
        n -= (int)skip;
        if (n == 0) continue;
        if ((uint64_t)n > d->opus_left) n = (int)d->opus_left;
        d->opus_left -= (uint64_t)n;
        const unsigned char *o = k_vorbis_order[d->ch];
        for (int i = 0; i < n; i++) {                  /* mismo orden de canales que Vorbis */
            float t[DEC_MAX_CH];
            memcpy(t, d->pend + ((unsigned)i + skip) * (unsigned)d->ch, sizeof(float) * (size_t)d->ch);
            for (int k = 0; k < d->ch; k++) d->pend[i * d->ch + k] = t[o[k]];
        }
        d->pend_n = (unsigned)n;
        d->pend_pos = 0;
        return 1;
    }
    return 0;
}

static unsigned pend_read(dec_t *d, float *dst, unsigned frames, int (*next)(dec_t *)) {
    unsigned w = 0;
    while (w < frames) {
        if (d->pend_pos >= d->pend_n && !next(d)) break;
        unsigned n = d->pend_n - d->pend_pos;
        if (n > frames - w) n = frames - w;
        memcpy(dst + (size_t)w * d->ch, d->pend + (size_t)d->pend_pos * d->ch, sizeof(float) * n * (size_t)d->ch);
        d->pend_pos += n;
        w += n;
    }
    return w;
}

/* ------------------------------------------------------------- apertura */

static size_t vf_read(void *p, size_t sz, size_t n, void *f) { return fread(p, sz, n, f); }
static int    vf_seek(void *f, ogg_int64_t off, int wh)      { return fseeko(f, (off_t)off, wh); }
static int    vf_close(void *f)                              { return fclose(f); }
static long   vf_tell(void *f)                               { return (long)ftello(f); }

static int open_aac(dec_t *d, const char *path, long skip, char *err, int errlen) {
    d->f = fopen(path, "rb");
    if (!d->f) { snprintf(err, errlen, "no se puede abrir (errno %d)", errno); return -1; }
    if (d->kind == K_M4A && mp4_open(&d->mp4, d->f, err, errlen) != 0) return -1;
    d->aac = NeAACDecOpen();
    if (!d->aac) { snprintf(err, errlen, "sin memoria"); return -1; }
    NeAACDecConfigurationPtr c = NeAACDecGetCurrentConfiguration(d->aac);
    c->outputFormat = FAAD_FMT_FLOAT;
    c->downMatrix = 0;
    NeAACDecSetConfiguration(d->aac, c);

    unsigned long rate = 0;
    unsigned char ch = 0;
    long rc;
    if (d->kind == K_M4A) {
        rc = NeAACDecInit2(d->aac, d->mp4.asc, d->mp4.asc_n, &rate, &ch);
    } else {
        unsigned char in[AAC_IN];
        fseek(d->f, skip, SEEK_SET);
        unsigned n = aac_packet(d, in);
        rc = n ? NeAACDecInit(d->aac, in, n, &rate, &ch) : -1;
        fseek(d->f, skip, SEEK_SET);
    }
    /* Los canales y la frecuencia reales (HE-AAC duplica la frecuencia, y el
     * estereo parametrico los canales) los da el primer paquete decodificado. */
    if (rc < 0 || !aac_next(d)) { snprintf(err, errlen, "AAC no valido o de un tipo no soportado"); return -1; }
    if (d->kind == K_M4A) d->total = (uint64_t)(d->mp4.seconds * d->rate);
    return 0;
}

static int open_vorbis(dec_t *d, const char *path, char *err, int errlen) {
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errlen, "no se puede abrir (errno %d)", errno); return -1; }
    d->vf = calloc(1, sizeof *d->vf);
    if (!d->vf || ov_open_callbacks(f, d->vf, NULL, 0, (ov_callbacks){ vf_read, vf_seek, vf_close, vf_tell }) != 0) {
        free(d->vf); d->vf = NULL;
        fclose(f);
        snprintf(err, errlen, "OGG Vorbis no valido");
        return -1;
    }
    const vorbis_info *vi = ov_info(d->vf, -1);
    d->ch = vi->channels;
    d->rate = (unsigned)vi->rate;
    ogg_int64_t t = ov_pcm_total(d->vf, -1);
    d->total = t > 0 ? (uint64_t)t : 0;
    return 0;
}

/* La posicion de la ultima pagina de la pista: ahi dice cuantos frames hay. */
static uint64_t opus_last_granule(FILE *f, int serial) {
    static unsigned char b[65536];
    uint64_t g = 0;
    if (fseeko(f, 0, SEEK_END) != 0) return 0;
    off_t end = ftello(f), at = end > (off_t)sizeof b ? end - (off_t)sizeof b : 0;
    fseeko(f, at, SEEK_SET);
    size_t n = fread(b, 1, sizeof b, f);
    for (size_t i = 0; i + 27 <= n; i++) {
        if (memcmp(b + i, "OggS", 4) != 0) continue;
        uint64_t v = 0;
        for (int k = 7; k >= 0; k--) v = v << 8 | b[i + 6 + (size_t)k];
        const uint32_t s = b[i + 14] | (uint32_t)b[i + 15] << 8 | (uint32_t)b[i + 16] << 16 | (uint32_t)b[i + 17] << 24;
        if ((int)s == serial && v != UINT64_MAX) g = v;
    }
    rewind(f);
    return g;
}

static int open_opus(dec_t *d, const char *path, char *err, int errlen) {
    d->f = fopen(path, "rb");
    if (!d->f) { snprintf(err, errlen, "no se puede abrir (errno %d)", errno); return -1; }
    ogg_packet op;
    if (!ogg_next(d, &op) || op.bytes < 19 || memcmp(op.packet, "OpusHead", 8) != 0) goto bad;
    const unsigned char *h = op.packet;
    d->ch = h[9];
    d->rate = 48000;                                /* Opus siempre decodifica a 48 kHz */
    d->opus_skip = h[10] | (unsigned)h[11] << 8;
    const int gain = (int16_t)(h[16] | h[17] << 8);
    int streams = 1, coupled = d->ch - 1;
    unsigned char map[DEC_MAX_CH] = { 0, 1 };
    if (d->ch < 1 || d->ch > DEC_MAX_CH) goto bad;
    if (h[18] == 0) {
        if (d->ch > 2) goto bad;
    } else {
        if (op.bytes < 21 + d->ch) goto bad;
        streams = h[19], coupled = h[20];
        memcpy(map, h + 21, (size_t)d->ch);
    }
    int e = 0;
    d->opus = opus_multistream_decoder_create(48000, d->ch, streams, coupled, map, &e);
    if (!d->opus || !ogg_next(d, &op)) goto bad;    /* el segundo paquete son las etiquetas */
    opus_multistream_decoder_ctl(d->opus, OPUS_SET_GAIN(gain));
    const off_t here = ftello(d->f);
    const uint64_t g = opus_last_granule(d->f, (int)d->os.serialno);
    fseeko(d->f, here, SEEK_SET);
    d->total = g > d->opus_skip ? g - d->opus_skip : 0;
    d->opus_left = d->total ? d->total : UINT64_MAX;
    return 0;
bad:
    snprintf(err, errlen, "Opus no valido o de un tipo no soportado");
    return -1;
}

static unsigned raw_read(dec_t *d, float *dst, unsigned frames) {
    switch (d->kind) {
        case K_WAV:  return (unsigned)drwav_read_pcm_frames_f32(d->wav, frames, dst);
        case K_MP3:  return (unsigned)drmp3_read_pcm_frames_f32(d->mp3, frames, dst);
        case K_FLAC: return (unsigned)drflac_read_pcm_frames_f32(d->flac, frames, dst);
        case K_M4A:
        case K_ADTS:   return pend_read(d, dst, frames, aac_next);
        case K_VORBIS: return pend_read(d, dst, frames, vorbis_next);
        case K_OPUS:   return pend_read(d, dst, frames, opus_next);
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

static int unsupported(char *err, int errlen, const char *what) {
    snprintf(err, errlen, "es %s, no soportado: convertilo a FLAC, MP3 o M4A (AAC)", what);
    return -1;
}

/* Formato segun el contenido, no la extension: un archivo puede llegar con
 * la extension cambiada ("shadows.mp3" era un MP4/AAC: empieza con
 * "....ftypisom"). Devuelve K_* o -1 si es un formato conocido pero no
 * soportado (con el mensaje en err), o 0 si no se reconoce. En *skip queda
 * donde empieza el audio despues de una etiqueta ID3. */
static int sniff(const char *path, long *skip, char *err, int errlen) {
    unsigned char h[320] = { 0 };
    *skip = 0;
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errlen, "no se puede abrir (errno %d)", errno); return -1; }
    size_t got = fread(h, 1, sizeof h, f);
    int id3 = 0;
    if (got >= 10 && !memcmp(h, "ID3", 3)) {        /* MP3, o AAC con etiqueta ID3 delante */
        id3 = 1;
        *skip = 10 + ((long)(h[6] & 127) << 21 | (long)(h[7] & 127) << 14 | (long)(h[8] & 127) << 7 | (h[9] & 127));
        memset(h, 0, sizeof h);
        fseek(f, *skip, SEEK_SET);
        got = fread(h, 1, sizeof h, f);
    }
    fclose(f);
    if (h[0] == 0xFF && (h[1] & 0xF6) == 0xF0) return K_ADTS;     /* "layer 0" no existe en MP3 */
    if (id3) return K_MP3;
    if (got < 4) { snprintf(err, errlen, "archivo vacio o muy corto"); return -1; }
    if (!memcmp(h, "RIFF", 4) || !memcmp(h, "RF64", 4) || !memcmp(h, "riff", 4) || !memcmp(h, "FORM", 4)) return K_WAV;
    if (!memcmp(h, "fLaC", 4)) return K_FLAC;
    if (h[0] == 0xFF && (h[1] & 0xE0) == 0xE0) return K_MP3;
    if (!memcmp(h + 4, "ftyp", 4)) return K_M4A;
    if (!memcmp(h, "OggS", 4)) {
        const unsigned char *p = h + 27 + h[26];     /* el primer paquete dice que codec es */
        if (!memcmp(p, "\x01vorbis", 7)) return K_VORBIS;
        if (!memcmp(p, "OpusHead", 8)) return K_OPUS;
        if (!memcmp(p, "\x7f" "FLAC", 5)) return K_FLAC;
        return unsupported(err, errlen, "un OGG con otro codec");
    }
    if (!memcmp(h, "\x30\x26\xb2\x75", 4)) return unsupported(err, errlen, "un WMA");
    if (!memcmp(h, "MAC ", 4))  return unsupported(err, errlen, "un APE (Monkey's Audio)");
    if (!memcmp(h, "wvPk", 4))  return unsupported(err, errlen, "un WavPack");
    if (!memcmp(h, "DSD ", 4))  return unsupported(err, errlen, "un DSD");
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
    long skip = 0;
    int kind = sniff(path, &skip, err, errlen);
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
    } else if (kind == K_M4A || kind == K_ADTS) {
        d->kind = kind;
        if (open_aac(d, path, skip, err, errlen) != 0) goto fail;
    } else if (kind == K_VORBIS) {
        d->kind = K_VORBIS;
        if (open_vorbis(d, path, err, errlen) != 0) goto fail;
    } else if (kind == K_OPUS) {
        d->kind = K_OPUS;
        if (open_opus(d, path, err, errlen) != 0) goto fail;
    } else {
        snprintf(err, errlen, "formato no reconocido (se aceptan " FMT_NAMES ")");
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
    if (d->vf)   { ov_clear(d->vf); free(d->vf); }          /* cierra su archivo */
    if (d->opus) opus_multistream_decoder_destroy(d->opus);
    if (d->aac)  NeAACDecClose(d->aac);
    if (d->ogg_on) ogg_stream_clear(&d->os);
    ogg_sync_clear(&d->oy);                                 /* con ceros no hace nada */
    mp4_free(&d->mp4);
    if (d->f)    fclose(d->f);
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
        case K_WAV:  return d->wav && d->wav->container == drwav_container_aiff ? "AIFF" : "WAV";
        case K_M4A:    return "M4A (AAC)";
        case K_ADTS:   return "AAC";
        case K_VORBIS: return "OGG Vorbis";
        case K_OPUS:   return "Opus";
        case K_MP3:  return "MP3";
        case K_FLAC: return "FLAC";
    }
    return "?";
}
