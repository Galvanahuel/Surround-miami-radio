/* Prueba del motor de audio en la PC (no en la consola).
 *
 * Compila audio.c y decode.c tal cual, con stubs de las funciones sce* que
 * capturan lo que se le mandaria a sceAudioOutOutput. Verifica resampleo,
 * mapeo de canales por formato, senal de prueba por indice fisico, salida
 * float, archivos vacios y reapertura del puerto.
 *
 * Uso (con cualquier clang/gcc de host; los WAV los genera tests/make_wavs.py):
 *   cc -O2 -I<SDL2/include> -o host_test tests/host_test.c src/audio.c src/decode.c -lm -lpthread
 *   ./host_test <carpeta con los wav>
 */

#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/audio.h"
#include "../src/decode.h"
#include "../src/online.h"

/* ------------------------------------------------------------ stubs sce */

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static int  open_count, close_count, fail_open;
static int  cur_param;           /* formato del ultimo puerto abierto */
static unsigned long out_blocks;
static int  capturing;
static double sum[AU_NCH], sumsq[AU_NCH];
static unsigned long nsamp;
static float ch0[48000 * 2];
static unsigned n0;

int32_t sceAudioOutInit(void) { return 0; }

static int    pad_opens, pad_param = -1;
static uint32_t pad_user_seen;
static double pad_sumsq;
static unsigned long pad_n, outputs_calls;

int32_t sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t len, uint32_t freq, uint32_t param) {
    (void)index;
    if (len != AU_GRAIN || freq != 48000) return (int32_t)0x80260006;
    if (type == 4) {                    /* PADSPK: puerto aparte, no toca el principal */
        pthread_mutex_lock(&mx);
        pad_opens++; pad_param = (int)param; pad_user_seen = (uint32_t)user;
        pthread_mutex_unlock(&mx);
        return 0x30000001;
    }
    pthread_mutex_lock(&mx);
    int rc = fail_open ? (int32_t)0x80260011 : 0x20000000 + (++open_count);
    if (!fail_open) cur_param = (int)param;
    pthread_mutex_unlock(&mx);
    return rc;
}

int32_t sceAudioOutClose(int32_t h) { (void)h; pthread_mutex_lock(&mx); close_count++; pthread_mutex_unlock(&mx); return 0; }
int32_t sceAudioOutSetVolume(int32_t h, int32_t f, int32_t *v) { (void)h; (void)f; (void)v; return 0; }

int32_t sceAudioOutGetPortState(int32_t h, void *st) {
    (void)h;
    uint8_t *b = st;
    b[0] = 0x01; b[1] = 0; b[2] = 8;   /* output=primaria, channel=8 */
    return 0;
}

int sceUserServiceGetForegroundUser(uint32_t *u) { *u = 0x1001; return 0; }

float SDL_sinf(float x) { return sinf(x); }

static void record_main(const void *p);

int32_t sceAudioOutOutput(int32_t h, const void *p) {
    (void)h;
    record_main(p);
    usleep(300);   /* mucho mas rapido que el reloj real */
    return 0;
}

typedef struct { int32_t handle; const void *ptr; } out_param_t;
int32_t sceAudioOutOutputs(out_param_t *op, uint32_t num) {
    pthread_mutex_lock(&mx);
    outputs_calls++;
    pthread_mutex_unlock(&mx);
    for (uint32_t n = 0; n < num; n++) {
        if (op[n].handle == 0x30000001) {
            const int16_t *b = op[n].ptr;
            pthread_mutex_lock(&mx);
            if (capturing) for (unsigned i = 0; i < AU_GRAIN; i++) { double v = b[i] / 32767.0; pad_sumsq += v * v; pad_n++; }
            pthread_mutex_unlock(&mx);
        } else {
            record_main(op[n].ptr);
        }
    }
    usleep(300);
    return 0;
}

static void record_main(const void *p) {
    pthread_mutex_lock(&mx);
    int nch = au_fmt_nch(cur_param);
    int fl = au_fmt_is_float(cur_param);
    if (capturing) {
        for (unsigned i = 0; i < AU_GRAIN; i++) {
            for (int k = 0; k < nch; k++) {
                double v = fl ? ((const float *)p)[i * nch + k] : ((const int16_t *)p)[i * nch + k] / 32767.0;
                sum[k] += v;
                sumsq[k] += v * v;
                if (k == 0 && n0 < sizeof ch0 / sizeof ch0[0]) ch0[n0++] = (float)v;
            }
            nsamp++;
        }
    }
    out_blocks++;
    pthread_mutex_unlock(&mx);
}

/* La red, de mentira: el "enlace" es un archivo de la PC (la de verdad se prueba
 * en net_test.cpp). */
io_t *net_open(const ol_item_t *item, const net_ctx_t *ctx, int *endless, char *what, size_t whatn, char *err, size_t errn) {
    (void)ctx;
    *endless = 0;
    snprintf(what, whatn, "archivo");
    io_t *io = io_open_file(item->ref);
    if (!io) snprintf(err, errn, "no abre");
    return io;
}

/* ------------------------------------------------------------- helpers */

static int fails;

static void wait_blocks(unsigned long n) {
    pthread_mutex_lock(&mx);
    unsigned long target = out_blocks + n;
    pthread_mutex_unlock(&mx);
    for (;;) {
        pthread_mutex_lock(&mx);
        unsigned long b = out_blocks;
        pthread_mutex_unlock(&mx);
        if (b >= target) return;
        usleep(200);
    }
}

static void capture(unsigned long blocks) {
    pthread_mutex_lock(&mx);
    memset(sum, 0, sizeof sum); memset(sumsq, 0, sizeof sumsq);
    nsamp = 0; n0 = 0; pad_sumsq = 0; pad_n = 0; capturing = 1;
    pthread_mutex_unlock(&mx);
    wait_blocks(blocks);
    pthread_mutex_lock(&mx);
    capturing = 0;
    pthread_mutex_unlock(&mx);
}

static double mean(int k) { return nsamp ? sum[k] / nsamp : 0; }
static double rms(int k)  { return nsamp ? sqrt(sumsq[k] / nsamp) : 0; }
static double pad_rms(void) { return pad_n ? sqrt(pad_sumsq / pad_n) : 0; }

static void check(int ok, const char *what) {
    printf("  [%s] %s\n", ok ? "ok" : "FALLA", what);
    if (!ok) fails++;
}

static void check_near(double got, double want, double tol, const char *what) {
    char b[200];
    snprintf(b, sizeof b, "%s: %.4f (esperado %.4f)", what, got, want);
    check(fabs(got - want) <= tol, b);
}

/* ---------------------------------------------------------------- main */

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "wavs";
    static char tracks[3][AU_PATH_MAX];
    snprintf(tracks[0], AU_PATH_MAX, "%s/a_stereo44.wav", dir);
    snprintf(tracks[1], AU_PATH_MAX, "%s/b_six48.wav", dir);
    snprintf(tracks[2], AU_PATH_MAX, "%s/c_empty.wav", dir);

    au_cfg_t c;
    au_default_cfg(&c);
    c.fmt = AU_FMT_S16_8CH;
    if (au_start(&c) != 0) { puts("au_start fallo"); return 1; }
    wait_blocks(3);

    puts("1) senal de prueba solo por el indice fisico 4");
    c.tone_phys = 4; c.signal = SIG_TONE_440;
    au_set_cfg(&c);
    wait_blocks(3);
    capture(10);
    check(rms(4) > 0.15, "el indice 4 suena");
    int quiet = 1;
    for (int k = 0; k < AU_NCH; k++) if (k != 4 && rms(k) > 1e-6) quiet = 0;
    check(quiet, "los otros 7 indices quedan en silencio");
    au_status_t st;
    au_get_status(&st);
    check(st.tone_now == 4, "el estado informa tone_now = 4");

    puts("2) al parar la prueba la senal cae con rampa (sin quedar colgada)");
    c.tone_phys = -1;
    au_set_cfg(&c);
    wait_blocks(3);
    capture(5);
    check(rms(4) < 1e-6, "silencio despues de la rampa");

    puts("3) WAV estereo 44,1 kHz, modo Original: 1 kHz solo por FL");
    au_set_tracks(tracks, 1);
    c.mix_mode = MIX_ORIGINAL;
    au_set_cfg(&c);
    au_play(0);
    wait_blocks(3);
    capture(20);
    check_near(rms(0), 0.5 * 0.8 / sqrt(2.0), 0.01, "RMS de FL (0,5 x master 0,8)");
    check(rms(1) < 1e-3, "FR en silencio");
    int cross = 0;
    for (unsigned i = 1; i < n0; i++) if ((ch0[i - 1] < 0) != (ch0[i] < 0)) cross++;
    check_near(cross / 2.0 / (n0 / 48000.0), 1000.0, 10.0, "frecuencia en FL (Hz) tras resamplear a 48 kHz");
    au_get_status(&st);
    check(st.playing && st.track == 0, "estado: reproduciendo la pista 0");

    puts("4) WAV de 6 canales en S16 8CH: mapa identidad");
    au_set_tracks(tracks, 2);
    au_play(1);
    wait_blocks(3);
    capture(10);
    /* canal c del archivo vale 0,1*(c+1); ganancias por defecto 1,1,0.7,0.8,0.9,0.9; master 0,8 */
    double want8[AU_NCH] = { 0.1 * 1.0 * 0.8, 0.2 * 1.0 * 0.8, 0.3 * 0.7 * 0.8, 0.4 * 0.8 * 0.8,
                             0.5 * 0.9 * 0.8, 0.6 * 0.9 * 0.8, 0, 0 };
    for (int k = 0; k < AU_NCH; k++) {
        char b[64]; snprintf(b, sizeof b, "indice %d", k);
        check_near(mean(k), want8[k], 0.004, b);
    }

    puts("5) reabrir en S16 8CH STD: los surround pasan a los indices 6 y 7");
    pthread_mutex_lock(&mx); int closes0 = close_count, opens0 = open_count; pthread_mutex_unlock(&mx);
    c.fmt = AU_FMT_S16_8CH_STD;
    au_set_cfg(&c);
    au_request_reopen();
    wait_blocks(4);
    capture(10);
    check_near(mean(4), 0, 0.004, "indice 4 (BL) vacio");
    check_near(mean(5), 0, 0.004, "indice 5 (BR) vacio");
    check_near(mean(6), want8[4], 0.004, "indice 6 (SL) = surround izq");
    check_near(mean(7), want8[5], 0.004, "indice 7 (SR) = surround der");
    pthread_mutex_lock(&mx);
    check(open_count == opens0 + 1 && close_count == closes0 + 1, "abrio el nuevo y cerro el viejo");
    pthread_mutex_unlock(&mx);

    puts("6) reabrir cuando el puerto nuevo NO abre: sigue el viejo");
    pthread_mutex_lock(&mx); fail_open = 1; closes0 = close_count; pthread_mutex_unlock(&mx);
    c.fmt = AU_FMT_S16_STEREO;
    au_set_cfg(&c);
    au_request_reopen();
    wait_blocks(4);
    au_get_status(&st);
    pthread_mutex_lock(&mx);
    check(close_count == closes0, "no cerro el puerto que funcionaba");
    pthread_mutex_unlock(&mx);
    check(st.port >= 0 && st.fmt_open == AU_FMT_S16_8CH_STD, "el estado sigue en el puerto STD");
    check(st.err[0] != 0, "hay un aviso de error para la interfaz");
    capture(5);
    check_near(mean(6), want8[4], 0.004, "la musica sigue saliendo con el mapa STD");
    pthread_mutex_lock(&mx); fail_open = 0; pthread_mutex_unlock(&mx);

    puts("7) salida float de 8 canales (param 5)");
    c.fmt = AU_FMT_FLOAT_8CH;
    au_set_cfg(&c);
    au_request_reopen();
    au_play(1);          /* el WAV dura 1 s (~47 bloques): volver a empezarlo */
    wait_blocks(4);
    capture(10);
    check_near(mean(4), want8[4], 0.002, "indice 4 en float");
    check_near(mean(5), want8[5], 0.002, "indice 5 en float");

    puts("8) lista con solo un WAV vacio: no queda reabriendolo en bucle");
    au_set_tracks(&tracks[2], 1);
    au_play(0);
    wait_blocks(30);
    au_get_status(&st);
    check(!st.playing, "la reproduccion se detuvo sola");
    printf("  aviso mostrado: %s\n", st.err);
    check(st.err[0] != 0, "hay un aviso para la interfaz");

    puts("9) altavoz del mando: tono y musica por el puerto PADSPK");
    c.tone_phys = AU_PAD; c.tone_auto = 0; c.signal = SIG_TONE_440; c.pad_gain = 1.0f;
    au_set_cfg(&c);
    wait_blocks(6);
    capture(10);
    au_get_status(&st);
    pthread_mutex_lock(&mx);
    check(pad_opens == 1, "abrio un puerto PADSPK (type 4)");
    check(pad_param == 0, "en S16 mono (param 0)");
    check(pad_user_seen == 0x1001, "con el usuario en primer plano, no el sistema");
    check(outputs_calls > 0, "manda los dos puertos juntos con sceAudioOutOutputs");
    pthread_mutex_unlock(&mx);
    check(st.pad_port >= 0, "el estado muestra el puerto del mando abierto");
    check(pad_rms() > 0.1, "el tono suena en el mando");
    check(rms(0) < 0.001 && rms(4) < 0.001, "y no en los parlantes");
    c.tone_phys = -1; c.pad_mode = PAD_MIX;
    au_set_cfg(&c);
    au_set_tracks(tracks, 2);
    au_play(0);
    wait_blocks(6);
    capture(10);
    check(pad_rms() > 0.01, "la musica (mezcla mono) llega al mando");
    c.pad_mode = PAD_OFF;
    au_set_cfg(&c);
    wait_blocks(4);
    capture(6);
    check(pad_rms() < 0.0005, "apagado: el mando queda en silencio");
    pthread_mutex_lock(&mx);
    check(pad_opens == 1, "el puerto del mando se abrio una sola vez");
    pthread_mutex_unlock(&mx);

    puts("10) formato por el contenido, no por la extension");
    {
        char fake[AU_PATH_MAX], m4a[AU_PATH_MAX], err[160];
        snprintf(fake, sizeof fake, "%s/wav_con_extension_mp3.mp3", dir);
        snprintf(m4a, sizeof m4a, "%s/m4a_con_extension_mp3.mp3", dir);
        FILE *src = fopen(tracks[0], "rb"), *dst = fopen(fake, "wb");
        if (src && dst) { char buf[4096]; size_t n; while ((n = fread(buf, 1, sizeof buf, src)) > 0) fwrite(buf, 1, n, dst); }
        if (src) fclose(src);
        if (dst) fclose(dst);
        FILE *m = fopen(m4a, "wb");
        if (m) { static const unsigned char h[16] = { 0, 0, 0, 0x1c, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm', 0, 0, 2, 0 }; fwrite(h, 1, sizeof h, m); fclose(m); }
        err[0] = 0;
        dec_t *d = dec_open(fake, err, sizeof err);
        check(d != NULL, "un WAV con extension .mp3 se abre igual");
        if (d) { check(!strcmp(dec_kind(d), "WAV"), "y se decodifica como WAV"); dec_close(d); }
        err[0] = 0;
        d = dec_open(m4a, err, sizeof err);
        printf("  mensaje: %s\n", err);
        check(d == NULL && strstr(err, "M4A") != NULL, "un M4A roto con extension .mp3 da un mensaje claro");
        if (d) dec_close(d);
        remove(fake);
        remove(m4a);
    }

    puts("11) en linea: el mismo motor, leyendo del otro hilo");
    {
        ol_item_t it;
        memset(&it, 0, sizeof it);
        it.kind = OL_URL;
        snprintf(it.ref, sizeof it.ref, "%s", tracks[1]);
        c.fmt = AU_FMT_S16_8CH; c.mix_mode = MIX_ORIGINAL; c.pad_mode = PAD_OFF;
        au_set_cfg(&c);
        au_request_reopen();
        wait_blocks(4);
        check(st_start() == 0, "arranca el hilo");
        st_play(&it);
        au_play_online();
        for (int i = 0; i < 2000; i++) { au_get_status(&st); if (st.online && st.playing && st.pos_s > 0.05) break; usleep(1000); }
        capture(10);
        for (int k = 0; k < AU_NCH; k++) {
            char b[64]; snprintf(b, sizeof b, "indice %d", k);
            check_near(mean(k), want8[k], 0.004, b);
        }
        st_stop();
        au_stop();
        wait_blocks(6);
        capture(5);
        check(rms(0) < 1e-6, "parar deja silencio");
        au_get_status(&st);
        check(!st.online, "el estado ya no dice que es en linea");
    }

    au_shutdown();
    printf("\n%s (%d fallas)\n", fails ? "HAY FALLAS" : "TODO OK", fails);
    return fails ? 1 : 0;
}
