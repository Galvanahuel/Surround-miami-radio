// radio-surround: saca audio por los 8 canales del puerto de audio de la PS5,
// para que la musica te rodee en vez de salir solo por los frontales.
//
// Un solo ELF, tres modos (se eligen en /data/radio-surround/surround.txt):
//
//   mode=probe  Sonda: emite un tono por UN canal a la vez y lo anuncia en el log.
//               Sirve para mapear que indice corresponde a que parlante fisico.
//               No necesita el juego corriendo. Es el modo mas seguro.
//
//   mode=wav    Reproduce WAV propios (48 kHz, 16 bit, estereo) desde el USB o
//               /data, con upmix a surround. Audio limpio. Pone la radio del
//               juego en Off para no escuchar las dos cosas.
//
//   mode=game   EXPERIMENTAL. Lee la radio del propio juego de los buffers del
//               mixer y la re-renderiza en surround. Es el objetivo real, pero
//               el mixer produce un bloque cada 5.33 ms y un proceso externo no
//               puede seguir ese ritmo con precision: esperar cortes.
//
// Solo lee memoria del juego. No parchea codigo, no usa ptrace.

#include <sys/types.h>
#include <sys/proc.h>
#include <sys/user.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <math.h>
#include <dirent.h>
#include <dlfcn.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

// ---------------------------------------------------------------- constantes

#define TITLE      "PPSA38500"

#define DIR_       "/data/radio-surround"
#define LOG_       DIR_ "/surround.log"
#define CFG_       DIR_ "/surround.txt"

#define LOCK_PORT  47994

// RVAs del build 01.002.001, confirmados por la medicion del 20/12/2026.
#define RVA_WP_VTABLE      0xA395598u
#define RVA_MIXER          0xDD42B98u
#define OFF_MIXER_POOL     0x28
#define OFF_WP_CH          0x78
#define OFF_WP_STATION     0x34
#define OFF_WP_CHTAB       0x08
#define POOL_STRIDE        0x400u

#define GRAIN      256u          // frames por escritura al puerto (5.33 ms)
#define RATE       48000u
#define NCH        8u            // el puerto S16 de 8 canales
#define STATION_NONE 0xFFFFu

#define MAX_WP     32
#define MAXDELAY   (RATE / 10)   // 100 ms de retardo maximo para los traseros

// Canales logicos
enum { FL, FR, CEN, LFE, RL, RR, SL, SR, NLOG };

// ------------------------------------------------------------------ opciones

static char     g_mode[16]   = "probe";

// Mapa de canal logico -> indice fisico del puerto de 8.
// El orden real NO esta documentado: se corrige con mode=probe y esta config.
static int      g_map[NLOG]  = { 0, 1, 2, 3, 4, 5, 6, 7 };

static double   g_g_front    = 1.00;   // ganancia de los frontales
static double   g_g_center   = 0.00;   // centro: 0 por defecto (no empasta la musica)
static double   g_g_lfe      = 0.00;   // LFE: 0 por defecto (el receiver suele gestionar graves)
static double   g_g_rear_mid = 0.50;   // cuanto mid va a los traseros
static double   g_g_rear_side= 0.45;   // cuanto side (L-R) va a los traseros: da amplitud
static double   g_g_side     = 0.00;   // canales laterales del 7.1 (0 = apagados)
static unsigned g_rear_ms    = 18;     // retardo Haas de los traseros
static double   g_master     = 0.90;   // ganancia final, deja headroom

static unsigned g_tone_ms    = 1500;   // mode=probe: duracion del tono por canal
static unsigned g_tone_hz    = 440;
static unsigned g_probe_loops= 2;

static unsigned g_period_ms  = 2000;   // mode=game: cada cuanto re-buscar la radio
static unsigned long g_scan_back = 256ul << 20;
static unsigned long g_scan_fwd  = 256ul << 20;

// -------------------------------------------------------------------- estado

static FILE    *g_log;
static char     g_usb[64];

static pid_t    g_pid;
static intptr_t g_base, g_pool, g_vtable_va;
static intptr_t g_wp[MAX_WP];
static int      g_nwp;

// libSceAudioOut resuelta en runtime (evita depender de stubs al linkear)
static int (*ao_init)(void);
static int (*ao_open)(int, int, int, uint32_t, uint32_t, uint32_t);
static int (*ao_output)(int, const void *);
static int (*ao_close)(int);
static int   g_port = -1;

// Linea de retardo para los traseros
static float g_dl_l[MAXDELAY], g_dl_r[MAXDELAY];
static unsigned g_dl_w;

// -------------------------------------------------------------------- utiles

static void L(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (g_log) { vfprintf(g_log, fmt, ap); fputc('\n', g_log); fflush(g_log); }
    va_end(ap);
}

static void sleep_ms(unsigned ms) {
    struct timespec ts;
    ts.tv_sec  = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        ;
}

static int lock_instance(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port   = htons(LOCK_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) { close(s); return 0; }
    listen(s, 1);
    return 1;
}

static void find_usb(void) {
    const char *pats[] = { "/mnt/usb%d", "/mnt/ext%d", "/mnt/usb_%d" };
    g_usb[0] = 0;
    for (size_t p = 0; p < sizeof pats / sizeof pats[0]; p++)
        for (int i = 0; i < 8; i++) {
            char dir[64], probe[128];
            snprintf(dir, sizeof dir, pats[p], i);
            snprintf(probe, sizeof probe, "%s/.rs-probe", dir);
            FILE *f = fopen(probe, "w");
            if (f) { fclose(f); remove(probe); snprintf(g_usb, sizeof g_usb, "%s", dir); return; }
        }
}

static double clampd(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// ---------------------------------------------------------------- salida 8ch

static int audio_open(void) {
    void *h = dlopen("libSceAudioOut.sprx", RTLD_LAZY | RTLD_GLOBAL);
    if (!h) { L("!! dlopen(libSceAudioOut.sprx) fallo: %s", dlerror() ? dlerror() : "?"); return 0; }

    ao_init   = (int (*)(void))dlsym(h, "sceAudioOutInit");
    ao_open   = (int (*)(int,int,int,uint32_t,uint32_t,uint32_t))dlsym(h, "sceAudioOutOpen");
    ao_output = (int (*)(int, const void *))dlsym(h, "sceAudioOutOutput");
    ao_close  = (int (*)(int))dlsym(h, "sceAudioOutClose");

    if (!ao_open || !ao_output) { L("!! no se resolvieron sceAudioOutOpen/Output"); return 0; }

    if (ao_init) ao_init();             // suele estar ya hecho; es inofensivo

    // param 2 = S16 de 8 canales. Confirmado en PS5-Audio-Passthrough-Research:
    //   sceAudioOutOpen(kSystemUser, 0, 0, grain, rate, 2 /* S16 8CH */)
    g_port = ao_open(0xFF, 0, 0, GRAIN, RATE, 2);
    if (g_port < 0) {
        L("!! sceAudioOutOpen(8ch) fallo: %#x", (unsigned)g_port);
        L("   probando estereo (param 1) para ver si el puerto funciona...");
        g_port = ao_open(0xFF, 0, 0, GRAIN, RATE, 1);
        if (g_port < 0) { L("!! tambien fallo en estereo: %#x", (unsigned)g_port); return 0; }
        L("   abrio en ESTEREO. El puerto de 8 canales no esta disponible asi.");
        return 2;                       // 2 = abierto pero solo estereo
    }
    L("puerto de audio abierto: handle=%d, 8 canales, %u Hz, grain %u", g_port, RATE, GRAIN);
    return 1;
}

static void audio_close(void) {
    if (g_port >= 0 && ao_close) ao_close(g_port);
    g_port = -1;
}

// ------------------------------------------------------------------- upmix

static void upmix_block(const float *l, const float *r, int16_t *out, unsigned n) {
    unsigned d = (g_rear_ms * RATE) / 1000u;
    if (d >= MAXDELAY) d = MAXDELAY - 1;

    for (unsigned i = 0; i < n; i++) {
        double L_ = l[i], R_ = r[i];
        double mid = (L_ + R_) * 0.5, side = (L_ - R_) * 0.5;

        // Guardar en la linea de retardo y leer el pasado para los traseros
        g_dl_l[g_dl_w] = (float)mid;
        g_dl_r[g_dl_w] = (float)side;
        unsigned rpos = (g_dl_w + MAXDELAY - d) % MAXDELAY;
        double dmid = g_dl_l[rpos], dside = g_dl_r[rpos];
        g_dl_w = (g_dl_w + 1) % MAXDELAY;

        double ch[NLOG];
        ch[FL]  = L_ * g_g_front;
        ch[FR]  = R_ * g_g_front;
        ch[CEN] = mid * g_g_center;
        ch[LFE] = mid * g_g_lfe;
        // Traseros: mid retardado + side, en contrafase entre si para dar amplitud
        ch[RL]  = dmid * g_g_rear_mid + dside * g_g_rear_side;
        ch[RR]  = dmid * g_g_rear_mid - dside * g_g_rear_side;
        ch[SL]  = (dmid * g_g_rear_mid + dside * g_g_rear_side) * g_g_side;
        ch[SR]  = (dmid * g_g_rear_mid - dside * g_g_rear_side) * g_g_side;

        int16_t *frame = out + (size_t)i * NCH;
        for (unsigned k = 0; k < NCH; k++) frame[k] = 0;

        for (int lg = 0; lg < NLOG; lg++) {
            int phys = g_map[lg];
            if (phys < 0 || phys >= (int)NCH) continue;
            double v = clampd(ch[lg] * g_master, -1.0, 1.0);
            frame[phys] = (int16_t)(v * 32767.0);
        }
    }
}

// ------------------------------------------------------------- modo sonda

static void mode_probe(void) {
    L("");
    L("=== MODO SONDA ===");
    L("Se emite un tono de %u Hz por UN canal a la vez, %u ms cada uno.",
      g_tone_hz, g_tone_ms);
    L("Anota en que parlante sale cada indice y pasame la lista.");
    L("");

    static int16_t buf[GRAIN * NCH];
    unsigned blocks = (g_tone_ms * RATE) / (GRAIN * 1000u);
    if (blocks == 0) blocks = 1;

    for (unsigned loop = 0; loop < g_probe_loops; loop++) {
        L("--- vuelta %u/%u ---", loop + 1, g_probe_loops);
        for (unsigned c = 0; c < NCH; c++) {
            L("  canal fisico %u  -> escucha de que parlante sale AHORA", c);

            double ph = 0.0, step = 2.0 * M_PI * (double)g_tone_hz / (double)RATE;
            for (unsigned b = 0; b < blocks; b++) {
                for (unsigned i = 0; i < GRAIN; i++) {
                    // rampa de entrada/salida corta para no castigar los parlantes
                    double env = 1.0;
                    unsigned pos = b * GRAIN + i, total = blocks * GRAIN;
                    unsigned ramp = RATE / 100;
                    if (pos < ramp)               env = (double)pos / ramp;
                    else if (pos > total - ramp)  env = (double)(total - pos) / ramp;

                    int16_t v = (int16_t)(sin(ph) * env * 0.35 * 32767.0);
                    ph += step;
                    int16_t *f = buf + (size_t)i * NCH;
                    for (unsigned k = 0; k < NCH; k++) f[k] = 0;
                    f[c] = v;
                }
                ao_output(g_port, buf);
            }

            // silencio entre canales
            memset(buf, 0, sizeof buf);
            for (unsigned b = 0; b < (RATE / GRAIN) / 2; b++) ao_output(g_port, buf);
        }
    }
    L("");
    L("=== fin de la sonda ===");
    L("Pasame el orden que escuchaste y lo fijo en %s", CFG_);
}

// --------------------------------------------------------------- modo wav

// WAV minimo: 48 kHz, 16 bit, 2 canales, PCM sin comprimir.
static int wav_open(const char *path, FILE **out, uint32_t *data_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;

    char riff[12];
    if (fread(riff, 1, 12, f) != 12 || memcmp(riff, "RIFF", 4) || memcmp(riff + 8, "WAVE", 4)) {
        fclose(f); return 0;
    }

    uint16_t ch = 0, bits = 0;
    uint32_t rate = 0;
    for (;;) {
        char id[4]; uint32_t sz;
        if (fread(id, 1, 4, f) != 4 || fread(&sz, 4, 1, f) != 1) { fclose(f); return 0; }

        if (!memcmp(id, "fmt ", 4)) {
            uint8_t fmt[16];
            if (sz < 16 || fread(fmt, 1, 16, f) != 16) { fclose(f); return 0; }
            memcpy(&ch,   fmt + 2,  2);
            memcpy(&rate, fmt + 4,  4);
            memcpy(&bits, fmt + 14, 2);
            if (sz > 16) fseek(f, (long)(sz - 16), SEEK_CUR);
        } else if (!memcmp(id, "data", 4)) {
            if (ch != 2 || bits != 16 || rate != RATE) {
                L("  saltado (necesita 48 kHz/16 bit/estereo, tiene %u Hz/%u bit/%u ch): %s",
                  rate, bits, ch, path);
                fclose(f); return 0;
            }
            *out = f; *data_len = sz;
            return 1;
        } else {
            fseek(f, (long)((sz + 1) & ~1u), SEEK_CUR);
        }
    }
}

static void play_wav(const char *path) {
    FILE *f = NULL; uint32_t left = 0;
    if (!wav_open(path, &f, &left)) return;

    L("  reproduciendo: %s", path);
    static int16_t pcm[GRAIN * 2];
    static float   fl[GRAIN], fr[GRAIN];
    static int16_t out[GRAIN * NCH];

    while (left > 0) {
        size_t want = GRAIN * 2 * sizeof(int16_t);
        if (want > left) want = left;
        size_t got = fread(pcm, 1, want, f);
        if (got == 0) break;
        left -= (uint32_t)got;

        unsigned frames = (unsigned)(got / (2 * sizeof(int16_t)));
        for (unsigned i = 0; i < frames; i++) {
            fl[i] = pcm[i * 2]     / 32768.0f;
            fr[i] = pcm[i * 2 + 1] / 32768.0f;
        }
        for (unsigned i = frames; i < GRAIN; i++) { fl[i] = 0; fr[i] = 0; }

        upmix_block(fl, fr, out, GRAIN);
        ao_output(g_port, out);
    }
    fclose(f);
}

static void mode_wav(void) {
    L("");
    L("=== MODO WAV ===");
    L("Pone la radio del juego en Off para no escuchar las dos cosas.");

    char dir[96];
    const char *roots[2];
    int nroots = 0;
    if (g_usb[0]) { snprintf(dir, sizeof dir, "%s/surround", g_usb); roots[nroots++] = dir; }
    roots[nroots++] = DIR_ "/music";

    for (;;) {
        int played = 0;
        for (int r = 0; r < nroots; r++) {
            DIR *d = opendir(roots[r]);
            if (!d) continue;
            L("  carpeta: %s", roots[r]);
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                const char *n = e->d_name;
                size_t ln = strlen(n);
                if (ln < 5) continue;
                if (strcasecmp(n + ln - 4, ".wav") != 0) continue;
                char full[256];
                snprintf(full, sizeof full, "%s/%s", roots[r], n);
                play_wav(full);
                played = 1;
            }
            closedir(d);
        }
        if (!played) {
            L("  sin WAV de 48 kHz/16 bit/estereo. Pone archivos en %s/surround o %s/music",
              g_usb[0] ? g_usb : "USB", DIR_);
            sleep_ms(5000);
        }
    }
}

// -------------------------------------------------- lectura del juego (modo game)

static int rd(intptr_t va, void *dst, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    size_t off = 0;
    while (off < n) {
        intptr_t a = va + off;
        size_t k = n - off, to_page = 4096 - (size_t)(a & 4095);
        if (k > to_page) k = to_page;
        if (mdbg_copyout(g_pid, a, d + off, k) != 0 &&
            kernel_proc_copyout(g_pid, a, d + off, k) != 0) return 0;
        off += k;
    }
    return 1;
}

static int rd64(intptr_t va, uint64_t *o) { return rd(va, o, 8); }
static int rd16(intptr_t va, uint16_t *o) { return rd(va, o, 2); }

int sceKernelGetAppInfo(pid_t pid, void *info);

static int title_of(pid_t pid, char *out) {
    uint8_t info[0x100];
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info) != 0) return 0;
    for (size_t i = 0; i + 9 <= sizeof info; i++) {
        int ok = 1;
        for (int k = 0; k < 4; k++) if (info[i+k] < 'A' || info[i+k] > 'Z') { ok = 0; break; }
        if (!ok) continue;
        for (int k = 4; k < 9; k++) if (info[i+k] < '0' || info[i+k] > '9') { ok = 0; break; }
        if (!ok) continue;
        memcpy(out, info + i, 9); out[9] = 0; return 1;
    }
    return 0;
}

static pid_t find_game(void) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz == 0) return -1;
    uint8_t *buf = malloc(sz);
    if (!buf) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0) != 0) { free(buf); return -1; }

    pid_t found = -1;
    for (size_t off = 0; off < sz; ) {
        struct kinfo_proc *ki = (struct kinfo_proc *)(buf + off);
        if (ki->ki_structsize == 0) break;
        off += ki->ki_structsize;
        if (ki->ki_pid <= 0 || strncmp(ki->ki_comm, "eboot.bin", 9)) continue;
        char tid[16];
        if (title_of(ki->ki_pid, tid) && !strcmp(tid, TITLE)) { found = ki->ki_pid; break; }
    }
    free(buf);
    return found;
}

// Busca el wave player de radio: 2 canales y estacion distinta de 0xffff.
static int find_radio_wp(intptr_t lo, intptr_t hi, intptr_t *wp_out, uint16_t *bi) {
    enum { CH = 1u << 20 };
    uint8_t *buf = malloc(CH);
    if (!buf) return 0;

    g_nwp = 0;
    for (intptr_t a = lo; a < hi && g_nwp < MAX_WP; a += CH) {
        size_t n = (size_t)((hi - a) < (intptr_t)CH ? (hi - a) : (intptr_t)CH);
        if (!rd(a, buf, n)) continue;
        for (size_t i = 0; i + 8 <= n; i += 8) {
            uint64_t q; memcpy(&q, buf + i, 8);
            if (q == (uint64_t)g_vtable_va && g_nwp < MAX_WP) g_wp[g_nwp++] = a + (intptr_t)i;
        }
    }
    free(buf);

    for (int i = 0; i < g_nwp; i++) {
        uint16_t ch = 0, st = 0;
        if (!rd16(g_wp[i] + OFF_WP_CH, &ch) || ch != 2) continue;
        if (!rd16(g_wp[i] + OFF_WP_STATION, &st) || st == STATION_NONE) continue;
        if (!rd16(g_wp[i] + OFF_WP_CHTAB, &bi[0]) ||
            !rd16(g_wp[i] + OFF_WP_CHTAB + 2, &bi[1])) continue;
        *wp_out = g_wp[i];
        L("  radio encontrada @ %#lx: estacion %u, buffers %u/%u",
          (unsigned long)g_wp[i], st, bi[0], bi[1]);
        return 1;
    }
    return 0;
}

static void mode_game(void) {
    L("");
    L("=== MODO GAME (EXPERIMENTAL) ===");
    L("El mixer del juego produce un bloque cada 5.33 ms. Leyendolo desde");
    L("afuera no hay precision de muestra: esperar cortes y chasquidos.");
    L("Si suena mal, no es tu sistema: es esta limitacion. Usa mode=wav.");

    for (;;) {
        g_pid = find_game();
        if (g_pid <= 0) { sleep_ms(1000); continue; }

        uint32_t h = 0;
        if (kernel_dynlib_handle(g_pid, "eboot.bin", &h) != 0) { sleep_ms(1000); continue; }
        g_base = kernel_dynlib_mapbase_addr(g_pid, h);
        if (!g_base) { sleep_ms(1000); continue; }
        g_vtable_va = g_base + RVA_WP_VTABLE;

        uint64_t mixer = 0, pool = 0;
        if (!rd64(g_base + RVA_MIXER, &mixer) || !mixer ||
            !rd64((intptr_t)mixer + OFF_MIXER_POOL, &pool) || !pool) {
            L("  sin pool del mixer; reintento"); sleep_ms(2000); continue;
        }
        g_pool = (intptr_t)pool;

        intptr_t lo = g_pool > (intptr_t)g_scan_back ? g_pool - (intptr_t)g_scan_back : 0x10000;
        intptr_t hi = g_pool + (intptr_t)g_scan_fwd;

        intptr_t wp = 0; uint16_t bi[2] = { 0, 0 };
        if (!find_radio_wp(lo, hi, &wp, bi)) {
            L("  radio no activa; entra a un vehiculo y prendela");
            sleep_ms(g_period_ms); continue;
        }

        static float fl[GRAIN], fr[GRAIN];
        static int16_t out[GRAIN * NCH];
        intptr_t b0 = g_pool + (intptr_t)bi[0] * POOL_STRIDE;
        intptr_t b1 = g_pool + (intptr_t)bi[1] * POOL_STRIDE;

        // Seguir mientras el objeto siga siendo la misma radio
        for (;;) {
            uint16_t ch = 0, st = 0;
            uint64_t q = 0;
            if (!rd64(wp, &q) || q != (uint64_t)g_vtable_va) break;
            if (!rd16(wp + OFF_WP_CH, &ch) || ch != 2) break;
            if (!rd16(wp + OFF_WP_STATION, &st) || st == STATION_NONE) break;

            if (rd(b0, fl, sizeof fl) && rd(b1, fr, sizeof fr)) {
                upmix_block(fl, fr, out, GRAIN);
                ao_output(g_port, out);
            } else {
                sleep_ms(5);
            }
        }
        L("  la radio dejo de estar activa; vuelvo a buscar");
    }
}

// ------------------------------------------------------------------- config

static void parse_map(const char *v) {
    int tmp[NLOG], n = 0;
    const char *p = v;
    while (*p && n < NLOG) {
        char *end;
        long x = strtol(p, &end, 10);
        if (end == p) break;
        tmp[n++] = (int)x;
        p = end;
        while (*p == ',' || *p == ' ') p++;
    }
    if (n == NLOG) for (int i = 0; i < NLOG; i++) g_map[i] = tmp[i];
}

static void load_cfg(void) {
    FILE *f = fopen(CFG_, "r");
    if (!f) return;
    char k[64], v[96], line[200];
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "%63[^=]=%95[^\n]", k, v) != 2) continue;
        if      (!strcmp(k, "mode"))       snprintf(g_mode, sizeof g_mode, "%s", v);
        else if (!strcmp(k, "map"))        parse_map(v);
        else if (!strcmp(k, "g_front"))    g_g_front     = atof(v);
        else if (!strcmp(k, "g_center"))   g_g_center    = atof(v);
        else if (!strcmp(k, "g_lfe"))      g_g_lfe       = atof(v);
        else if (!strcmp(k, "g_rear_mid")) g_g_rear_mid  = atof(v);
        else if (!strcmp(k, "g_rear_side"))g_g_rear_side = atof(v);
        else if (!strcmp(k, "g_side"))     g_g_side      = atof(v);
        else if (!strcmp(k, "rear_ms"))    g_rear_ms     = (unsigned)atoi(v);
        else if (!strcmp(k, "master"))     g_master      = atof(v);
        else if (!strcmp(k, "tone_ms"))    g_tone_ms     = (unsigned)atoi(v);
        else if (!strcmp(k, "tone_hz"))    g_tone_hz     = (unsigned)atoi(v);
        else if (!strcmp(k, "probe_loops"))g_probe_loops = (unsigned)atoi(v);
        else if (!strcmp(k, "period_ms"))  g_period_ms   = (unsigned)atoi(v);
        else if (!strcmp(k, "scan_back"))  g_scan_back   = strtoul(v, NULL, 0);
        else if (!strcmp(k, "scan_fwd"))   g_scan_fwd    = strtoul(v, NULL, 0);
    }
    fclose(f);
}

static void write_default_cfg(void) {
    if (fopen(CFG_, "r")) return;              // ya existe, no pisarlo
    FILE *f = fopen(CFG_, "w");
    if (!f) return;
    fprintf(f,
      "# radio-surround\n"
      "# modo: probe (sonda de canales) | wav (musica propia) | game (radio del juego, experimental)\n"
      "mode=probe\n"
      "\n"
      "# Mapa canal logico -> indice fisico del puerto de 8.\n"
      "# Orden: FL,FR,CENTRO,LFE,TRAS_IZQ,TRAS_DER,LAT_IZQ,LAT_DER\n"
      "# Corregilo con lo que escuches en mode=probe.\n"
      "map=0,1,2,3,4,5,6,7\n"
      "\n"
      "g_front=1.0\n"
      "g_center=0.0\n"
      "g_lfe=0.0\n"
      "g_rear_mid=0.5\n"
      "g_rear_side=0.45\n"
      "g_side=0.0\n"
      "rear_ms=18\n"
      "master=0.9\n"
      "\n"
      "tone_ms=1500\n"
      "tone_hz=440\n"
      "probe_loops=2\n");
    fclose(f);
}

// --------------------------------------------------------------------- main

int main(void) {
    if (!lock_instance()) return 0;

    mkdir(DIR_, 0777);
    mkdir(DIR_ "/music", 0777);
    write_default_cfg();
    load_cfg();

    g_log = fopen(LOG_, "w");
    if (!g_log) return 1;

    L("=== radio-surround ===");
    L("modo: %s", g_mode);
    L("mapa de canales: %d,%d,%d,%d,%d,%d,%d,%d",
      g_map[0], g_map[1], g_map[2], g_map[3], g_map[4], g_map[5], g_map[6], g_map[7]);

    find_usb();
    if (g_usb[0]) L("USB en %s", g_usb);
    else          L("sin USB escribible");

    int r = audio_open();
    if (!r) {
        L("!! no se pudo abrir el puerto de audio. Nada que hacer.");
        fclose(g_log);
        return 1;
    }
    if (r == 2) L("OJO: solo estereo. El upmix va a salir, pero sin canales traseros.");

    if      (!strcmp(g_mode, "probe")) mode_probe();
    else if (!strcmp(g_mode, "wav"))   mode_wav();
    else if (!strcmp(g_mode, "game"))  mode_game();
    else {
        L("!! modo desconocido '%s'. Use probe, wav o game.", g_mode);
    }

    audio_close();
    L("=== fin ===");
    fclose(g_log);
    return 0;
}
