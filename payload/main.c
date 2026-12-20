// radio-diag: diagnostico de solo lectura del wave player de radio de GTA VI (PPSA38500)
//
// Objetivo: averiguar cuantos canales expone el wave player de la radio
// (campo u16 en this+0x78) y si el mixer del juego ya tiene contenido en los
// buffers de canal mas alla de L y R.
//
// NO escribe NADA en la memoria del juego. No usa ptrace (frenar el juego lo rompe).
// Solo lee, y deja un log en /data/radio-diag/ con copia al USB si lo encuentra.
//
// FLUJO (pensado para PLDMGR / autoload desde USB):
//   1. Se carga ANTES de arrancar el juego.
//   2. Queda esperando a que aparezca el proceso del juego.
//   3. Cuando lo detecta, se configura solo y arranca a muestrear.
//   4. Si el juego se cierra, vuelve a esperar. Sigue vivo hasta reposo/apagado.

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
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

// ---------------------------------------------------------------- constantes

#define TITLE      "PPSA38500"
#define GAME_VER   "01.002.001"

#define DIR_       "/data/radio-diag"
#define LOG_       DIR_ "/diag.log"
#define CFG_       DIR_ "/diag.txt"
#define DUMP_      DIR_ "/wp_dump.bin"

#define LOCK_PORT  47993               // candado de instancia unica

// RVAs (relativos a la base del modulo; VA = base + RVA). Verificados cruzando
// VI-Patch, radio305-ps5 y miami-ytradio sobre el build 01.002.001.
#define RVA_WP_VTABLE      0xA395598u   // vtable del wave player de radio
#define RVA_GENERATEFRAME  0x6049F0u    // slot 0 de esa vtable
#define RVA_MIXER          0xDD42B98u   // global del mixer
#define RVA_AUDIO_ENGINE   0xE7BB860u   // audio engine
#define RVA_RADIO_MGR      0xDCEC6C0u   // radio manager

#define OFF_MIXER_POOL     0x28         // mixer -> pool de buffers de canal
#define OFF_AE_TICK        0x1548       // audio engine -> tick del mixer
#define OFF_WP_CH          0x78         // wave player -> u16 cantidad de canales
#define OFF_WP_STATION     0x34         // wave player -> u16 sound id de estacion
#define OFF_WP_CHTAB       0x08         // wave player -> tabla u16 de indices
#define OFF_MGR_COUNT      0x840        // radio manager -> cantidad

#define POOL_STRIDE        0x400u       // 256 frames x 4 bytes (float32)
#define FRAMES_PER_BLOCK   256u

#define WP_DUMP_LEN        0x100        // bytes de objeto a volcar
#define MAX_WP             32           // instancias a seguir

// ------------------------------------------------------------------ opciones
// Se pueden cambiar desde DIR_/diag.txt sin recompilar (clave=valor).

static unsigned long g_scan_back = 256ul << 20;  // bytes a escanear hacia atras
static unsigned long g_scan_fwd  = 256ul << 20;  // ... y hacia adelante
static unsigned      g_period_ms = 2000;         // intervalo entre muestras
static unsigned      g_samples   = 150;          // muestras por sesion de juego
static unsigned      g_rescan    = 10;           // re-escanear cada N muestras vacias
static unsigned long g_scan_lo   = 0;            // si != 0, rango manual
static unsigned long g_scan_hi   = 0;
static unsigned      g_mirror    = 10;           // copiar al USB cada N muestras

// -------------------------------------------------------------------- estado

static FILE    *g_log;
static pid_t    g_pid;
static intptr_t g_base;
static intptr_t g_vtable_va;
static intptr_t g_pool;

static intptr_t g_wp[MAX_WP];
static int      g_nwp;

static char     g_usb[64];             // ruta del USB detectada, o vacia

// Declarada por los samples del SDK; de ahi sacamos el titleid.
int sceKernelGetAppInfo(pid_t pid, void *info);

// -------------------------------------------------------------------- utiles

static void L(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (g_log) { vfprintf(g_log, fmt, ap); fputc('\n', g_log); fflush(g_log); }
    va_end(ap);
}

// usleep() puede fallar con valores >= 1000000 us, asi que vamos por nanosleep.
static void sleep_ms(unsigned ms) {
    struct timespec ts;
    ts.tv_sec  = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
        ;
}

// Lectura de memoria del juego. mdbg primero, kernel_proc como respaldo.
// El respaldo puede pasarse del buffer, asi que cortamos en limites de 4 KiB.
static int rd(intptr_t va, void *dst, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    size_t off = 0;
    while (off < n) {
        intptr_t a = va + off;
        size_t k = n - off;
        size_t to_page = 4096 - (size_t)(a & 4095);
        if (k > to_page) k = to_page;

        if (mdbg_copyout(g_pid, a, d + off, k) != 0 &&
            kernel_proc_copyout(g_pid, a, d + off, k) != 0)
            return 0;

        off += k;
    }
    return 1;
}

static int rd64(intptr_t va, uint64_t *out) { return rd(va, out, 8); }
static int rd32(intptr_t va, uint32_t *out) { return rd(va, out, 4); }
static int rd16(intptr_t va, uint16_t *out) { return rd(va, out, 2); }

static void hexdump(const uint8_t *b, size_t n, intptr_t va) {
    for (size_t i = 0; i < n; i += 16) {
        char line[128];
        int p = snprintf(line, sizeof line, "  %012lx ", (unsigned long)(va + i));
        for (size_t j = 0; j < 16 && i + j < n; j++)
            p += snprintf(line + p, sizeof line - p, "%02x ", b[i + j]);
        L("%s", line);
    }
}

// --------------------------------------------------------- instancia unica

// PLDMGR no frena los payloads ya corriendo: lanzarlo dos veces arranca una
// segunda copia. Un socket en un puerto fijo evita que se pisen.
static int lock_instance(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 1;                       // sin socket, seguimos igual

    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port   = htons(LOCK_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0) { close(s); return 0; }
    listen(s, 1);
    return 1;                                  // el socket queda abierto a proposito
}

// ------------------------------------------------------------- copia al USB

// La ruta de montaje del USB no esta documentada, asi que la probamos.
static void find_usb(void) {
    const char *pats[] = { "/mnt/usb%d", "/mnt/ext%d", "/mnt/usb_%d" };
    g_usb[0] = 0;

    for (size_t p = 0; p < sizeof pats / sizeof pats[0]; p++) {
        for (int i = 0; i < 8; i++) {
            char dir[64], probe[128];
            snprintf(dir, sizeof dir, pats[p], i);
            snprintf(probe, sizeof probe, "%s/.radio-diag-probe", dir);

            FILE *f = fopen(probe, "w");
            if (f) {
                fclose(f);
                remove(probe);
                snprintf(g_usb, sizeof g_usb, "%s", dir);
                return;
            }
        }
    }
}

static void copy_to(const char *src, const char *dstdir, const char *name) {
    if (!dstdir[0]) return;
    char dst[192];
    snprintf(dst, sizeof dst, "%s/%s", dstdir, name);

    FILE *in = fopen(src, "rb");
    if (!in) return;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return; }

    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
    fclose(out);
    fclose(in);
}

static void mirror_to_usb(void) {
    if (!g_usb[0]) return;
    if (g_log) fflush(g_log);
    copy_to(LOG_,  g_usb, "radio-diag.log");
    copy_to(DUMP_, g_usb, "radio-diag-wp.bin");
}

// ------------------------------------------------------- localizar el proceso

static int title_of(pid_t pid, char *out) {
    uint8_t info[0x100];
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info) != 0) return 0;

    // Buscar 4 mayusculas seguidas de 5 digitos.
    for (size_t i = 0; i + 9 <= sizeof info; i++) {
        int ok = 1;
        for (int k = 0; k < 4; k++)
            if (info[i + k] < 'A' || info[i + k] > 'Z') { ok = 0; break; }
        if (!ok) continue;
        for (int k = 4; k < 9; k++)
            if (info[i + k] < '0' || info[i + k] > '9') { ok = 0; break; }
        if (!ok) continue;
        memcpy(out, info + i, 9);
        out[9] = 0;
        return 1;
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

        if (ki->ki_pid <= 0) continue;
        if (strncmp(ki->ki_comm, "eboot.bin", 9) != 0) continue;

        char tid[16];
        if (title_of(ki->ki_pid, tid) && strcmp(tid, TITLE) == 0) {
            found = ki->ki_pid;
            break;
        }
    }
    free(buf);
    return found;
}

// Espera a que el juego aparezca. Avisa una sola vez para no inundar el log.
static pid_t wait_for_game(void) {
    int announced = 0;
    for (;;) {
        pid_t p = find_game();
        if (p > 0) return p;

        if (!announced) {
            L("esperando a que arranque %s ... (podes iniciar el juego ahora)", TITLE);
            announced = 1;
        }
        sleep_ms(1000);
    }
}

static int game_alive(void) {
    return find_game() == g_pid;
}

static intptr_t eboot_base(pid_t pid) {
    uint32_t h = 0;
    if (kernel_dynlib_handle(pid, "eboot.bin", &h) != 0) return 0;
    return kernel_dynlib_mapbase_addr(pid, h);
}

// ------------------------------------------------- verificacion de build

static void verify_build(void) {
    uint8_t pro[16];
    intptr_t va = g_base + RVA_GENERATEFRAME;

    if (!rd(va, pro, sizeof pro)) { L("  !! no se pudo leer GenerateFrame"); return; }
    L("  GenerateFrame @ %#lx, primeros bytes:", (unsigned long)va);
    hexdump(pro, sizeof pro, va);

    uint64_t slot = 0;
    intptr_t vt = g_base + RVA_WP_VTABLE;
    if (rd64(vt, &slot)) {
        L("  vtable[0] @ %#lx = %#lx (esperado %#lx)",
          (unsigned long)vt, (unsigned long)slot, (unsigned long)va);
        if (slot == (uint64_t)va)
            L("  OK: el slot 0 apunta a GenerateFrame. Build consistente.");
        else
            L("  !! el slot 0 NO coincide. Puede no ser %s, o ya hay un mod cargado.", GAME_VER);
    }
}

// ------------------------------------------------------- escaneo de instancias

// Un wave player es un objeto cuyo primer qword es la VA de la vtable.
// Escaneamos alrededor del pool del mixer, que ya es un puntero al heap.
static void scan_waveplayers(intptr_t lo, intptr_t hi) {
    enum { CH = 1u << 20 };              // 1 MiB por lectura
    uint8_t *buf = malloc(CH);
    if (!buf) { L("  !! sin memoria para el escaneo"); return; }

    g_nwp = 0;
    unsigned long readable = 0, failed = 0;

    for (intptr_t a = lo; a < hi && g_nwp < MAX_WP; a += CH) {
        size_t n = (size_t)((hi - a) < (intptr_t)CH ? (hi - a) : (intptr_t)CH);

        if (!rd(a, buf, n)) { failed++; continue; }
        readable++;

        for (size_t i = 0; i + 8 <= n; i += 8) {
            uint64_t q;
            memcpy(&q, buf + i, 8);
            if (q != (uint64_t)g_vtable_va) continue;
            if (g_nwp < MAX_WP) g_wp[g_nwp++] = a + (intptr_t)i;
            if (g_nwp >= MAX_WP) break;
        }
    }
    free(buf);
    L("  escaneo [%#lx,%#lx): %lu MiB leidos, %lu fallos, %d instancias",
      (unsigned long)lo, (unsigned long)hi, readable, failed, g_nwp);
}

// -------------------------------------------------- volcado de un wave player

static void dump_wp(intptr_t wp, int idx) {
    uint16_t ch = 0, station = 0;
    if (!rd16(wp + OFF_WP_CH, &ch))      { L("  [%d] %#lx: ilegible", idx, (unsigned long)wp); return; }
    rd16(wp + OFF_WP_STATION, &station);

    L("  [%d] wave player @ %#lx", idx, (unsigned long)wp);
    L("      canales (+0x78) = %u      <<<< EL NUMERO QUE BUSCAMOS", ch);
    L("      estacion (+0x34) = %u (%#x)", station, station);

    if (ch > 0 && ch <= 8) {
        char line[256];
        int p = snprintf(line, sizeof line, "      indices de buffer:");
        for (unsigned i = 0; i < ch; i++) {
            uint16_t bi = 0;
            if (rd16(wp + OFF_WP_CHTAB + (intptr_t)i * 2, &bi))
                p += snprintf(line + p, sizeof line - p, " ch%u=%u", i, bi);
        }
        L("%s", line);

        // Por cada canal, medir el contenido real del buffer en el pool.
        // Esto dice si el juego ya escribe audio mas alla de L y R.
        if (!g_pool) {
            L("      (sin pool del mixer, no se miden los buffers)");
        } else for (unsigned i = 0; i < ch; i++) {
            uint16_t bi = 0;
            if (!rd16(wp + OFF_WP_CHTAB + (intptr_t)i * 2, &bi)) continue;

            intptr_t buf_va = g_pool + (intptr_t)bi * POOL_STRIDE;
            float f[FRAMES_PER_BLOCK];
            if (!rd(buf_va, f, sizeof f)) {
                L("      ch%u buffer %u @ %#lx: ilegible", i, bi, (unsigned long)buf_va);
                continue;
            }

            double sum = 0.0, peak = 0.0;
            unsigned nz = 0;
            for (unsigned k = 0; k < FRAMES_PER_BLOCK; k++) {
                double v = f[k];
                if (v != 0.0) nz++;
                if (v < 0) v = -v;
                if (v > peak) peak = v;
                sum += v;
            }
            L("      ch%u buffer %u @ %#lx: nozero=%u/%u pico=%.6f medio=%.6f",
              i, bi, (unsigned long)buf_va, nz, FRAMES_PER_BLOCK, peak, sum / FRAMES_PER_BLOCK);
        }
    } else {
        L("      (cantidad de canales fuera de rango, no se leen buffers)");
    }

    uint8_t ob[WP_DUMP_LEN];
    if (rd(wp, ob, sizeof ob)) {
        L("      volcado del objeto:");
        hexdump(ob, sizeof ob, wp);

        FILE *f = fopen(DUMP_, "ab");
        if (f) { fwrite(ob, 1, sizeof ob, f); fclose(f); }
    }
}

// ------------------------------------------------------------- globales de audio

static void dump_audio_globals(void) {
    uint64_t mixer = 0, pool = 0, ae = 0, tick = 0, mgr = 0;
    g_pool = 0;

    L("globales de audio:");

    if (rd64(g_base + RVA_MIXER, &mixer)) {
        L("  mixer   [%#lx] = %#lx", (unsigned long)(g_base + RVA_MIXER), (unsigned long)mixer);
        if (mixer && rd64((intptr_t)mixer + OFF_MIXER_POOL, &pool)) {
            L("  pool    [mixer+0x28] = %#lx", (unsigned long)pool);
            g_pool = (intptr_t)pool;
        }
    }
    if (rd64(g_base + RVA_AUDIO_ENGINE, &ae)) {
        L("  engine  [%#lx] = %#lx", (unsigned long)(g_base + RVA_AUDIO_ENGINE), (unsigned long)ae);
        if (ae && rd64((intptr_t)ae + OFF_AE_TICK, &tick))
            L("  tick    [engine+0x1548] = %#lx", (unsigned long)tick);
    }
    if (rd64(g_base + RVA_RADIO_MGR, &mgr)) {
        L("  radiomgr[%#lx] = %#lx", (unsigned long)(g_base + RVA_RADIO_MGR), (unsigned long)mgr);
        uint32_t cnt = 0;
        if (mgr && rd32((intptr_t)mgr + OFF_MGR_COUNT, &cnt))
            L("  estaciones [radiomgr+0x840] = %u", cnt);
    }
}

// ------------------------------------------------------------------- config

static void load_cfg(void) {
    FILE *f = fopen(CFG_, "r");
    if (!f) return;
    char k[64], v[64], line[160];
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "%63[^=]=%63s", k, v) != 2) continue;
        if      (!strcmp(k, "scan_back")) g_scan_back = strtoul(v, NULL, 0);
        else if (!strcmp(k, "scan_fwd"))  g_scan_fwd  = strtoul(v, NULL, 0);
        else if (!strcmp(k, "scan_lo"))   g_scan_lo   = strtoul(v, NULL, 0);
        else if (!strcmp(k, "scan_hi"))   g_scan_hi   = strtoul(v, NULL, 0);
        else if (!strcmp(k, "period_ms")) g_period_ms = (unsigned)strtoul(v, NULL, 0);
        else if (!strcmp(k, "samples"))   g_samples   = (unsigned)strtoul(v, NULL, 0);
        else if (!strcmp(k, "rescan"))    g_rescan    = (unsigned)strtoul(v, NULL, 0);
        else if (!strcmp(k, "mirror"))    g_mirror    = (unsigned)strtoul(v, NULL, 0);
    }
    fclose(f);
}

// ------------------------------------------------- una sesion de juego

static void run_session(void) {
    g_base = eboot_base(g_pid);
    if (!g_base) { L("!! no se pudo resolver la base de eboot.bin"); return; }

    L("base de modulo: %#lx%s", (unsigned long)g_base,
      g_base == 0x400000 ? " (la esperada)" : " (DISTINTA de 0x400000, ojo)");

    g_vtable_va = g_base + RVA_WP_VTABLE;
    L("VA de la vtable del wave player: %#lx", (unsigned long)g_vtable_va);

    L("");
    L("verificacion de build (%s):", GAME_VER);
    verify_build();

    L("");
    dump_audio_globals();

    intptr_t lo, hi;
    if (g_scan_lo && g_scan_hi) {
        lo = (intptr_t)g_scan_lo; hi = (intptr_t)g_scan_hi;
    } else if (g_pool) {
        lo = g_pool > (intptr_t)g_scan_back ? g_pool - (intptr_t)g_scan_back : 0x10000;
        hi = g_pool + (intptr_t)g_scan_fwd;
    } else {
        L("!! sin pool ni rango manual: no se puede escanear.");
        L("   Pone scan_lo/scan_hi en %s y volve a cargar el payload.", CFG_);
        return;
    }

    L("");
    L("=== muestreo: entra a un vehiculo y prende la radio ===");
    L("cada muestra son %u ms; hasta %u muestras (~%u s)",
      g_period_ms, g_samples, (g_period_ms / 1000) * g_samples);

    g_nwp = 0;
    unsigned empty = 0;

    for (unsigned s = 0; s < g_samples; s++) {
        if (!game_alive()) { L(""); L("el juego se cerro; vuelvo a esperar."); return; }

        L("");
        L("--- muestra %u/%u ---", s + 1, g_samples);

        // Escanear en la primera muestra, y despues solo cada g_rescan muestras
        // vacias: un barrido de cientos de MiB cada 2 s no tiene sentido.
        if (g_nwp == 0 && (s == 0 || (g_rescan && empty % g_rescan == 0)))
            scan_waveplayers(lo, hi);

        if (g_nwp == 0) {
            L("  sin wave players. Entra a un vehiculo con la radio encendida.");
            empty++;
        } else {
            empty = 0;
            int alive = 0;
            for (int i = 0; i < g_nwp; i++) {
                uint64_t q = 0;
                if (rd64(g_wp[i], &q) && q == (uint64_t)g_vtable_va) {
                    dump_wp(g_wp[i], i);
                    alive++;
                }
            }
            if (!alive) { L("  todas las instancias se liberaron; re-escaneo"); g_nwp = 0; }
        }

        if (g_mirror && (s + 1) % g_mirror == 0) mirror_to_usb();
        sleep_ms(g_period_ms);
    }

    L("");
    L("=== muestreo completo ===");
}

// --------------------------------------------------------------------- main

int main(void) {
    if (!lock_instance()) return 0;            // ya hay una copia corriendo

    mkdir(DIR_, 0777);
    load_cfg();

    g_log = fopen(LOG_, "w");
    if (!g_log) return 1;

    L("=== radio-diag: wave player de radio de GTA VI ===");
    L("solo lectura. no se escribe nada en la memoria del juego.");
    L("config: scan_back=%lu scan_fwd=%lu period_ms=%u samples=%u",
      g_scan_back, g_scan_fwd, g_period_ms, g_samples);

    find_usb();
    if (g_usb[0]) L("USB detectado en %s: se copia el log ahi.", g_usb);
    else          L("sin USB escribible: el log queda solo en %s", DIR_);

    remove(DUMP_);

    // Bucle de vida: esperar el juego, diagnosticar, y si se cierra, esperar de nuevo.
    for (;;) {
        L("");
        g_pid = wait_for_game();
        L("");
        L("=== juego detectado: pid=%d titulo=%s ===", (int)g_pid, TITLE);

        run_session();
        mirror_to_usb();

        L("");
        L("archivos para mandarle a Claude:");
        L("  %s  (y %s/radio-diag.log si usaste USB)", LOG_, g_usb[0] ? g_usb : "USB");
        L("  %s", DUMP_);

        // Esperar a que el proceso termine antes de volver a esperar uno nuevo.
        while (game_alive()) sleep_ms(2000);
    }

    return 0;
}
