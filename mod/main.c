// SPDX-License-Identifier: GPL-3.0-or-later
//
// radio-surround: la radio del auto de GTA VI por todos los parlantes.
//
// Este payload NO saca audio: un proceso suelto no tiene cupo de audio
// (VI-Patch, src/radio/svc/vi_radio_svc.c). Lo que hace es instalar dentro del
// juego, que si lo tiene, dos piezas (mod/ingame/ingame.c):
//   - un hook en el slot 0 de la vtable del wave player de radio que copia el
//     estereo de la emisora sintonizada a un anillo;
//   - un hilo propio que abre un puerto float de 8 canales y saca centro y
//     traseros (modo "sumar": los frontales siguen siendo los del juego).
//
// Para meter codigo en el juego sin frenarlo usa la tecnica de radio305-ps5
// (ZackBeal, GPL-3.0): un bootstrap de un solo uso hace que el propio hilo de
// audio del juego llame a su mmap (mod/ingame/boot.s, copiado sin cambios).
//
// Despues queda vigilando: cada 20 ms lee con mdbg si hay vehiculo y que emisora
// esta sintonizada, y renueva el permiso del hook. Si este proceso muere, el hook
// deja de capturar solo a los pocos segundos y el juego suena como siempre.
//
// Archivos en /data/radio-surround: config.txt (se relee en vivo), surround.log
// y estado.txt (contadores, cada segundo). El menu web los muestra (y los de la app).

#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <time.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#include "ingame/state.h"
#include "ingame/boot_bin.h"
#include "ingame_bin.h"
#include "web.h"
#include "duck.h"

#define BUILD      __DATE__ " " __TIME__
#define TITLE      "PPSA38500"
#define DIR_       "/data/radio-surround"
#define DIR_APP_   "/data/surround-test"      // la app Surround Test: el menu tambien muestra sus archivos
#define LOG_       DIR_ "/surround.log"
#define LOG_OLD    DIR_ "/surround.prev.log"
#define CFG_       DIR_ "/config.txt"
#define STATUS_    DIR_ "/estado.txt"
#define MIXDUMP_   DIR_ "/mezcla.bin"
#define LOCK_PORT  47995
#define WEB_PORT   8080

// ------------------------------------------------- GTA VI PPSA38500 01.002.001
// Offsets relativos al modulo, del export de firmas de radio305
// (src/game/sigs/PPSA38500-01.002.001.txt), verificados en consola por ellos.
#define RVA_WP_VTABLE   0xA395598ull   // wave_player_vtable: slot 0 = GenerateFrame
#define RVA_WP_GENERATE 0x6049F0ull    // wave_player_generate
#define RVA_MIXER       0xDD42B98ull   // mixer
#define OFF_MIXER_POOL  0x28u          // mixer.pool
#define RVA_RADIO_MGR   0xDCEC6C0ull   // radio_mgr
#define OFF_TUNED       0xF68u         // radio_mgr.tuned (puntero a la emisora)
#define OFF_VEHICLE     0xF98u         // radio_mgr.vehicle
#define OFF_RADIO_ON    0x1008u        // radio encendida (diag de radio305; confirmado en consola el 24/12/2026)
#define OFF_STATION_ID  0x8u           // emisora +0x8: u16 sound id
#define OFF_WP_SOUND    0x34u          // wave_player.sound_id
#define RVA_BSS_END     0xE7C54E8ull   // image.bss_end
#define RVA_GOT_MPROT   0xA3EA9A8ull   // import.sceKernelMprotect
#define RVA_GOT_ERROR   0xA3EA5F0ull   // import.__error

// check.X=Y: el qword en modulo+X tiene que valer modulo+Y (vtables del juego).
static const uint64_t k_checks[][2] = {
    {0xa2ee5a8, 0x48fb950}, {0xa2ee5b0, 0x36e3410}, {0xa2ee5c8, 0x49014c0}, {0xa2ee5d0, 0x49014d0},
    {0xa398c50, 0x854e9f0}, {0xa398c58, 0x2f2490},  {0xa398c60, 0xc87970},  {0xa398c78, 0x8540130},
    {0xa3b7d20, 0x8bcdba0}, {0xa3b7d28, 0x8bcdbb0}, {0xa3b7d30, 0x8bcdbe0}, {0xa3b7d38, 0x11550},
    {0xa331668, 0x1cb5ed0}, {0xa331670, 0x1cb5e20}, {0xa331678, 0x12d0},    {0xa331680, 0x12d0},
    {0xa3e5c50, 0x1a19f10}, {0xa3e5c58, 0x8cf9750}, {0xa3e5c60, 0x1a1afd0}, {0xa3e5c68, 0x51dffc0},
    {0xa3955a0, 0x83732c0}, {0xa3955a8, 0x83767f0}, {0xa3955b0, 0x8376850}, {0xa3955b8, 0x8377500},
};
#define NCHECKS (sizeof k_checks / sizeof k_checks[0])

// NIDs (sha1 del nombre + sufijo, verificados contra los de radio305)
#define NID_MMAP          "BPE9s9vQQXo"
#define NID_MPROTECT      "vSMAm3cxYTY"
#define NID_ERROR         "9BcDykPmo1I"
#define NID_PTHREAD_CREATE "6UgtwV+0zb4"
#define NID_USLEEP        "1jfXLRVzisc"
#define NID_AO_INIT       "JfEPXVxhFqA"
#define NID_AO_OPEN       "ekNvsT22rsY"
#define NID_AO_OUTPUT     "QOQtbeDqsT4"
#define NID_AO_CLOSE      "s1--uE9mBFw"

// Huecos para el bootstrap (cola del bss, como radio305) y lugares para el bloque.
// radio305 usa los 4 primeros bloques despues del bss; nosotros los 4 siguientes,
// asi pueden convivir.
// Los mismos huecos que radio305 pero en orden inverso, para no pisarnos si arrancan a la vez.
static const uint64_t k_gap_off[] = {0x1D00, 0x1B00, 0x300, 0xA00, 0x600, 0x800};
#define NGAPS (sizeof k_gap_off / sizeof k_gap_off[0])
#define NBLOCKS 4
#define BLOCK_FIRST 4

#define LEASE_CALLS 60000u   // ~2-5 s de llamadas al slot sin renovar = dejar de capturar

int sceKernelGetAppInfo(pid_t pid, void *info);

typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

// ---------------------------------------------------------------------- log

static int g_log = -1;
static double g_t0;

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void L(const char *fmt, ...) {
    char buf[600];
    int n = snprintf(buf, sizeof buf, "[%9.3f] ", now_s() - g_t0);
    va_list a;
    va_start(a, fmt);
    n += vsnprintf(buf + n, sizeof buf - n - 1, fmt, a);
    va_end(a);
    if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
    buf[n++] = '\n';
    if (g_log >= 0) write(g_log, buf, n);
}

static void notify(const char *fmt, ...) {
    notify_request_t req;
    memset(&req, 0, sizeof req);
    va_list a;
    va_start(a, fmt);
    vsnprintf(req.message, sizeof req.message, fmt, a);
    va_end(a);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
    L("aviso: %s", req.message);
}

static void sleep_s(double s) { usleep((useconds_t)(s * 1e6)); }

// ------------------------------------------------------------ memoria del juego

static pid_t g_pid = -1;
static uint64_t g_base;

static int all_are(const uint8_t *p, uint8_t v, size_t n) {
    for (size_t i = 0; i < n; i++) if (p[i] != v) return 0;
    return 1;
}

// Un tramo dentro de una pagina. 1 = leido, 0 = la direccion no se puede leer,
// -1 = mdbg no esta disponible.
// OJO: mdbg_copyout del SDK devuelve 0 (exito) aunque no haya leido NADA, por ejemplo
// cuando el juego ya murio (crt/mdbg.c: sale del bucle si res.len == 0). Asi el mod se
// quedaba horas "mirando" un juego cerrado. Por eso se llena antes con un valor testigo.
static int rd_page(uint64_t va, uint8_t *d, size_t k) {
    memset(d, 0xA5, k);
    if (mdbg_copyout(g_pid, va, d, k) != 0) return -1;
    if (!all_are(d, 0xA5, k)) return 1;
    memset(d, 0x5A, k);
    if (mdbg_copyout(g_pid, va, d, k) != 0) return -1;
    if (!all_are(d, 0x5A, k)) return 1;
    memset(d, 0, k);
    return 0;
}

// mdbg primero, despues el camino del SDK. Nunca un rango que cruce una pagina
// de 4 KiB (radio305: el fallback del SDK se pasa del buffer si no). El fallback
// recorre las tablas de paginas del juego: solo si mdbg no anda, nunca porque la
// direccion no exista (con el juego muriendo, eso puede colgar la consola).
static int rd_ex(uint64_t va, void *dst, size_t n, int fallback) {
    uint8_t *d = dst;
    for (size_t off = 0; off < n;) {
        uint64_t a = va + off;
        size_t k = n - off, room = 4096 - (a & 4095);
        if (k > room) k = room;
        const int r = rd_page(a, d + off, k);
        if (r == 0 || (r < 0 && (!fallback || kernel_proc_copyout(g_pid, (intptr_t)a, d + off, k) != 0))) {
            memset(d + off, 0, n - off);
            return 0;
        }
        off += k;
    }
    return 1;
}
static int rd(uint64_t va, void *dst, size_t n) { return rd_ex(va, dst, n, 1); }
static int wr(uint64_t va, const void *src, size_t n) {
    const uint8_t *s = src;
    for (size_t off = 0; off < n;) {
        uint64_t a = va + off;
        size_t k = n - off, room = 4096 - (a & 4095);
        if (k > room) k = room;
        if (mdbg_copyin(g_pid, s + off, a, k) != 0 && kernel_proc_copyin(g_pid, s + off, (intptr_t)a, k) != 0)
            return 0;
        off += k;
    }
    return 1;
}
static int rd64(uint64_t va, uint64_t *o) { return rd(va, o, 8); }

static int title_of(pid_t pid, char *out) {
    uint8_t info[0x100];
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info) != 0) return 0;
    for (size_t i = 0; i + 9 <= sizeof info; i++) {
        int ok = 1;
        for (int k = 0; k < 4 && ok; k++) ok = info[i + k] >= 'A' && info[i + k] <= 'Z';
        for (int k = 4; k < 9 && ok; k++) ok = info[i + k] >= '0' && info[i + k] <= '9';
        if (!ok) continue;
        memcpy(out, info + i, 9);
        out[9] = 0;
        return 1;
    }
    return 0;
}

// El proceso del juego. Si hay mas de uno (el que se cayo puede tardar en irse), el
// mas nuevo; los que estan saliendo no cuentan.
static pid_t find_game(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz == 0) return -1;
    sz += 16 * sizeof(struct kinfo_proc);   // por si nace algun proceso en el medio
    uint8_t *buf = malloc(sz);
    if (!buf) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0) != 0) { free(buf); return -1; }
    pid_t found = -1;
    struct timeval best = {0, 0};
    for (size_t off = 0; off < sz;) {
        struct kinfo_proc *ki = (struct kinfo_proc *)(buf + off);
        if (ki->ki_structsize <= 0) break;
        off += ki->ki_structsize;
        if (ki->ki_pid <= 0 || strncmp(ki->ki_comm, "eboot.bin", 9)) continue;
        char tid[16];
        if (ki->ki_stat == 5 /* SZOMB */ || (ki->ki_flag & 0x2000 /* P_WEXIT */)) continue;
        if (!title_of(ki->ki_pid, tid) || strcmp(tid, TITLE)) continue;
        const struct timeval t = ki->ki_start;
        const int newer = t.tv_sec != best.tv_sec ? t.tv_sec > best.tv_sec
                        : t.tv_usec != best.tv_usec ? t.tv_usec > best.tv_usec : ki->ki_pid > found;
        if (found < 0 || newer) found = ki->ki_pid, best = t;
    }
    free(buf);
    return found;
}

static uint64_t lib_sym(const char *const *libs, const char *nid) {
    for (int i = 0; libs[i]; i++) {
        uint32_t h = 0;
        if (kernel_dynlib_handle(g_pid, libs[i], &h) == 0) return (uint64_t)kernel_dynlib_resolve(g_pid, h, nid);
    }
    return 0;
}
static const char *const k_libkernel[] = {"libkernel.sprx", "libkernel_web.sprx", "libkernel_sys.sprx", NULL};
static const char *const k_libaudio[] = {"libSceAudioOut.sprx", NULL};

// ------------------------------------------------------------------- config

#define CFG_VERSION 3   // sube cuando cambian los valores por defecto: la config vieja se reescribe

#define VOL_DEFAULT 60  // el volumen predeterminado del mod

struct cfg {
    uint32_t mode, mix, chime_ms, delay_ms, latency_ms, need_radio_on, off;
    uint32_t volume;       // 0..100, el numero del menu
    uint32_t dyn;          // volumen dinamico: 1 = bajar cuando el juego baja la radio (dialogos, locutor)
    uint32_t dialog;       // 0..200 %: cuanto bajar (100 = igual que el juego)
    float gain[RS_NCH];
    uint32_t map[RS_NCH];
};
static struct cfg g_cfg;
static time_t g_cfg_mtime;

static void cfg_defaults(struct cfg *c) {
    memset(c, 0, sizeof *c);
    c->mode = RS_MODE_SUMAR;
    c->mix = RS_MIX_TODOS;          // el que mejor sono en la app
    c->chime_ms = 400, c->delay_ms = 0, c->latency_ms = 13;
    c->volume = VOL_DEFAULT, c->dyn = 1, c->dialog = 100;
    c->need_radio_on = 1;
    const float g[RS_NCH] = {1.0f, 1.0f, 0.8f, 0.0f, 0.9f, 0.9f, 0.9f, 0.9f};
    for (unsigned k = 0; k < RS_NCH; k++) c->gain[k] = g[k], c->map[k] = k;
}

// De 0..100 a ganancia. Cuadratica, como un control de volumen comun: 100 = la radio
// tal cual la da el juego, 60 = -9 dB, 50 = -12 dB, 25 = -24 dB.
static float vol_gain(uint32_t v) { return (float)v * (float)v / 10000.0f; }

static float clampf(float v, float lo, float hi) { return v >= hi ? hi : v > lo ? v : lo; }   // NaN = lo

// Una clave de config.txt o del menu web. Devuelve 1 si la conoce.
static int cfg_set(struct cfg *c, const char *k, const char *v) {
    float f = (float)atof(v);
    if (!strcmp(k, "modo")) c->mode = !strncasecmp(v, "reemplazar", 10) ? RS_MODE_REEMPLAZAR : RS_MODE_SUMAR;
    else if (!strcmp(k, "mezcla")) c->mix = !strncasecmp(v, "envolvente", 10) ? RS_MIX_ENVOLVENTE : RS_MIX_TODOS;
    else if (!strcmp(k, "volumen")) c->volume = (uint32_t)(clampf(f, 0, 100) + 0.5f);
    else if (!strcmp(k, "dinamico")) c->dyn = atoi(v) != 0;
    else if (!strcmp(k, "dialogos")) c->dialog = (uint32_t)clampf(f, 0, 200);
    else if (!strcmp(k, "frontales")) c->gain[RS_FL] = c->gain[RS_FR] = clampf(f, 0, 2);
    else if (!strcmp(k, "centro")) c->gain[RS_C] = clampf(f, 0, 2);
    else if (!strcmp(k, "lfe")) c->gain[RS_LFE] = clampf(f, 0, 2);
    else if (!strcmp(k, "laterales")) c->gain[RS_SL] = c->gain[RS_SR] = clampf(f, 0, 2);
    else if (!strcmp(k, "traseros")) c->gain[RS_BL] = c->gain[RS_BR] = clampf(f, 0, 2);
    else if (!strcmp(k, "retardo_ms")) c->delay_ms = (uint32_t)clampf(f, 0, 60);
    else if (!strcmp(k, "latencia_ms")) c->latency_ms = (uint32_t)clampf(f, 6, 80);
    else if (!strcmp(k, "tono_ms")) c->chime_ms = (uint32_t)clampf(f, 0, 3000);
    else if (!strcmp(k, "exigir_radio")) c->need_radio_on = atoi(v) != 0;
    else if (!strcmp(k, "apagar")) c->off = atoi(v) != 0;
    else if (!strcmp(k, "mapa")) {
        uint32_t m[RS_NCH];
        unsigned n = 0;
        for (const char *p = v; *p && n < RS_NCH;) {
            while (*p == ' ' || *p == ',') p++;
            if (*p < '0' || *p > '7') break;
            m[n++] = (uint32_t)(*p - '0');
            p++;
        }
        if (n == RS_NCH) memcpy(c->map, m, sizeof m);
        else L("config: mapa invalido (hacen falta 8 indices de 0 a 7): %s", v);
    } else return 0;
    return 1;
}

// Devuelve la version de la config (0 si no la dice).
static int cfg_parse(struct cfg *c, char *text) {
    int ver = 0;
    for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        while (*line == ' ' || *line == '\t') line++;
        if (*line == '#' || !*line) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        if (!strcmp(line, "version")) ver = atoi(eq + 1);
        else cfg_set(c, line, eq + 1);
    }
    return ver;
}

static void cfg_log(const char *why) {
    const struct cfg *c = &g_cfg;
    L("config (%s): modo %s, mezcla %s, volumen %u, dinamico %u (dialogos %u%%), ganancias %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f, "
      "retardo %u ms, latencia %u ms, tono %u ms, mapa %u%u%u%u%u%u%u%u, exigir_radio %u, apagar %u",
      why, c->mode == RS_MODE_REEMPLAZAR ? "reemplazar" : "sumar", c->mix == RS_MIX_TODOS ? "todos" : "envolvente",
      c->volume, c->dyn, c->dialog, c->gain[0], c->gain[1], c->gain[2], c->gain[3], c->gain[4], c->gain[5], c->gain[6], c->gain[7],
      c->delay_ms, c->latency_ms, c->chime_ms, c->map[0], c->map[1], c->map[2], c->map[3], c->map[4], c->map[5],
      c->map[6], c->map[7], c->need_radio_on, c->off);
}

// Escribe config.txt con los valores actuales (el menu web guarda solo).
static void cfg_save(void) {
    const struct cfg *c = &g_cfg;
    char b[2048];
    int n = snprintf(b, sizeof b,
        "# radio-surround. Se cambia desde el menu web (http://IP-DE-LA-PS5:8080) o a mano:\n"
        "# se relee sola cada 2 segundos.\n"
        "version=%d\n"
        "\n"
        "# sumar: el juego saca los frontales (con su volumen, pausa y ducking) y el\n"
        "#        mod agrega centro y traseros.\n"
        "# reemplazar: se silencia la radio del juego y el mod saca todos los canales.\n"
        "modo=%s\n"
        "# todos: L y R tal cual en los traseros. envolvente: mid +- side (mas abierto).\n"
        "mezcla=%s\n"
        "\n"
        "# Volumen general del mod, de 0 a 100.\n"
        "volumen=%u\n"
        "# Volumen dinamico: 1 = bajar la musica cuando habla un acompanante o el locutor.\n"
        "dinamico=%u\n"
        "# Cuanto bajarla, en %%:\n"
        "# 0 = nada, 100 = lo mismo que el juego, 200 = el doble.\n"
        "dialogos=%u\n"
        "\n"
        "# Ganancia por grupo de parlantes, de 0 a 2.\n"
        "frontales=%.2f\ncentro=%.2f\nlfe=%.2f\nlaterales=%.2f\ntraseros=%.2f\n"
        "\n"
        "# Retardo extra de los traseros (0 = ninguno). Si se oye eco, bajalo.\n"
        "retardo_ms=%u\n"
        "# Audio que se junta antes de sonar: menos = menos atraso; si hay cortes, subilo.\n"
        "latencia_ms=%u\n"
        "\n"
        "# Tono de prueba por los traseros al abrir el puerto (0 = sin tono).\n"
        "tono_ms=%u\n"
        "\n"
        "# Canal logico -> indice fisico. Orden: FL,FR,C,LFE,SL,SR,BL,BR\n"
        "mapa=%u,%u,%u,%u,%u,%u,%u,%u\n"
        "\n"
        "# 1 = sonar solo con la radio encendida (con 0 suena sola al rato de apagarla).\n"
        "exigir_radio=%u\n"
        "# 1 = apagar el mod (el juego vuelve a sonar normal).\n"
        "apagar=%u\n",
        CFG_VERSION, c->mode == RS_MODE_REEMPLAZAR ? "reemplazar" : "sumar",
        c->mix == RS_MIX_TODOS ? "todos" : "envolvente", c->volume, c->dyn, c->dialog, c->gain[RS_FL], c->gain[RS_C],
        c->gain[RS_LFE], c->gain[RS_SL], c->gain[RS_BL], c->delay_ms, c->latency_ms, c->chime_ms, c->map[0],
        c->map[1], c->map[2], c->map[3], c->map[4], c->map[5], c->map[6], c->map[7], c->need_radio_on, c->off);
    int fd = open(CFG_ ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) { L("config: no se pudo escribir (%d)", errno); return; }
    write(fd, b, (size_t)n);
    close(fd);
    rename(CFG_ ".tmp", CFG_);
    struct stat sb;
    if (stat(CFG_, &sb) == 0) g_cfg_mtime = sb.st_mtime;   // no releer lo que acabamos de escribir
}

// Devuelve 1 si la config cambio (o es la primera vez).
static int cfg_load(void) {
    struct stat sb;
    if (stat(CFG_, &sb) != 0) {
        if (g_cfg_mtime == 0) cfg_defaults(&g_cfg);
        cfg_save();
        L("config: no existia, escribi %s con los valores por defecto", CFG_);
        if (g_cfg_mtime == 0) g_cfg_mtime = 1;
        return 1;
    }
    if (sb.st_mtime == g_cfg_mtime) return 0;
    g_cfg_mtime = sb.st_mtime;
    struct cfg c;
    cfg_defaults(&c);
    int ver = 0;
    int fd = open(CFG_, O_RDONLY);
    if (fd >= 0) {
        char *buf = calloc(1, 8192);
        if (buf) {
            read(fd, buf, 8191);
            ver = cfg_parse(&c, buf);
            free(buf);
        }
        close(fd);
    }
    if (ver < CFG_VERSION) {
        // Config de una version anterior. El volumen cambio de escala (0..100) y la radio
        // encendida paso a ser obligatoria: esos dos toman el valor nuevo. De la v2 se
        // conserva todo lo demas; de la v1, el modo, las ganancias y el mapa.
        struct cfg d;
        cfg_defaults(&d);
        d.mode = c.mode, d.off = c.off;
        if (ver == 2)
            d.mix = c.mix, d.delay_ms = c.delay_ms, d.latency_ms = c.latency_ms, d.chime_ms = c.chime_ms;
        memcpy(d.gain, c.gain, sizeof d.gain);
        memcpy(d.map, c.map, sizeof d.map);
        g_cfg = d;
        cfg_save();
        cfg_log("migrada a la version nueva");
        return 1;
    }
    g_cfg = c;
    cfg_log("leida");
    return 1;
}

// --------------------------------------------------------------- el bloque

#define SVA(field) (g_block + RS_OFF_STATE + offsetof(struct rs_state, field))

static void idle_s(double secs);
static uint64_t g_block;      // VA de nuestro bloque en el juego (0 = sin instalar)

static uint64_t block_for(int i) {
    uint64_t b = ((((RVA_BSS_END + 0x3FFF) & ~0x3FFFull) + 0x3FFFF) & ~0x3FFFFull) + 0x80000;
    return g_base + b + (uint64_t)(BLOCK_FIRST + i) * RS_BLOCK_SIZE;
}

static int is_ours(uint64_t b) {
    char tag[16];
    uint64_t addr = 0;
    return rd(b + RS_OFF_TAG, tag, 8) && !memcmp(tag, RS_TAG, 8) && rd64(b + RS_OFF_TAG + 8, &addr) && addr == b;
}

static int window_free(uint64_t g) {
    uint8_t z[sizeof kBoot];
    if (!rd(g, z, sizeof z)) return 0;
    for (size_t i = 0; i < sizeof z; i++)
        if (z[i]) return 0;
    return 1;
}

// El bootstrap de radio305 (block_mapper.cpp, mapAt): el hilo de audio del juego
// llama a su propio mmap. Devuelve 1 si quedo el bloque, 0 si no (*retry: probar
// de nuevo mas tarde), -1 si el mmap rechazo esa direccion (probar la siguiente).
static int boot_map(uint64_t block, int *retry) {
    *retry = 0;
    const uint64_t fn_mmap = lib_sym(k_libkernel, NID_MMAP);
    const uint64_t fn_mprot = lib_sym(k_libkernel, NID_MPROTECT), fn_err = lib_sym(k_libkernel, NID_ERROR);
    uint64_t got_mprot = 0, got_err = 0;
    rd64(g_base + RVA_GOT_MPROT, &got_mprot);
    rd64(g_base + RVA_GOT_ERROR, &got_err);
    if (!fn_mmap || !fn_mprot || fn_mprot != got_mprot || !fn_err || fn_err != got_err) {
        L("libkernel: mmap %#lx, mprotect %#lx (GOT %#lx), __error %#lx (GOT %#lx): no coinciden con el juego",
          fn_mmap, fn_mprot, got_mprot, fn_err, got_err);
        *retry = 1;
        return 0;
    }
    uint64_t gap = 0;
    const uint64_t bss_end = g_base + RVA_BSS_END, tail_end = (bss_end + 0x3FFF) & ~0x3FFFull;
    for (size_t i = 0; i < NGAPS && !gap; i++) {
        uint64_t g = ((bss_end + 0xFF) & ~0xFFull) + k_gap_off[i];
        if (g >= bss_end && g + 0x100 <= tail_end && window_free(g)) gap = g;
    }
    if (!gap) { L("bootstrap: no hay ningun hueco libre en la cola del bss"); return 0; }

    const uint64_t slot = g_base + RVA_WP_VTABLE;
    uint64_t old = 0;
    if (!rd64(slot, &old) || !old || old == gap) { *retry = 1; L("bootstrap: slot 0 ilegible"); return 0; }
    const int p0 = kernel_get_vmem_protection(g_pid, (intptr_t)gap, sizeof kBoot);
    if (p0 < 0) { L("bootstrap: proteccion del hueco ilegible"); return 0; }
    if (kernel_set_vmem_protection(g_pid, (intptr_t)gap, sizeof kBoot, 7) != 0 ||
        kernel_get_vmem_protection(g_pid, (intptr_t)gap, sizeof kBoot) != 7) {
        kernel_set_vmem_protection(g_pid, (intptr_t)gap, sizeof kBoot, p0);
        L("bootstrap: sin RWX para el hueco (pasa recien arrancado el juego)");
        *retry = 1;
        return 0;
    }
    uint8_t img[sizeof kBoot], back[sizeof kBoot], zero[sizeof kBoot];
    memset(zero, 0, sizeof zero);
    memcpy(img, kBoot, sizeof img);
    const uint64_t blk_size = RS_BLOCK_SIZE;
    memcpy(img + kBootOld, &old, 8);
    memcpy(img + kBootMmap, &fn_mmap, 8);
    memcpy(img + kBootError, &fn_err, 8);
    memcpy(img + kBootBlk, &block, 8);
    memcpy(img + kBootSize, &blk_size, 8);
    if (!wr(gap, img, sizeof img) || !rd(gap, back, sizeof back) || memcmp(back, img, sizeof img)) {
        wr(gap, zero, sizeof zero);
        kernel_set_vmem_protection(g_pid, (intptr_t)gap, sizeof kBoot, p0);
        L("bootstrap: no se pudo escribir");
        *retry = 1;
        return 0;
    }
    L("bootstrap en %#lx (proteccion %d), bloque pedido en %#lx", gap, p0, block);

    const double t0 = now_s();
    wr(slot, &gap, 8);
    uint32_t flag = 0;
    while (now_s() - t0 < 5) {
        rd(gap + kBootFlag, &flag, 4);
        if (flag == 2) break;
        usleep(2000);
    }
    const double took = now_s() - t0;
    uint64_t s8 = 0;
    int restored = 0;
    if (rd64(slot, &s8) && s8 == gap) restored = wr(slot, &old, 8) && rd64(slot, &s8) && s8 == old;

    sleep_s(1);   // que nadie siga adentro del bootstrap
    uint64_t result = 0;
    uint32_t err = 0;
    rd(gap + kBootFlag, &flag, 4);
    rd64(gap + kBootResult, &result);
    rd(gap + kBootErr, &err, 4);
    if (restored && flag != 1) {
        wr(gap, zero, sizeof zero);
        kernel_set_vmem_protection(g_pid, (intptr_t)gap, sizeof kBoot, p0);
    } else {
        L("bootstrap: quedo en su lugar (flag %u, slot %s)", flag, restored ? "restaurado" : "cambiado por otro");
    }
    if (flag == 0) { L("bootstrap: ninguna llamada de audio en 5 s (juego en pausa o cargando?)"); *retry = 1; return 0; }
    L("mmap del juego devolvio %#lx (errno %u) en %.1f ms", result, err, took * 1000);
    if (result != block) return -1;
    if (kernel_set_vmem_protection(g_pid, (intptr_t)block, RS_BLOCK_SIZE, 7) != 0 ||
        kernel_get_vmem_protection(g_pid, (intptr_t)block, RS_BLOCK_SIZE) != 7) {
        L("no se pudo poner el bloque en RWX");
        return 0;
    }
    return 1;
}

static void cfg_to_state(struct rs_state *s, const struct cfg *c) {
    s->enabled = c->off ? 0 : 1;
    s->mode = c->mode;
    s->mix = c->mix;
    s->chime_ms = c->chime_ms;
    s->delay = c->delay_ms * 48u;
    s->latency = c->latency_ms * 48u;
    s->need_radio_on = c->need_radio_on;
    s->master = vol_gain(c->volume);
    memcpy(s->gain, c->gain, sizeof s->gain);
    memcpy(s->map, c->map, sizeof s->map);
}

// Escribe la configuracion en un bloque que ya corre (campo por campo, sin pisar contadores).
static void push_cfg(void) {
    struct rs_state s;
    memset(&s, 0, sizeof s);
    cfg_to_state(&s, &g_cfg);
    wr(SVA(mode), &s.mode, 4);
    wr(SVA(mix), &s.mix, 4);
    wr(SVA(chime_ms), &s.chime_ms, 4);
    wr(SVA(delay), &s.delay, 4);
    wr(SVA(latency), &s.latency, 4);
    wr(SVA(need_radio_on), &s.need_radio_on, 4);
    wr(SVA(master), &s.master, 4);
    wr(SVA(gain), s.gain, sizeof s.gain);
    wr(SVA(map), s.map, sizeof s.map);
    wr(SVA(enabled), &s.enabled, 4);
    uint32_t running = 0, flag = 0, quit_was = 0;
    rd(SVA(running), &running, 4);
    rd(SVA(thr_flag), &flag, 4);
    rd(SVA(quit), &quit_was, 4);   // 1 = lo cerramos nosotros (apagar=1)
    if (g_cfg.off) {
        uint32_t one = 1;
        wr(SVA(quit), &one, 4);   // el hilo cierra el puerto; el hook queda encadenado sin hacer nada
    } else if (!running && (flag == RS_THR_FAILED || (flag == RS_THR_OK && quit_was))) {
        // Se volvio a prender (o el hilo habia fallado): que el hook cree otro hilo.
        uint32_t zero = 0;
        wr(SVA(quit), &zero, 4);
        wr(SVA(thr_flag), &zero, 4);
        L("pido un hilo de salida nuevo (el anterior estaba %s)", flag == RS_THR_FAILED ? "fallado" : "cerrado");
    }
}

static int install(void) {
    const uint64_t slot = g_base + RVA_WP_VTABLE, gen = g_base + RVA_WP_GENERATE;
    uint64_t old = 0;
    if (!rd64(slot, &old) || !old) { L("slot 0 ilegible"); return 0; }

    // 1. un bloque nuestro de una corrida anterior en este mismo proceso del juego
    for (int i = 0; i < NBLOCKS; i++) {
        const uint64_t b = block_for(i);
        if (kernel_get_vmem_protection(g_pid, (intptr_t)b, RS_BLOCK_SIZE) < 0 || !is_ours(b)) continue;
        uint32_t ver = 0, running = 0;
        rd(b + RS_OFF_STATE + offsetof(struct rs_state, version), &ver, 4);
        uint8_t *code = malloc(sizeof kIngame);
        int same = code && rd(b, code, sizeof kIngame) && !memcmp(code, kIngame, sizeof kIngame);
        free(code);
        g_block = b;
        rd(SVA(running), &running, 4);
        if (!same) {
            L("en el juego hay otra version del mod (v%u, hilo %s): reinicia el juego para cargar esta", ver,
              running ? "vivo" : "parado");
            notify("Radio surround: reinicia el juego para cargar la version nueva");
            g_block = 0;
            return -1;
        }
        L("reuso nuestro bloque en %#lx (hilo %s)", b, running ? "vivo" : "parado");
        if (old != b) {
            uint32_t c0 = 0, c1 = 0;
            rd(SVA(calls), &c0, 4);
            sleep_s(0.3);
            rd(SVA(calls), &c1, 4);
            if (c1 == c0) {   // nadie nos llama: volver a ponernos adelante
                wr(SVA(old), &old, 8);
                wr(slot, &b, 8);
                L("slot 0 tenia %#lx: me encadene adelante", old);
            } else {
                L("slot 0 tiene %#lx, que todavia nos llama: me quedo detras", old);
            }
        }
        push_cfg();
        return 1;
    }

    // 2. instalacion nueva
    if (old != gen) L("slot 0 no es GenerateFrame (%#lx, otro mod?): me encadeno adelante", old);
    const uint64_t fn_thread = lib_sym(k_libkernel, NID_PTHREAD_CREATE);
    const uint64_t fn_usleep = lib_sym(k_libkernel, NID_USLEEP);
    const uint64_t fn_init = lib_sym(k_libaudio, NID_AO_INIT), fn_open = lib_sym(k_libaudio, NID_AO_OPEN);
    const uint64_t fn_output = lib_sym(k_libaudio, NID_AO_OUTPUT), fn_close = lib_sym(k_libaudio, NID_AO_CLOSE);
    L("funciones en el juego: scePthreadCreate %#lx, sceKernelUsleep %#lx, sceAudioOutInit %#lx, Open %#lx, "
      "Output %#lx, Close %#lx", fn_thread, fn_usleep, fn_init, fn_open, fn_output, fn_close);
    if (!fn_thread || !fn_open || !fn_output) {
        L("faltan funciones en el proceso del juego: no instalo");
        return 0;
    }

    uint64_t block = 0;
    for (int i = 0; i < NBLOCKS && !block; i++) {
        const uint64_t b = block_for(i);
        if (kernel_get_vmem_protection(g_pid, (intptr_t)b, RS_BLOCK_SIZE) >= 0) {
            L("%#lx ya esta ocupado por otra cosa: no lo uso", b);
            continue;
        }
        int retry = 0;
        int r = boot_map(b, &retry);
        if (r == 1) block = b;
        else if (r == 0) return retry ? 0 : -1;
    }
    if (!block) { L("no hay lugar para el bloque"); return -1; }

    if (sizeof kIngame > RS_CODE_MAX) { L("imagen demasiado grande"); return -1; }
    struct rs_state s;
    memset(&s, 0, sizeof s);
    s.old = old;
    s.mixer = g_base + RVA_MIXER;
    s.mgr = g_base + RVA_RADIO_MGR;
    s.fn_thread = fn_thread, s.fn_usleep = fn_usleep, s.fn_init = fn_init;
    s.fn_open = fn_open, s.fn_output = fn_output, s.fn_close = fn_close;
    s.out_buf = block + RS_OFF_OUT;
    s.pool_off = OFF_MIXER_POOL;
    s.off_tuned = OFF_TUNED, s.off_vehicle = OFF_VEHICLE, s.off_radio_on = OFF_RADIO_ON;
    s.off_sound_id = OFF_WP_SOUND;
    s.param = 5;                       // float 8 canales: el que sono en la app Surround Test
    s.version = RS_VERSION;
    s.target = 0xFFFF;
    cfg_to_state(&s, &g_cfg);
    s.duck = 1.0f;

    uint8_t *back = malloc(sizeof kIngame);
    struct rs_state chk;
    g_block = block;
    if (!back || !wr(block, kIngame, sizeof kIngame) || !rd(block, back, sizeof kIngame) ||
        memcmp(back, kIngame, sizeof kIngame) || !wr(block + RS_OFF_STATE, &s, sizeof s) ||
        !rd(block + RS_OFF_STATE, &chk, sizeof chk) || memcmp(&chk, &s, sizeof s)) {
        free(back);
        L("no se pudo escribir el codigo en el bloque");
        g_block = 0;
        return 0;
    }
    free(back);
    char tag[16];
    memcpy(tag, RS_TAG, 8);
    memcpy(tag + 8, &block, 8);
    wr(block + RS_OFF_TAG, tag, sizeof tag);

    // Releer el slot justo antes: pudo cambiar durante el bootstrap (otro mod). Solo
    // encadenamos a GenerateFrame o a algo con pinta de codigo, nunca a un bootstrap ajeno.
    uint64_t cur = 0;
    if (!rd64(slot, &cur) || !cur) { L("slot 0 ilegible antes de instalar"); g_block = 0; return 0; }
    if (cur != old) {
        // La cola del bss es donde viven los bootstraps temporales (nuestro y de radio305).
        const uint64_t tail0 = g_base + RVA_BSS_END, tail1 = (tail0 + 0x3FFF) & ~0x3FFFull;
        if (cur >= tail0 && cur < tail1) {
            L("slot 0 cambio a %#lx durante la instalacion (bootstrap de otro mod?): reintento", cur);
            g_block = 0;
            return 0;
        }
        L("slot 0 cambio a %#lx durante la instalacion: me encadeno a eso", cur);
        old = cur;
        wr(SVA(old), &old, 8);
    }
    // Una sola escritura de 8 bytes alineados: el juego la toma en la proxima llamada.
    uint64_t now8 = 0;
    if (!wr(slot, &block, 8) || !rd64(slot, &now8) || now8 != block) {
        L("no se pudo instalar el hook (slot quedo en %#lx)", now8);
        if (now8 == block) wr(slot, &old, 8);
        g_block = 0;
        return 0;
    }
    L("hook instalado en %#lx (encadenado a %#lx%s), imagen de %u bytes", block, old,
      old == gen ? ": GenerateFrame" : ": otro mod", (unsigned)sizeof kIngame);
    return 1;
}

// ----------------------------------------------- volumen de la radio en el juego
// Ver duck.h. Aca solo se copia memoria del juego (nunca se escribe en el pool).

static duck_t g_duck;
static uint64_t g_pool;          // pool de buffers del mezclador
static int g_nbuf;               // cuantos buffers se pueden leer
static int g_sweep, g_sweeps;    // por donde va el barrido y cuantos van
static uint32_t g_duck_w;        // wpos de la ultima medicion
static float g_duck_sent = 1.0f, g_duck_now = 1.0f;
static double g_duck_t0;         // desde cuando se busca sin encontrar
static int g_duck_low, g_dumped, g_want_dump;

// Lo que midio el medidor en los ultimos dos minutos, para revisarlo en la PC
// (/api/medidor, binario: "RSMD", version, tamano de cada fila, filas; de vieja a nueva).
struct trace {
    float t, rms, ratio, out;            // rms: la radio capturada
    uint16_t id[DK_TRACK];
    float lvl[DK_TRACK], coh[DK_TRACK];
};
#define NTRACE 12000
static struct trace g_trace[NTRACE];
static uint32_t g_ntrace;

static void renew_lease(void) {
    uint32_t calls = 0;
    if (!rd(SVA(calls), &calls, 4)) return;
    const uint32_t lease = calls + LEASE_CALLS;
    wr(SVA(lease), &lease, 4);
}

static void duck_begin(void) {   // juego nuevo
    duck_reset(&g_duck);
    const float one = 1.0f;
    wr(SVA(duck), &one, 4);
    g_pool = 0, g_nbuf = 0, g_sweep = 0, g_sweeps = 0, g_duck_w = 0, g_duck_t0 = 0, g_duck_low = 0;
    g_duck_sent = g_duck_now = 1.0f;
}

static void duck_push(float v) {
    if (!(v >= 0.0f && v <= 1.0f)) v = 1.0f;   // un NaN aca dejo muda la consola con la v3
    g_duck_now = v;
    const float dif = v - g_duck_sent;
    if (dif < 0.01f && dif > -0.01f && !(v == 1.0f && g_duck_sent != 1.0f)) return;
    if (wr(SVA(duck), &v, 4)) g_duck_sent = v;
}

// Los `nt` ultimos ticks del anillo que terminan en el frame w.
static int read_ticks(uint32_t w, int nt, float *out) {
    for (int k = 0; k < nt; k++) {
        const uint32_t f = (w - (uint32_t)(nt - k) * RS_GRAIN) & (RS_RING - 1);
        if (!rd(g_block + RS_OFF_RING + (uint64_t)f * 8, out + k * 2 * DK_N, 2 * DK_N * sizeof(float))) return 0;
    }
    return 1;
}

// Tres fotos del pool y del anillo, para estudiarlas en la PC si la medicion no
// encuentra la radio. Una sola vez por carga.
static void duck_dump(void) {
    static uint8_t page[4096];
    int fd = open(MIXDUMP_, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    for (int shot = 0; shot < 3; shot++) {
        uint32_t h[8] = {0x584D5352 /* RSMX */, 1, (uint32_t)g_nbuf, 0, 0, 0, 0, 0};
        const off_t at = lseek(fd, 0, SEEK_CUR);
        rd(SVA(wpos), &h[3], 4);
        rd(SVA(src0), &h[5], 8);
        write(fd, h, sizeof h);
        for (int i = 0; i + 4 <= g_nbuf; i += 4) {
            uint32_t w = 0;
            if (i % 128 == 0) renew_lease();   // que no se corte la musica mientras tanto
            rd(SVA(wpos), &w, 4);
            rd_ex(g_pool + (uint64_t)i * 1024, page, sizeof page, 0);
            write(fd, &w, 4);
            write(fd, page, sizeof page);
        }
        rd(SVA(wpos), &h[4], 4);
        for (uint32_t o = 0; o < RS_RING * 8; o += sizeof page) {
            rd(g_block + RS_OFF_RING + o, page, sizeof page);
            write(fd, page, sizeof page);
        }
        const off_t end = lseek(fd, 0, SEEK_CUR);
        lseek(fd, at, SEEK_SET);
        write(fd, h, sizeof h);
        lseek(fd, end, SEEK_SET);
        idle_s(0.4);
    }
    close(fd);
    L("medidor: guarde fotos de la mezcla en %s", MIXDUMP_);
}

// Una medicion. Se llama cada ~10 ms mientras suena la radio.
static void duck_poll(void) {
    static float sweep[32 * DK_N], cand[DK_TRACK * DK_N], ticks[DK_MAXNT * 2 * DK_N];
    uint32_t w0 = 0, w1 = 0;
    if (!rd(SVA(wpos), &w0, 4) || w0 == g_duck_w || w0 < DK_MAXNT * RS_GRAIN) return;   // sin tick nuevo
    g_duck_w = w0;
    uint64_t mx = 0, pool = 0;
    if (!rd64(g_base + RVA_MIXER, &mx) || !mx || !rd64(mx + OFF_MIXER_POOL, &pool) || !pool) return;
    if (pool != g_pool) {
        duck_begin();
        g_pool = pool, g_nbuf = DK_MAXBUF, g_duck_w = w0;
    }
    int ids[DK_TRACK];
    const int n = g_duck.n;
    for (int i = 0; i < n; i++) ids[i] = g_duck.t[i].id;
    for (int i = 0; i < n; i++)
        if (!rd_ex(pool + (uint64_t)ids[i] * 1024, cand + i * DK_N, 1024, 0)) return;
    // Buscando, 32 buffers por vez; ya encontrados, de a 8 para no gastar.
    int cnt = n ? 8 : 32;
    const int at = g_sweep;
    if (at + cnt > g_nbuf) cnt = g_nbuf - at;
    if (cnt > 0 && !rd_ex(pool + (uint64_t)at * 1024, sweep, (size_t)cnt * 1024, 0)) {
        L("medidor: el pool del mezclador llega hasta el buffer %d", at);
        g_nbuf = at, cnt = 0;
    }
    if (!rd(SVA(wpos), &w1, 4) || w1 - w0 > 3 * RS_GRAIN) return;   // tardo demasiado: no se sabe de que tick es
    const int nt = 3 + (int)((w1 - w0) / RS_GRAIN);
    if (!read_ticks(w1, nt, ticks)) return;
    if (n && duck_track(&g_duck, cand, ticks, nt)) {
        struct trace *r = &g_trace[g_ntrace++ % NTRACE];
        memset(r, 0, sizeof *r);
        double p = 0;
        for (int i = 0; i < nt * 2 * DK_N; i++) p += (double)ticks[i] * ticks[i];
        r->t = (float)(now_s() - g_t0), r->rms = sqrtf((float)(p / (nt * 2 * DK_N)));
        r->ratio = g_duck.ratio, r->out = duck_out(&g_duck, 1.0f);
        for (int i = 0; i < g_duck.n; i++)
            r->id[i] = (uint16_t)g_duck.t[i].id, r->lvl[i] = g_duck.t[i].level, r->coh[i] = g_duck.t[i].coh;
    }
    if (cnt > 0) duck_sweep(&g_duck, at, cnt, sweep, ticks, nt);
    g_sweep = at + (cnt > 0 ? cnt : 32);
    if (g_sweep >= g_nbuf) {
        g_sweep = 0, g_sweeps++;
        uint32_t src[2 + RS_FSRC];
        int is[2 + RS_FSRC];
        rd(SVA(src0), src, sizeof src);      // src0, src1 y fsrc van seguidos
        for (unsigned i = 0; i < 2 + RS_FSRC; i++) is[i] = (int)src[i];
        if (duck_pick(&g_duck, g_nbuf, is, 2 + RS_FSRC)) {
            char b[400];
            int bn = 0;
            b[0] = 0;
            for (int i = 0; i < g_duck.n && bn < (int)sizeof b - 40; i++) {
                const int id = g_duck.t[i].id;
                bn += snprintf(b + bn, sizeof b - (size_t)bn, " %d(%.2f, %.2f)", id, g_duck.lvl[id], g_duck.coh[id]);
            }
            L("medidor: sigo %d de %d buffers (nivel, parecido):%s", g_duck.n, g_nbuf, b);
        }
    }
    const float out = duck_out(&g_duck, (float)g_cfg.dialog / 100.0f);
    if (!g_duck_low && out < 0.7f) {
        g_duck_low = 1;
        L("medidor: el juego bajo la radio al %.0f%% (%d buffers): bajo los parlantes a %.0f%%", g_duck.ratio * 100,
          g_duck.voters, out * 100);
    } else if (g_duck_low && out > 0.95f) {
        g_duck_low = 0;
        L("medidor: la radio volvio a su volumen (%.0f%%)", g_duck.ratio * 100);
    }
    duck_push(out);

    if (g_duck.n) g_duck_t0 = 0;
    else if (g_duck_t0 <= 0) g_duck_t0 = now_s();
    else if (!g_dumped && g_nbuf > 0 && now_s() - g_duck_t0 > 60) {
        g_dumped = 1;
        char b[400];
        int bn = 0;
        for (int i = 0; i < g_nbuf && bn < (int)sizeof b - 40; i++)
            if (g_duck.coh[i] > 0.08f)
                bn += snprintf(b + bn, sizeof b - (size_t)bn, " %d(%.2f, %.2f%s)", i, g_duck.lvl[i], g_duck.coh[i],
                               g_duck.copy[i] ? ", copia" : "");
        b[bn] = 0;
        L("medidor: no encuentro la radio en la mezcla despues de %d barridos de %d buffers; los mas parecidos:%s",
          g_sweeps, g_nbuf, b);
        duck_dump();
    }
}

// ------------------------------------------------------------ vigilancia

static const char *thr_name(uint32_t f) {
    return f == RS_THR_NONE ? "sin crear" : f == RS_THR_CREATING ? "creandose" : f == RS_THR_OK ? "creado" : "fallo";
}

static void write_status(const struct rs_state *s, uint64_t veh, uint32_t on, uint32_t sound) {
    char b[3072];
    int n = snprintf(b, sizeof b,
                     "radio-surround (%s), pid del juego %d, bloque %#lx\n"
                     "\n[juego]\n  vehiculo %#lx, radio %u, emisora sintonizada %u, activo %u\n"
                     "\n[hook]\n  llamadas %u, de la emisora %u, ticks capturados %u, otros emisores %u, cambios de dueno %u\n"
                     "  canales del wave player %u, pico de la radio %.3f, silenciados (reemplazar) %u\n"
                     "\n[hilo]\n  %s (rc %d), sceAudioOutInit %#x, sceAudioOutOpen %#x, vivo %u\n"
                     "  bloques %u, fallos %u (ultimo rc %#x), sonando %u, arranques %u, faltantes %u, saltos %u\n"
                     "  anillo %d frames\n"
                     "\n[volumen]\n  menu %u de 100, volumen dinamico %s, la radio al %.0f%%, aplicado %.3f\n"
                     "  medidor: %d buffers elegidos, %d opinan, %d legibles, %d barridos\n"
                     "  muestras invalidas frenadas: %u al capturar, %u al sacar\n"
                     "\n[salida]\n  picos por indice: 0=%.3f 1=%.3f 2=%.3f 3=%.3f 4=%.3f 5=%.3f 6=%.3f 7=%.3f\n",
                     BUILD, (int)g_pid, g_block, veh, on, sound, s->active, s->calls, s->hits, s->ticks, s->foreign,
                     s->switches, s->nch_seen, s->peak_in, s->zeroed, thr_name(s->thr_flag), s->thr_rc,
                     (unsigned)s->init_rc, (unsigned)s->open_rc, s->running, s->blocks, s->out_err,
                     (unsigned)s->last_out_rc, s->playing, s->primes, s->under, s->over, (int)(s->wpos - s->rpos),
                     g_cfg.volume, g_cfg.dyn ? "si" : "no", g_duck_now * 100, s->vol, g_duck.n, g_duck.voters, g_nbuf, g_sweeps,
                     s->bad_in, s->bad_out, s->peak[0], s->peak[1], s->peak[2], s->peak[3], s->peak[4], s->peak[5], s->peak[6], s->peak[7]);
    int fd = open(STATUS_, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) { write(fd, b, n); close(fd); }
}

// ------------------------------------------------------------- menu web

static const char *g_phase = "esperando GTA VI";
static struct rs_state g_snap;          // ultima lectura del estado en el juego
static int g_snap_ok;
static uint64_t g_veh;
static uint32_t g_sound = 0xFFFF, g_active, g_on;
static int g_srv = -1;

static void http_start(void) {
    g_srv = socket(AF_INET, SOCK_STREAM, 0);
    if (g_srv < 0) { L("sin socket para el menu web"); return; }
    int on = 1;
    setsockopt(g_srv, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(WEB_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(g_srv, (struct sockaddr *)&a, sizeof a) != 0) {
        L("el puerto %d esta ocupado: sin menu web", WEB_PORT);
        close(g_srv);
        g_srv = -1;
        return;
    }
    listen(g_srv, 4);
    fcntl(g_srv, F_SETFL, fcntl(g_srv, F_GETFL, 0) | O_NONBLOCK);
    // La IP de la consola: un socket UDP "conectado" no manda nada, solo fija la ruta.
    char ip[32] = "IP-DE-LA-PS5";
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    if (u >= 0) {
        struct sockaddr_in r, me;
        memset(&r, 0, sizeof r);
        r.sin_family = AF_INET;
        r.sin_port = htons(53);
        r.sin_addr.s_addr = htonl(0x08080808);
        socklen_t ml = sizeof me;
        if (connect(u, (struct sockaddr *)&r, sizeof r) == 0 && getsockname(u, (struct sockaddr *)&me, &ml) == 0) {
            uint32_t h = ntohl(me.sin_addr.s_addr);
            snprintf(ip, sizeof ip, "%u.%u.%u.%u", (h >> 24) & 255, (h >> 16) & 255, (h >> 8) & 255, h & 255);
        }
        close(u);
    }
    L("menu web en http://%s:%d", ip, WEB_PORT);
    notify("Radio surround: menu en http://%s:%d", ip, WEB_PORT);
}

static void send_all(int c, const char *b, size_t n) {
    for (size_t o = 0; o < n;) {
        ssize_t w = send(c, b + o, n - o, 0);
        if (w <= 0) break;
        o += (size_t)w;
    }
}

static void respond(int c, const char *ctype, const char *body, size_t n) {
    char h[192];
    int hn = snprintf(h, sizeof h,
                      "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                      "Cache-Control: no-store\r\nConnection: close\r\n\r\n", ctype, n);
    send_all(c, h, (size_t)hn);
    send_all(c, body, n);
}

// ---- archivos de diagnostico, solo lectura y solo de estas dos carpetas
static const char *const k_diag_dir[2] = {DIR_, DIR_APP_};
static const char *const k_diag_name[2] = {"mod", "app"};

// Manda n bytes sin soltar el permiso del hook: un archivo grande tarda y la musica no se corta.
static int send_big(int c, const char *b, size_t n) {
    int idle = 0;
    for (size_t o = 0; o < n;) {
        const ssize_t w = send(c, b + o, n - o > 65536 ? 65536 : n - o, 0);
        if (g_block) renew_lease();
        if (w > 0) o += (size_t)w, idle = 0;
        else if (w == 0 || (errno != EAGAIN && errno != EINTR) || ++idle > 20) return 0;
    }
    return 1;
}

static void send_head(int c, const char *ctype, size_t n) {
    char h[192];
    const int hn = snprintf(h, sizeof h, "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                            "Cache-Control: no-store\r\nConnection: close\r\n\r\n", ctype, n);
    send_all(c, h, (size_t)hn);
}

static void send_404(int c) {
    static const char r[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    send_all(c, r, sizeof r - 1);
}

// /api/archivos: [{"ruta":"mod/surround.log","bytes":123,"fecha":1798170427},...]
static void send_list(int c) {
    static char j[16384];
    int n = snprintf(j, sizeof j, "[");
    for (int k = 0; k < 2; k++) {
        DIR *d = opendir(k_diag_dir[k]);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d)) && n < (int)sizeof j - 700) {
            char p[512];
            struct stat sb;
            if (e->d_name[0] == '.' || strpbrk(e->d_name, "\"\\<>&%?#")) continue;
            snprintf(p, sizeof p, "%s/%s", k_diag_dir[k], e->d_name);
            if (lstat(p, &sb) != 0 || !S_ISREG(sb.st_mode)) continue;
            n += snprintf(j + n, sizeof j - (size_t)n, "%s{\"ruta\":\"%s/%s\",\"bytes\":%lld,\"fecha\":%lld}", n > 1 ? "," : "",
                          k_diag_name[k], e->d_name, (long long)sb.st_size, (long long)sb.st_mtime);
        }
        closedir(d);
    }
    n += snprintf(j + n, sizeof j - (size_t)n, "]");
    respond(c, "application/json", j, (size_t)n);
}

// /archivo/mod/NOMBRE o /archivo/app/NOMBRE. El nombre no puede tener carpetas.
static void send_file(int c, const char *what) {
    static char buf[65536];
    char p[512];
    struct stat sb;
    const int k = !strncmp(what, "mod/", 4) ? 0 : !strncmp(what, "app/", 4) ? 1 : -1;
    const char *name = what + 4;
    if (k < 0 || !*name || name[0] == '.' || strchr(name, '/')) { send_404(c); return; }
    snprintf(p, sizeof p, "%s/%s", k_diag_dir[k], name);
    if (lstat(p, &sb) != 0 || !S_ISREG(sb.st_mode)) { send_404(c); return; }
    const int fd = open(p, O_RDONLY);
    if (fd < 0) { send_404(c); return; }
    size_t left = (size_t)sb.st_size;
    const char *dot = strrchr(name, '.');
    const int text = dot && (!strcmp(dot, ".txt") || !strcmp(dot, ".log"));
    send_head(c, text ? "text/plain; charset=utf-8" : "application/octet-stream", left);
    while (left) {
        const ssize_t r = read(fd, buf, left < sizeof buf ? left : sizeof buf);
        if (r <= 0 || !send_big(c, buf, (size_t)r)) break;
        left -= (size_t)r;
    }
    close(fd);
}

static void send_trace(int c) {
    const uint32_t n = g_ntrace < NTRACE ? g_ntrace : NTRACE, first = g_ntrace < NTRACE ? 0 : g_ntrace % NTRACE;
    const uint32_t h[4] = {0x444D5352 /* RSMD */, 1, sizeof g_trace[0], n};
    send_head(c, "application/octet-stream", sizeof h + n * sizeof g_trace[0]);
    if (send_big(c, (const char *)h, sizeof h) && send_big(c, (const char *)&g_trace[first], (n - first) * sizeof g_trace[0]))
        send_big(c, (const char *)g_trace, first * sizeof g_trace[0]);
}

static void urldec(char *s) {
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '%' && p[1] && p[2]) {
            char hx[3] = {p[1], p[2], 0};
            *o++ = (char)strtol(hx, NULL, 16);
            p += 2;
        } else *o++ = *p == '+' ? ' ' : *p;
    }
    *o = 0;
}

static int state_json(char *j, size_t cap) {
    const struct cfg *c = &g_cfg;
    const struct rs_state *s = &g_snap;
    const int ok = g_snap_ok && g_block;
    char port[48];
    if (!ok) snprintf(port, sizeof port, "sin instalar");
    else if (s->open_rc > 0) snprintf(port, sizeof port, "abierto");
    else if (s->thr_flag == RS_THR_FAILED || s->open_rc < 0) snprintf(port, sizeof port, "error %#x", (unsigned)s->open_rc);
    else snprintf(port, sizeof port, "abriendo");
    const float fill_ms = ok ? (float)(int)(s->wpos - s->rpos) / 48.0f : 0.0f;
    return snprintf(j, cap,
        "{\"build\":\"%s\",\"fase\":\"%s\",\"instalado\":%d,"
        "\"cfg\":{\"modo\":\"%s\",\"mezcla\":\"%s\",\"volumen\":%u,\"dinamico\":%u,\"dialogos\":%u,\"frontales\":%.2f,\"centro\":%.2f,"
        "\"lfe\":%.2f,\"laterales\":%.2f,\"traseros\":%.2f,\"retardo_ms\":%u,\"latencia_ms\":%u,\"tono_ms\":%u,"
        "\"mapa\":[%u,%u,%u,%u,%u,%u,%u,%u],\"apagar\":%u},"
        "\"juego\":{\"vehiculo\":%d,\"radio\":%u,\"nivel\":%.0f,\"medidor\":%d,\"emisora\":%u,\"activo\":%u},"
        "\"hilo\":{\"puerto\":\"%s\",\"abierto\":%d,\"bloques\":%u,\"faltantes\":%u,\"saltos\":%u,"
        "\"anillo_ms\":%.1f,\"velocidad\":%.4f},"
        "\"radio\":%.3f,\"picos\":[%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f]}",
        BUILD, g_phase, ok, c->mode == RS_MODE_REEMPLAZAR ? "reemplazar" : "sumar",
        c->mix == RS_MIX_TODOS ? "todos" : "envolvente", c->volume, c->dyn, c->dialog, c->gain[RS_FL], c->gain[RS_C],
        c->gain[RS_LFE], c->gain[RS_SL], c->gain[RS_BL], c->delay_ms, c->latency_ms, c->chime_ms, c->map[0], c->map[1], c->map[2],
        c->map[3], c->map[4], c->map[5], c->map[6], c->map[7], c->off, g_veh != 0, g_on, g_duck_now * 100, g_duck.voters,
        g_sound, g_active, port,
        ok && s->open_rc > 0, ok ? s->blocks : 0, ok ? s->under : 0, ok ? s->over : 0, fill_ms,
        ok ? s->step : 1.0f, ok ? s->peak_in : 0.0f, s->peak[0], s->peak[1], s->peak[2], s->peak[3], s->peak[4],
        s->peak[5], s->peak[6], s->peak[7]);
}


static void http_poll(void) {
    if (g_srv < 0) return;
    int c = accept(g_srv, NULL, NULL);
    if (c < 0) return;
    // En FreeBSD el socket aceptado hereda O_NONBLOCK: volverlo bloqueante, con tope.
    int fl = fcntl(c, F_GETFL, 0);
    if (fl >= 0) fcntl(c, F_SETFL, fl & ~O_NONBLOCK);
    struct timeval tv = {0, 150000};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    char req[2048];
    ssize_t n = recv(c, req, sizeof req - 1, 0);
    if (n <= 0) { close(c); return; }
    req[n] = 0;
    char *path = strchr(req, ' ');
    if (!path) { close(c); return; }
    path++;
    char *sp = strchr(path, ' ');
    if (sp) *sp = 0;
    char *q = strchr(path, '?');
    if (q) *q++ = 0;

    char j[2048];
    if (!strcmp(path, "/api/state")) {
        int jn = state_json(j, sizeof j);
        respond(c, "application/json", j, (size_t)(jn < (int)sizeof j ? jn : (int)sizeof j - 1));
    } else if (!strcmp(path, "/api/set")) {
        char log[256] = "";
        size_t ln = 0;
        char *save = NULL;
        for (char *tok = q ? strtok_r(q, "&", &save) : NULL; tok; tok = strtok_r(NULL, "&", &save)) {
            char *eq = strchr(tok, '=');
            if (!eq) continue;
            *eq = 0;
            urldec(eq + 1);
            if (cfg_set(&g_cfg, tok, eq + 1) && ln < sizeof log - 40)
                ln += (size_t)snprintf(log + ln, sizeof log - ln, " %s=%s", tok, eq + 1);
        }
        L("menu:%s", log);
        if (g_block) push_cfg();
        cfg_save();
        int jn = state_json(j, sizeof j);
        respond(c, "application/json", j, (size_t)(jn < (int)sizeof j ? jn : (int)sizeof j - 1));
    } else if (!strcmp(path, "/api/tono")) {
        if (g_block) {
            const uint32_t left = (g_cfg.chime_ms ? g_cfg.chime_ms : 400) * 48u;
            if (!g_cfg.chime_ms) wr(SVA(chime_ms), &(uint32_t){400}, 4);
            wr(SVA(chime_left), &left, 4);
        }
        respond(c, "application/json", "{\"ok\":1}", 8);
    } else if (!strcmp(path, "/api/archivos")) {
        send_list(c);
    } else if (!strncmp(path, "/archivo/", 9)) {
        urldec(path + 9);
        send_file(c, path + 9);
    } else if (!strcmp(path, "/api/medidor")) {
        send_trace(c);
    } else if (!strcmp(path, "/api/foto")) {      // guarda mezcla.bin en cuanto suene la radio
        g_want_dump = 1;
        respond(c, "application/json", "{\"ok\":1}", 8);
    } else if (!strcmp(path, "/api/log")) {
        static char lb[16384];
        size_t ln = 0;
        int fd = open(LOG_, O_RDONLY);
        if (fd >= 0) {
            off_t sz = lseek(fd, 0, SEEK_END);
            lseek(fd, sz > (off_t)sizeof lb - 1 ? sz - (off_t)sizeof lb + 1 : 0, SEEK_SET);
            ssize_t r = read(fd, lb, sizeof lb - 1);
            ln = r > 0 ? (size_t)r : 0;
            close(fd);
        }
        respond(c, "text/plain; charset=utf-8", lb, ln);
    } else if (!strcmp(path, "/api/salir")) {
        // Para cargar una version nueva del payload sin reiniciar la consola. El hook
        // queda en el juego y deja de capturar solo cuando vence el permiso.
        respond(c, "application/json", "{\"ok\":1}", 8);
        close(c);
        L("salida pedida desde el menu web");
        usleep(150000);
        _exit(0);
    } else {
        respond(c, "text/html; charset=utf-8", RS_PAGE, sizeof RS_PAGE - 1);
    }
    close(c);
}

// Espera atendiendo el menu web.
static void idle_s(double secs) {
    const double end = now_s() + secs;
    do {
        http_poll();
        usleep(20000);
    } while (now_s() < end);
}

// Corre mientras el juego viva. Devuelve cuando el juego se cerro.
static void watch(void) {
    struct rs_state s, prev;
    memset(&prev, 0, sizeof prev);
    prev.thr_flag = 0xFFFFFFFF;
    uint32_t last_target = 0xFFFFFFFF, last_active = 0xFFFFFFFF, last_on = 0xFFFFFFFF;
    double next_status = 0, next_cfg = 0, next_line = now_s() + 5;
    int notified = 0, fails = 0, gone = 0, frozen = 0;
    double next_proc = 0, next_poll = 0, moved = now_s();
    uint32_t mov_calls = 0, mov_blocks = 0;
    duck_begin();
    for (;;) {
        // Sigue vivo este juego? Se cerro, se cayo o ya hay uno nuevo: volver a empezar.
        if (now_s() >= next_proc) {
            next_proc = now_s() + 1;
            const pid_t p = find_game();
            if (p == g_pid) gone = 0;
            else if (++gone >= 2) {
                if (p > 0) L("hay otro proceso del juego (pid %d): dejo el %d", (int)p, (int)g_pid);
                return;
            }
        }
        // estado del juego, leido con mdbg (no puede tirar abajo el juego)
        uint64_t mgr = 0, veh = 0, stn = 0;
        uint8_t on = 0;
        uint16_t sound = 0xFFFF;
        int ok = rd64(g_base + RVA_RADIO_MGR, &mgr);
        if (!ok) {
            if (++fails > 50) return;   // un segundo sin poder leer: el juego se cerro
            http_poll();
            usleep(20000);
            continue;
        }
        fails = 0;
        if (mgr) {
            rd64(mgr + OFF_VEHICLE, &veh);
            rd64(mgr + OFF_TUNED, &stn);
            rd(mgr + OFF_RADIO_ON, &on, 1);
            if (stn) rd(stn + OFF_STATION_ID, &sound, 2);
        }
        const uint32_t active = !g_cfg.off && veh && stn && sound != 0xFFFF && (!g_cfg.need_radio_on || on);
        const uint32_t target = sound;
        if (target != last_target) wr(SVA(target), &target, 4);
        if (active != last_active) wr(SVA(active), &active, 4);
        if (target != last_target || active != last_active || on != last_on)
            L("vehiculo %#lx, radio %u, emisora %u -> %s", veh, on, target, active ? "capturando" : "en espera");
        if (active && (!last_active || target != last_target || veh != g_veh)) duck_relearn(&g_duck);
        if (!active && last_active) duck_push(1.0f), g_duck_low = 0;
        last_target = target, last_active = active, last_on = on;
        g_veh = veh, g_sound = target, g_active = active, g_on = on;
        if (active && g_cfg.mode == RS_MODE_SUMAR && g_cfg.dyn && g_cfg.dialog) duck_poll();
        else if (g_duck_now != 1.0f) duck_push(1.0f), g_duck_low = 0;
        if (g_want_dump && active && g_nbuf > 0) g_want_dump = 0, duck_dump();
        renew_lease();

        const double t = now_s();
        if (t >= next_cfg) {
            next_cfg = t + 2;
            if (cfg_load()) push_cfg();
        }
        if (t >= next_status) {
            next_status = t + 1;
            if (rd(g_block + RS_OFF_STATE, &s, sizeof s)) {
                write_status(&s, veh, on, sound);
                g_snap = s, g_snap_ok = 1;
                if (s.thr_flag != prev.thr_flag || s.open_rc != prev.open_rc || s.init_rc != prev.init_rc)
                    L("hilo %s (rc %d), sceAudioOutInit %#x, sceAudioOutOpen %#x", thr_name(s.thr_flag), s.thr_rc,
                      (unsigned)s.init_rc, (unsigned)s.open_rc);
                if (!notified && s.open_rc > 0 && s.blocks > 50) {
                    notify("Radio surround: puerto de 8 canales abierto en el juego");
                    notified = 1;
                } else if (!notified && (s.thr_flag == RS_THR_FAILED || (s.thr_flag == RS_THR_OK && !s.running &&
                                                                         s.open_rc < 0))) {
                    notify("Radio surround: no se pudo abrir el audio (ver surround.log)");
                    notified = 1;
                }
                if (s.calls != mov_calls || s.blocks != mov_blocks) {
                    mov_calls = s.calls, mov_blocks = s.blocks, moved = t;
                    if (frozen) frozen = 0, g_phase = "instalado", L("el juego volvio a moverse");
                } else if (!frozen && t - moved > 5) {
                    frozen = 1, g_phase = "el juego esta detenido (consola en reposo o juego cerrandose)";
                    L("el juego no se mueve hace 5 s (en reposo o cerrandose)");
                }
                if (t >= next_line && !frozen) {
                    next_line = t + 10;
                    L("hook %u llamadas, %u de la emisora, %u ticks | hilo %u bloques, %u fallos, %u faltantes, "
                      "%u saltos, anillo %d | volumen %.0f%% del normal (%d buffers) | picos radio %.2f C %.2f SL %.2f SR %.2f",
                      s.calls, s.hits, s.ticks, s.blocks, s.out_err, s.under, s.over, (int)(s.wpos - s.rpos),
                      g_duck_now * 100, g_duck.n, s.peak_in, s.peak[s.map[RS_C] & 7], s.peak[s.map[RS_SL] & 7], s.peak[s.map[RS_SR] & 7]);
                }
                prev = s;
            }
        }
        if (t >= next_poll) next_poll = t + 0.02, http_poll();
        usleep(active ? 8000 : 20000);   // sonando, mas seguido: el medidor necesita ~100 lecturas por segundo
    }
}

// ------------------------------------------------------------------- main

static int take_lock(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(LOCK_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) { close(s); return 0; }
    listen(s, 1);
    return 1;   // queda abierto a proposito mientras vivamos
}

static int verify_build(void) {
    unsigned match = 0, readable = 0;
    for (size_t i = 0; i < NCHECKS; i++) {
        uint64_t v = 0;
        if (!rd64(g_base + k_checks[i][0], &v)) continue;
        readable++;
        if (v == g_base + k_checks[i][1]) match++;
    }
    if (!readable) return -1;   // todavia no legible
    L("version del juego: %u de %u comprobaciones coinciden con 01.002.001", match, (unsigned)NCHECKS);
    return match * 4 >= NCHECKS * 3;
}

int main(void) {
    g_t0 = now_s();
    mkdir(DIR_, 0777);
    rename(LOG_, LOG_OLD);
    g_log = open(LOG_, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    L("radio-surround %s (estado v%u, imagen %u bytes)", BUILD, RS_VERSION, (unsigned)sizeof kIngame);
    if (!take_lock()) {
        L("ya hay otra instancia corriendo (puerto %d ocupado): salgo", LOCK_PORT);
        notify("Radio surround ya estaba cargado");
        return 0;
    }
    cfg_load();
    notify("Radio surround cargado: abri GTA VI y subite a un auto");
    http_start();

    for (;;) {
        g_phase = "esperando GTA VI";
        g_snap_ok = 0, g_veh = 0, g_sound = 0xFFFF, g_active = 0, g_on = 0;
        g_pid = find_game();
        if (g_pid <= 0) { idle_s(2); continue; }
        g_phase = "cargando el juego";
        L("GTA VI encontrado: pid %d", (int)g_pid);
        uint32_t h = 0;
        g_base = 0;
        if (kernel_dynlib_handle(g_pid, "eboot.bin", &h) == 0) g_base = (uint64_t)kernel_dynlib_mapbase_addr(g_pid, h);
        if (!g_base) g_base = 0x400000;
        if (g_base != 0x400000) L("base del modulo %#lx (se esperaba 0x400000)", g_base);

        // esperar a que el juego cargue: firmas legibles y el mixer y el radio manager con valor
        int ready = 0, refused = 0, mismatches = 0;
        for (int tries = 0; tries < 600 && !ready; tries++) {
            if (find_game() != g_pid) break;
            int v = verify_build();
            if (v == 0 && ++mismatches >= 15) { refused = 1; break; }   // 15 s seguidos: otra version
            if (v != 0) mismatches = 0;
            uint64_t mixer = 0, mgr = 0, slot = 0;
            if (v == 1 && rd64(g_base + RVA_MIXER, &mixer) && mixer && rd64(g_base + RVA_RADIO_MGR, &mgr) && mgr &&
                rd64(g_base + RVA_WP_VTABLE, &slot) && slot)
                ready = 1;
            else idle_s(1);
        }
        if (refused) {
            notify("Radio surround: esta version de GTA VI no es la 01.002.001, no hago nada");
            g_phase = "version de GTA VI no soportada";
            while (find_game() == g_pid) idle_s(5);
            continue;
        }
        if (!ready) { idle_s(2); continue; }

        g_phase = "instalando";
        int r = 0;
        for (int tries = 0; tries < 30 && r == 0 && find_game() == g_pid; tries++) {
            r = install();
            if (r == 0) idle_s(10);
        }
        if (r == 1) {
            notify("Radio surround instalado en el juego");
            g_phase = "instalado";
            watch();
            L("el juego se cerro: espero a que lo abras de nuevo");
            notify("Radio surround: el juego se cerro. Al abrirlo de nuevo, el mod se activa solo");
        } else {
            L("no se instalo (%d): espero a que se cierre el juego", r);
            g_phase = r < 0 ? "reinicia el juego (hay otra version del mod adentro)" : "no se pudo instalar (ver log)";
            while (find_game() == g_pid) idle_s(5);
        }
        g_block = 0;
        g_pid = -1;
    }
    return 0;
}
