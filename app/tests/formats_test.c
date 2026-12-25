/* Surround Test - prueba en la PC de los formatos (src/decode.c real).
 *
 * Los archivos los genera tests/make_formats.sh. El numero antes de la
 * extension es la cantidad de canales; en el canal k suena un tono de
 * 300 + 200*k Hz, asi que un canal cambiado de lugar se nota. Despues se
 * recorta y se ensucia cada archivo: tiene que fallar sin caerse.
 *
 *   formats_test <carpeta>          prueba completa
 *   formats_test -v archivo...      decodifica archivos sueltos e informa
 */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/decode.h"

#define CAP (48000 * 6)
static float pcm[CAP * DEC_MAX_CH], blk[1024 * DEC_MAX_CH];
static int fails, done;

/* Amplitud de una frecuencia en un canal (proyeccion sobre seno y coseno). */
static double amp(int ch, int c, double hz, unsigned a, unsigned n) {
    double s = 0, k = 0;
    for (unsigned i = 0; i < n; i++) {
        double w = 2 * M_PI * hz * i / 48000.0, v = pcm[(size_t)(a + i) * (size_t)ch + (size_t)c];
        s += v * sin(w), k += v * cos(w);
    }
    return 2 * sqrt(s * s + k * k) / n;
}

static unsigned decode(const char *path, char *info, size_t in, int *ch, double *total) {
    char err[200] = "";
    dec_t *d = dec_open(path, err, sizeof err);
    *ch = 0, *total = 0;
    if (!d) { snprintf(info, in, "%s", err); return 0; }
    *ch = dec_channels(d);
    *total = (double)dec_total_frames(d) / dec_rate(d);
    snprintf(info, in, "%s %u Hz %d can.", dec_kind(d), dec_rate(d), *ch);
    unsigned w = 0, n;
    while ((n = dec_read48k(d, blk, 1024)) > 0) {
        if (w + n <= CAP) memcpy(pcm + (size_t)w * (size_t)*ch, blk, sizeof(float) * n * (size_t)*ch);
        w += n;
        if (n < 1024) break;
    }
    dec_close(d);
    return w;
}

static void check_file(const char *path, const char *name) {
    char info[256];
    int ch;
    double total;
    unsigned n = decode(path, info, sizeof info, &ch, &total);
    int ok;
    if (!strncmp(name, "no_", 3)) {
        ok = n == 0 && strstr(info, "no soportado");
    } else {
        const int mono = !strncmp(name, "mono_", 5);     /* el mismo tono en los dos canales */
        int want = atoi(strrchr(name, '_') + 1);
        ok = ch == want && n > 48000 * 29 / 10 && n < 48000 * 32 / 10 && (total == 0 || fabs(total - 3) < 0.15);
        for (int c = 0; ok && c < ch; c++) {
            if (ch == 6 && c == 3) {        /* el LFE: los codecs le recortan los agudos */
                for (int k = 0; k < ch; k++) if (k != 3 && amp(ch, c, 300 + 200 * k, 48000, 48000) > 0.05) ok = 0;
                continue;
            }
            for (int k = 0; k < ch; k++) {
                double a = amp(ch, c, 300 + 200 * k, 48000, 48000);
                if (k == (mono ? 0 : c) ? fabs(a - 0.25) > 0.04 : a > 0.03) {
                    printf("    canal %d, tono %d: %.3f\n", c, k, a);
                    ok = 0;
                }
            }
        }
    }
    printf("  [%s] %-24s %s, %.2f s (dice %.2f)\n", ok ? "ok" : "FALLA", name, info, n / 48000.0, total);
    if (!ok) fails++;
    done++;
}

/* Archivos rotos: recortados o con bytes cambiados. Solo importa no caerse. */
static void fuzz(const char *path, const char *tmp) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    static unsigned char b[1 << 20];
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    unsigned r = 12345;
    for (int t = 0; t < 24; t++) {
        static unsigned char m[1 << 20];
        memcpy(m, b, n);
        size_t len = n;
        if (t % 3 == 0) len = n * (size_t)(t + 1) / 26;
        for (int k = 0; t % 3 && k < 12; k++) {
            r = r * 1103515245u + 12345u;
            size_t zone = t % 3 == 1 && n > 2048 ? 2048 : n;
            size_t at = (r >> 8) % zone;
            if (t % 6 >= 4 && n > 4096) at = n - 1 - at % 4096;     /* el moov al final */
            m[at] = (unsigned char)(r >> 3);
        }
        f = fopen(tmp, "wb");
        if (!f) return;
        fwrite(m, 1, len, f);
        fclose(f);
        char info[256];
        int ch;
        double total;
        decode(tmp, info, sizeof info, &ch, &total);
    }
    remove(tmp);
}

int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "-v")) {
        for (int i = 2; i < argc; i++) {
            char info[256];
            int ch;
            double total;
            unsigned n = decode(argv[i], info, sizeof info, &ch, &total);
            printf("%s: %s, %.1f s (dice %.1f)\n", argv[i], info, n / 48000.0, total);
        }
        return 0;
    }
    const char *dir = argc > 1 ? argv[1] : "build/formatos";
    DIR *d = opendir(dir);
    if (!d) { printf("no se puede abrir %s\n", dir); return 1; }
    struct dirent *e;
    char p[600], tmp[600];
    snprintf(tmp, sizeof tmp, "%s/../roto.tmp", dir);
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        check_file(p, e->d_name);
        fuzz(p, tmp);
    }
    closedir(d);
    if (done < 18) { printf("faltan archivos: %d\n", done); fails++; }
    printf("formatos: %s (%d fallas)\n", fails ? "HAY FALLAS" : "todo bien", fails);
    return fails != 0;
}
