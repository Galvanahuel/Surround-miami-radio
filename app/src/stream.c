/* Surround Test - reproduccion en linea. Ver online.h.
 *
 * El hilo de audio no puede esperar a la red (cada bloque tiene 21 ms), asi que
 * la descarga y la decodificacion van en este otro hilo, que adelanta varios
 * segundos en un anillo. Si el anillo se vacia, se calla y espera a juntar de
 * nuevo START_S segundos, en vez de sonar entrecortado. */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "audio.h"
#include "decode.h"
#include "online.h"

#define RING_S   12u        /* segundos decodificados por adelantado */
#define START_S  2u         /* cuanto se junta antes de empezar a sonar */
#define RING     (RING_S * AU_RATE)
#define CHUNK    1024u

static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cv = PTHREAD_COND_INITIALIZER;     /* pedido nuevo, o lugar en el anillo */
static int             g_started;

/* pedido de la interfaz */
static ol_item_t g_want;
static unsigned  g_gen;         /* cambia con st_play y st_stop: el hilo abandona lo anterior */

/* anillo y estado (bajo g_mx) */
static float      *g_ring;
static int         g_ch;
static unsigned    g_rd, g_fill;        /* en frames */
static int         g_eof;               /* el hilo no va a agregar mas */
static int         g_run;               /* sonando (o juntando, si es 0) */
static uint64_t    g_out;               /* frames entregados al hilo de audio */
static st_status_t g_st;

const char *st_state_name(int s) {
    switch (s) {
        case ST_IDLE:         return "parado";
        case ST_OPENING:      return "conectando";
        case ST_BUFFERING:    return "cargando";
        case ST_PLAYING:      return "sonando";
        case ST_RECONNECTING: return "reconectando";
        case ST_ENDED:        return "terminó";
        case ST_ERROR:        return "error";
    }
    return "?";
}

static void request(const ol_item_t *it) {
    pthread_mutex_lock(&g_mx);
    if (it) g_want = *it;
    else    memset(&g_want, 0, sizeof g_want);
    g_gen++;
    g_fill = g_rd = 0;
    g_run = g_eof = 0;
    g_out = 0;
    memset(&g_st, 0, sizeof g_st);
    g_st.gen = g_gen;
    g_st.item = g_want;
    g_st.len_s = g_want.len_s;
    g_st.state = it ? ST_OPENING : ST_IDLE;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mx);
}

void st_play(const ol_item_t *it) { request(it); }
void st_stop(void)                { request(NULL); }

void st_get(st_status_t *s) {
    pthread_mutex_lock(&g_mx);
    *s = g_st;
    s->pos_s = (double)g_out / AU_RATE;
    s->buffer_s = (double)g_fill / AU_RATE;
    pthread_mutex_unlock(&g_mx);
}

unsigned st_read(float *out, unsigned frames, int *ch) {
    unsigned n = 0;
    pthread_mutex_lock(&g_mx);
    *ch = g_ch ? g_ch : 2;
    if (!g_run && g_fill && (g_fill >= START_S * AU_RATE || g_eof)) {
        g_run = 1;
        g_st.state = ST_PLAYING;
    }
    if (g_run) {
        n = frames < g_fill ? frames : g_fill;
        for (unsigned w = 0; w < n; ) {
            unsigned k = RING - g_rd < n - w ? RING - g_rd : n - w;
            memcpy(out + (size_t)w * (size_t)g_ch, g_ring + (size_t)g_rd * (size_t)g_ch, sizeof(float) * k * (size_t)g_ch);
            g_rd = (g_rd + k) % RING;
            w += k;
        }
        g_fill -= n;
        g_out += n;
        if (!g_fill && !g_eof) {                /* se vacio: juntar de nuevo */
            g_run = 0;
            if (g_st.state == ST_PLAYING) g_st.state = ST_BUFFERING;
            g_st.cuts++;
        }
        pthread_cond_broadcast(&g_cv);
    }
    if (g_eof && !g_fill && g_st.state != ST_ERROR && g_st.state != ST_IDLE) g_st.state = ST_ENDED;
    pthread_mutex_unlock(&g_mx);
    return n;
}

/* ------------------------------------------------------------- el hilo */

typedef struct { unsigned gen; } job_t;

static int cancelled(void *ctx) {
    pthread_mutex_lock(&g_mx);
    const int c = ((job_t *)ctx)->gen != g_gen;
    pthread_mutex_unlock(&g_mx);
    return c;
}

static void on_title(void *ctx, const char *title) {
    pthread_mutex_lock(&g_mx);
    if (((job_t *)ctx)->gen == g_gen && strcmp(g_st.now, title) != 0) {
        snprintf(g_st.now, sizeof g_st.now, "%s", title);
        lg("en linea: ahora suena \"%s\"", title);
    }
    pthread_mutex_unlock(&g_mx);
}

static void set_state(job_t *j, int state, const char *err) {
    pthread_mutex_lock(&g_mx);
    if (j->gen == g_gen) {
        g_st.state = state;
        if (err) snprintf(g_st.err, sizeof g_st.err, "%s", err);
    }
    pthread_mutex_unlock(&g_mx);
}

static void wait_ms(job_t *j, int ms) {
    for (; ms > 0 && !cancelled(j); ms -= 50) usleep(50000);
}

/* Prepara el anillo para 'ch' canales; antes espera a que se vacie, por si una
 * radio volvio con otra cantidad. 0 = ok. */
static int ring_setup(job_t *j, int ch) {
    int rc = -1;
    pthread_mutex_lock(&g_mx);
    while (j->gen == g_gen && g_fill && g_ch != ch) {
        g_run = 1;                              /* que termine de sonar lo que queda */
        pthread_cond_wait(&g_cv, &g_mx);
    }
    if (j->gen == g_gen) {
        if (g_ch != ch || !g_ring) {
            free(g_ring);
            g_ring = malloc(sizeof(float) * RING * (size_t)ch);
            g_ch = g_ring ? ch : 0;
            g_rd = g_fill = 0;
        }
        rc = g_ring ? 0 : -1;
    }
    pthread_mutex_unlock(&g_mx);
    return rc;
}

/* Decodifica hasta el final. Devuelve los frames que entrego. */
static uint64_t pump(job_t *j, dec_t *d) {
    static float buf[CHUNK * DEC_MAX_CH];
    const size_t ch = (size_t)dec_channels(d);
    uint64_t total = 0;
    for (;;) {
        const unsigned n = dec_read48k(d, buf, CHUNK);
        pthread_mutex_lock(&g_mx);
        while (j->gen == g_gen && RING - g_fill < n) pthread_cond_wait(&g_cv, &g_mx);
        const int stale = j->gen != g_gen;
        for (unsigned w = 0; !stale && w < n; ) {
            const unsigned at = (g_rd + g_fill) % RING;
            const unsigned k = RING - at < n - w ? RING - at : n - w;
            memcpy(g_ring + (size_t)at * ch, buf + (size_t)w * ch, sizeof(float) * k * ch);
            g_fill += k;
            w += k;
        }
        pthread_mutex_unlock(&g_mx);
        total += n;
        if (stale || n < CHUNK) return total;
    }
}

static void run(job_t *j, const ol_item_t *item) {
    net_ctx_t nc = { cancelled, on_title, j, 0 };
    int fails = 0, played = 0;
    lg("en linea: abriendo \"%s\" (%s)", item->title, item->sub);
    for (;;) {
        char err[160] = "", what[64] = "";
        int endless = 0;
        io_t *io = net_open(item, &nc, &endless, what, sizeof what, err, sizeof err);
        dec_t *d = io ? dec_open_io(io, item->kind == OL_YOUTUBE ? "" : item->ref, err, sizeof err) : NULL;
        if (cancelled(j)) { dec_close(d); return; }
        if (io && !d && item->kind == OL_YOUTUBE && !nc.plain) {
            lg("en linea: %s: %s; pruebo otro formato", what, err);
            nc.plain = 1;
            continue;
        }
        uint64_t got = 0;
        if (d && ring_setup(j, dec_channels(d)) == 0) {
            pthread_mutex_lock(&g_mx);
            if (j->gen == g_gen) {
                snprintf(g_st.info, sizeof g_st.info, "%u Hz, %d can., %s", dec_rate(d), dec_channels(d), dec_kind(d));
                snprintf(g_st.what, sizeof g_st.what, "%s", what);
                if (dec_total_frames(d)) g_st.len_s = (double)dec_total_frames(d) / dec_rate(d);
                g_st.state = g_run ? ST_PLAYING : ST_BUFFERING;
                g_st.err[0] = 0;
            }
            pthread_mutex_unlock(&g_mx);
            lg("en linea: %s, %u Hz, %d can., %s", what, dec_rate(d), dec_channels(d), dec_kind(d));
            got = pump(j, d);
        } else if (d) {
            snprintf(err, sizeof err, "sin memoria");
        }
        const int broke = d && io->failed;
        dec_close(d);
        if (cancelled(j)) return;

        if (d) lg("en linea: entrego %.1f s%s", (double)got / AU_RATE, endless || broke ? " y se corto" : "");
        if (got) played = 1;
        if (got > 20u * AU_RATE) fails = 0;
        if (!endless && got && !broke) break;                   /* llego al final */
        if (endless && played && ++fails <= 8) {                /* una radio se corta: volver */
            set_state(j, ST_RECONNECTING, NULL);
            wait_ms(j, fails * 1000);
            if (cancelled(j)) return;
            continue;
        }
        if (!err[0]) snprintf(err, sizeof err, !played ? "abrió pero no mandó audio" : endless ? "la radio se cortó y no volvió" : "se cortó la descarga");
        lg("en linea: error: %s", err);
        set_state(j, ST_ERROR, err);
        return;
    }
    pthread_mutex_lock(&g_mx);
    if (j->gen == g_gen) g_eof = 1;
    pthread_mutex_unlock(&g_mx);
}

static void *stream_thread(void *arg) {
    (void)arg;
    unsigned seen = 0;
    for (;;) {
        static ol_item_t item;
        job_t j;
        pthread_mutex_lock(&g_mx);
        while (g_gen == seen) pthread_cond_wait(&g_cv, &g_mx);
        seen = j.gen = g_gen;
        item = g_want;
        pthread_mutex_unlock(&g_mx);
        if (item.kind != OL_NONE) run(&j, &item);
    }
    return NULL;
}

int st_start(void) {
    if (g_started) return 0;
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 2 * 1024 * 1024);    /* decodificadores, libcurl y TLS */
    const int rc = pthread_create(&t, &at, stream_thread, NULL);
    pthread_attr_destroy(&at);
    if (rc != 0) { lg("en linea: pthread_create fallo: %d", rc); return -1; }
    pthread_detach(t);
    g_started = 1;
    return 0;
}
