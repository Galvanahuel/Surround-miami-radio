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
#include "webm.h"

enum { K_WAV = 1, K_MP3, K_FLAC, K_M4A, K_ADTS, K_VORBIS, K_OPUS, K_WEBM };   /* 0 = "no reconocido" en sniff() */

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
    io_t            *io;
    mp4_t            mp4;
    webm_t           webm;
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
        while (d->mp4_i >= d->mp4.n) {
            if (!d->io->net || !mp4_more(&d->mp4, d->io)) return 0;
            d->mp4_i = 0;
        }
        const mp4_sample *s = &d->mp4.s[d->mp4_i++];
        if (s->size == 0 || s->size > AAC_IN) return 1;       /* roto: que falle el decodificador */
        if (io_seek(d->io, (int64_t)s->off, SEEK_SET) != 0) return 0;
        return io_read(d->io, buf, s->size) == s->size ? s->size : 0;
    }
    /* ADTS: cabecera de 7 bytes con el largo; si se pierde el sincronismo, buscarlo */
    if (io_read(d->io, buf, 7) != 7) return 0;
    for (;;) {
        const unsigned len = (unsigned)(buf[3] & 3) << 11 | (unsigned)buf[4] << 3 | buf[5] >> 5;
        if (buf[0] == 0xFF && (buf[1] & 0xF6) == 0xF0 && len > 7 && len <= AAC_IN)
            return io_read(d->io, buf + 7, len - 7) == len - 7 ? len : 0;
        memmove(buf, buf + 1, 6);
        if (io_read(d->io, buf + 6, 1) != 1) return 0;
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
            size_t got = b ? io_read(d->io, b, d->io->live ? 1024 : 8192) : 0;
            if (got == 0) return 0;
            ogg_sync_wrote(&d->oy, (long)got);
        }
        if (!d->ogg_on) { ogg_stream_init(&d->os, ogg_page_serialno(&og)); d->ogg_on = 1; }
        /* una radio empieza otra pista en cada cancion */
        else if (d->io->live && ogg_page_bos(&og)) ogg_stream_reset_serialno(&d->os, ogg_page_serialno(&og));
        ogg_stream_pagein(&d->os, &og);        /* ignora las paginas de otras pistas */
    }
}

/* El siguiente paquete Opus: de un Ogg o de un WebM. */
static int opus_packet(dec_t *d, const unsigned char **p, size_t *n) {
    if (d->kind == K_WEBM) {
        if (!webm_next(&d->webm, d->io, 0)) return 0;
        *p = d->webm.b, *n = d->webm.n;
        return 1;
    }
    ogg_packet op;
    if (!ogg_next(d, &op)) return 0;
    *p = op.packet, *n = (size_t)op.bytes;
    return 1;
}

static int opus_next(dec_t *d) {
    const unsigned char *p;
    size_t len;
    while (d->opus_left > 0 && opus_packet(d, &p, &len)) {
        if (len >= 8 && !memcmp(p, "OpusTags", 8)) continue;
        if (len >= 19 && !memcmp(p, "OpusHead", 8)) {       /* otra cancion de la radio */
            if (p[9] != d->ch) return 0;
            opus_multistream_decoder_ctl(d->opus, OPUS_RESET_STATE);
            d->opus_skip = p[10] | (unsigned)p[11] << 8;
            continue;
        }
        int n = opus_multistream_decode_float(d->opus, p, (opus_int32)len, d->pend, (int)PEND, 0);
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

static size_t vf_read(void *p, size_t sz, size_t n, void *io) { return sz ? io_read(io, p, sz * n) / sz : 0; }
static int    vf_seek(void *io, ogg_int64_t off, int wh)      { return io_seek(io, off, wh); }
static long   vf_tell(void *io)                               { return (long)io_tell(io); }

static int open_aac(dec_t *d, long skip, char *err, int errlen) {
    if (d->kind == K_M4A && mp4_open(&d->mp4, d->io, err, errlen) != 0) return -1;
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
        io_seek(d->io, skip, SEEK_SET);
        unsigned n = aac_packet(d, in);
        rc = n ? NeAACDecInit(d->aac, in, n, &rate, &ch) : -1;
        io_seek(d->io, skip, SEEK_SET);
    }
    /* Los canales y la frecuencia reales (HE-AAC duplica la frecuencia, y el
     * estereo parametrico los canales) los da el primer paquete decodificado. */
    if (rc < 0 || !aac_next(d)) { snprintf(err, errlen, "AAC no valido o de un tipo no soportado"); return -1; }
    if (d->kind == K_M4A) d->total = (uint64_t)(d->mp4.seconds * d->rate);
    return 0;
}

static int open_vorbis(dec_t *d, char *err, int errlen) {
    d->vf = calloc(1, sizeof *d->vf);
    /* de la red, sin "seek": si puede ir al final, vorbisfile va a buscar el largo */
    const ov_callbacks cb = { vf_read, d->io->net ? NULL : vf_seek, NULL, d->io->net ? NULL : vf_tell };
    if (!d->vf || ov_open_callbacks(d->io, d->vf, NULL, 0, cb) != 0) {
        free(d->vf); d->vf = NULL;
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
static uint64_t opus_last_granule(io_t *io, int serial) {
    enum { N = 65536 };
    unsigned char *b = malloc(N);
    uint64_t g = 0;
    if (!b || io_seek(io, 0, SEEK_END) != 0) { free(b); return 0; }
    const int64_t end = io_tell(io);
    io_seek(io, end > N ? end - N : 0, SEEK_SET);
    size_t n = io_read(io, b, N);
    for (size_t i = 0; i + 27 <= n; i++) {
        if (memcmp(b + i, "OggS", 4) != 0) continue;
        uint64_t v = 0;
        for (int k = 7; k >= 0; k--) v = v << 8 | b[i + 6 + (size_t)k];
        const uint32_t s = b[i + 14] | (uint32_t)b[i + 15] << 8 | (uint32_t)b[i + 16] << 16 | (uint32_t)b[i + 17] << 24;
        if ((int)s == serial && v != UINT64_MAX) g = v;
    }
    free(b);
    return g;
}

/* La cabecera OpusHead (RFC 7845, 5.1): crea el decodificador. */
static int opus_head(dec_t *d, const unsigned char *h, size_t n) {
    if (n < 19 || memcmp(h, "OpusHead", 8) != 0) return -1;
    d->ch = h[9];
    d->rate = 48000;                                /* Opus siempre decodifica a 48 kHz */
    d->opus_skip = h[10] | (unsigned)h[11] << 8;
    const int gain = (int16_t)(h[16] | h[17] << 8);
    int streams = 1, coupled = d->ch - 1;
    unsigned char map[DEC_MAX_CH] = { 0, 1 };
    if (d->ch < 1 || d->ch > DEC_MAX_CH) return -1;
    if (h[18] == 0) {
        if (d->ch > 2) return -1;
    } else {
        if (n < 21u + (unsigned)d->ch) return -1;
        streams = h[19], coupled = h[20];
        memcpy(map, h + 21, (size_t)d->ch);
    }
    int e = 0;
    d->opus = opus_multistream_decoder_create(48000, d->ch, streams, coupled, map, &e);
    if (!d->opus) return -1;
    opus_multistream_decoder_ctl(d->opus, OPUS_SET_GAIN(gain));
    d->opus_left = UINT64_MAX;
    return 0;
}

static int open_opus(dec_t *d, char *err, int errlen) {
    ogg_packet op;
    if (!ogg_next(d, &op) || opus_head(d, op.packet, (size_t)op.bytes) != 0 || !ogg_next(d, &op)) {
        snprintf(err, errlen, "Opus no valido o de un tipo no soportado");    /* el segundo paquete son las etiquetas */
        return -1;
    }
    if (d->io->net) return 0;
    const int64_t here = io_tell(d->io);
    const uint64_t g = opus_last_granule(d->io, (int)d->os.serialno);
    io_seek(d->io, here, SEEK_SET);
    d->total = g > d->opus_skip ? g - d->opus_skip : 0;
    if (d->total) d->opus_left = d->total;
    return 0;
}

static int open_webm(dec_t *d, char *err, int errlen) {
    if (!webm_next(&d->webm, d->io, 1)) { snprintf(err, errlen, "WebM no valido"); return -1; }
    if (!d->webm.track) {
        snprintf(err, errlen, "WebM con un audio no soportado (%s)", d->webm.codec[0] ? d->webm.codec : "sin audio");
        return -1;
    }
    if (opus_head(d, d->webm.head, d->webm.head_n) != 0) { snprintf(err, errlen, "Opus no valido en el WebM"); return -1; }
    d->total = (uint64_t)(d->webm.seconds * 48000);
    return 0;
}

/* dr_libs, leyendo del io_t */
static size_t       dr_read(void *io, void *p, size_t n) { return io_read(io, p, n); }
/* dr_mp3 pide 64 KB de una vez: en una radio de 64 kbps serian 8 segundos parado. */
static size_t       mp3_read(void *io, void *p, size_t n) {
    return io_read(io, p, ((io_t *)io)->live && n > 2048 ? 2048 : n);
}
static drwav_bool32 wav_seek(void *io, int off, drwav_seek_origin o) {
    return io_seek(io, off, o == DRWAV_SEEK_SET ? SEEK_SET : o == DRWAV_SEEK_CUR ? SEEK_CUR : SEEK_END) == 0;
}
static drwav_bool32 wav_tell(void *io, drwav_int64 *at) { *at = io_tell(io); return *at >= 0; }
static drmp3_bool32 mp3_seek(void *io, int off, drmp3_seek_origin o) {
    return io_seek(io, off, o == DRMP3_SEEK_SET ? SEEK_SET : o == DRMP3_SEEK_CUR ? SEEK_CUR : SEEK_END) == 0;
}
static drmp3_bool32 mp3_tell(void *io, drmp3_int64 *at) { *at = io_tell(io); return *at >= 0; }
static drflac_bool32 flac_seek(void *io, int off, drflac_seek_origin o) {
    return io_seek(io, off, o == DRFLAC_SEEK_SET ? SEEK_SET : o == DRFLAC_SEEK_CUR ? SEEK_CUR : SEEK_END) == 0;
}
static drflac_bool32 flac_tell(void *io, drflac_int64 *at) { *at = io_tell(io); return *at >= 0; }

static unsigned raw_read(dec_t *d, float *dst, unsigned frames) {
    switch (d->kind) {
        case K_WAV:  return (unsigned)drwav_read_pcm_frames_f32(d->wav, frames, dst);
        case K_MP3:  return (unsigned)drmp3_read_pcm_frames_f32(d->mp3, frames, dst);
        case K_FLAC: return (unsigned)drflac_read_pcm_frames_f32(d->flac, frames, dst);
        case K_M4A:
        case K_ADTS:   return pend_read(d, dst, frames, aac_next);
        case K_VORBIS: return pend_read(d, dst, frames, vorbis_next);
        case K_OPUS:
        case K_WEBM:   return pend_read(d, dst, frames, opus_next);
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
static int sniff(io_t *io, long *skip, char *err, int errlen) {
    unsigned char h[320] = { 0 };
    *skip = 0;
    size_t got = io_read(io, h, sizeof h);
    int id3 = 0;
    if (got >= 10 && !memcmp(h, "ID3", 3)) {        /* MP3, o AAC con etiqueta ID3 delante */
        id3 = 1;
        *skip = 10 + ((long)(h[6] & 127) << 21 | (long)(h[7] & 127) << 14 | (long)(h[8] & 127) << 7 | (h[9] & 127));
        memset(h, 0, sizeof h);
        io_seek(io, *skip, SEEK_SET);
        got = io_read(io, h, sizeof h);
    }
    if (h[0] == 0xFF && (h[1] & 0xF6) == 0xF0) return K_ADTS;     /* "layer 0" no existe en MP3 */
    if (id3) return K_MP3;
    if (got < 4) { snprintf(err, errlen, "archivo vacio o muy corto"); return -1; }
    if (!memcmp(h, "RIFF", 4) || !memcmp(h, "RF64", 4) || !memcmp(h, "riff", 4) || !memcmp(h, "FORM", 4)) return K_WAV;
    if (!memcmp(h, "fLaC", 4)) return K_FLAC;
    if (h[0] == 0xFF && (h[1] & 0xE0) == 0xE0) return K_MP3;
    if (!memcmp(h + 4, "ftyp", 4)) return K_M4A;
    if (!memcmp(h, "\x1a\x45\xdf\xa3", 4)) return K_WEBM;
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

/* Una radio empieza por la mitad de un paquete, asi que no hay firma: es AAC
 * si hay cabeceras ADTS seguidas (cada una dice donde esta la otra); si no,
 * MP3, que se sincroniza solo (dr_mp3). */
static int sniff_live(io_t *io, long *skip) {
    enum { N = 12288 };
    unsigned char *b = malloc(N);
    int kind = K_MP3;
    if (!b) return kind;
    io_seek(io, 0, SEEK_SET);
    const size_t n = io_read(io, b, N);
    for (size_t i = 0; i + 7 <= n && kind == K_MP3; i++) {
        size_t at = i;
        int ok = 0;
        while (at + 7 <= n && b[at] == 0xFF && (b[at + 1] & 0xF6) == 0xF0) {
            const size_t len = (size_t)(b[at + 3] & 3) << 11 | (size_t)b[at + 4] << 3 | b[at + 5] >> 5;
            if (len <= 7) break;
            ok++;
            at += len;
        }
        if (ok >= 4) { kind = K_ADTS; *skip = (long)i; }
    }
    free(b);
    return kind;
}

static int kind_by_ext(const char *path) {
    size_t n = strlen(path);
    if (n >= 4 && !strcasecmp(path + n - 4, ".wav"))  return K_WAV;
    if (n >= 4 && !strcasecmp(path + n - 4, ".mp3"))  return K_MP3;
    if (n >= 5 && !strcasecmp(path + n - 5, ".flac")) return K_FLAC;
    return 0;
}

dec_t *dec_open(const char *path, char *err, int errlen) {
    io_t *io = io_open_file(path);
    if (!io) { snprintf(err, errlen, "no se puede abrir (errno %d)", errno); return NULL; }
    return dec_open_io(io, path, err, errlen);
}

dec_t *dec_open_io(io_t *io, const char *name, char *err, int errlen) {
    long skip = 0;
    int kind = sniff(io, &skip, err, errlen);
    if (kind < 0) { io_close(io); return NULL; }
    if (io->live && (kind == 0 || kind == K_ADTS || (kind == K_MP3 && !skip))) kind = sniff_live(io, &skip);
    if (kind == 0) kind = kind_by_ext(name);    /* MP3 sin ID3 que no empieza en un frame */
    io_seek(io, 0, SEEK_SET);

    dec_t *d = calloc(1, sizeof *d);
    if (!d) { io_close(io); snprintf(err, errlen, "sin memoria"); return NULL; }
    d->io = io;
    d->kind = kind;

    if (kind == K_WAV) {
        d->wav = malloc(sizeof *d->wav);
        if (!d->wav || !drwav_init(d->wav, dr_read, wav_seek, io->net ? NULL : wav_tell, io, NULL)) {
            free(d->wav); d->wav = NULL;
            snprintf(err, errlen, "WAV no valido o formato no soportado");
            goto fail;
        }
        d->ch = d->wav->channels;
        d->rate = d->wav->sampleRate;
        d->total = d->wav->totalPCMFrameCount;
    } else if (kind == K_MP3) {
        d->mp3 = malloc(sizeof *d->mp3);
        /* sin "tell" no busca etiquetas al final del archivo (de la red seria otro pedido) */
        if (!d->mp3 || !drmp3_init(d->mp3, mp3_read, mp3_seek, io->net ? NULL : mp3_tell, NULL, io, NULL)) {
            free(d->mp3); d->mp3 = NULL;
            snprintf(err, errlen, "MP3 no valido");
            goto fail;
        }
        d->ch = (int)d->mp3->channels;
        d->rate = d->mp3->sampleRate;
        d->total = 0;   /* drmp3_get_pcm_frame_count decodifica todo: no vale la pena */
    } else if (kind == K_FLAC) {
        d->flac = drflac_open(dr_read, flac_seek, io->net ? NULL : flac_tell, io, NULL);
        if (!d->flac) { snprintf(err, errlen, "FLAC no valido"); goto fail; }
        d->ch = d->flac->channels;
        d->rate = d->flac->sampleRate;
        d->total = d->flac->totalPCMFrameCount;
    } else if (kind == K_M4A || kind == K_ADTS) {
        if (open_aac(d, skip, err, errlen) != 0) goto fail;
    } else if (kind == K_VORBIS) {
        if (open_vorbis(d, err, errlen) != 0) goto fail;
    } else if (kind == K_OPUS) {
        if (open_opus(d, err, errlen) != 0) goto fail;
    } else if (kind == K_WEBM) {
        if (open_webm(d, err, errlen) != 0) goto fail;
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
    if (d->vf)   { ov_clear(d->vf); free(d->vf); }
    if (d->opus) opus_multistream_decoder_destroy(d->opus);
    if (d->aac)  NeAACDecClose(d->aac);
    if (d->ogg_on) ogg_stream_clear(&d->os);
    ogg_sync_clear(&d->oy);                                 /* con ceros no hace nada */
    mp4_free(&d->mp4);
    webm_free(&d->webm);
    io_close(d->io);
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
        case K_OPUS:
        case K_WEBM:   return "Opus";
        case K_MP3:  return "MP3";
        case K_FLAC: return "FLAC";
    }
    return "?";
}
