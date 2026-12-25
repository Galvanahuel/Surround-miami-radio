/* Surround Test - prueba en la PC del recorrido de carpetas (src/walk.h),
 * el mismo codigo que usan el escaner music-scan.elf y la app. */
#include <stdlib.h>
#ifdef _WIN32
#include <direct.h>
#define lstat stat
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif
#include "../src/walk.h"

static int n;
static char got[64][WALK_PATH];
static void cb(void *c, const char *p) { (void)c; if (n < 64) snprintf(got[n++], WALK_PATH, "%s", p); }
static void note(void *c, const char *what, const char *p, int m, int o, const char *ex) {
    (void)c; printf("  [%s] %s: %d musica, %d otros %s\n", what, p, m, o, ex);
}
static void mk(const char *p) { FILE *f = fopen(p, "w"); if (f) { fputs("x", f); fclose(f); } }

int main(int argc, char **argv) {
    const char *r = argc > 1 ? argv[1] : "build/walk-tree";
    char p[600];
#define D(s) (snprintf(p, sizeof p, "%s/%s", r, s), MKDIR(p))
#define F(s) (snprintf(p, sizeof p, "%s/%s", r, s), mk(p))
    D(""); D("Rock"); D("Rock/Album 1"); D(".oculta"); D("PPSA01234"); D("PPSA01234/x");
    D("sce_sys"); D("$RECYCLE.BIN"); D("CUSA12345-app");
    D("PPSA99515"); D("PPSA99515/music"); D("PPSA99515/music/Portal 2"); D("PPSA99515/sce_sys");
    F("a.mp3"); F("Rock/b.FLAC"); F("Rock/Album 1/c.wav"); F("Rock/Album 1/cover.jpg");
    F(".oculta/d.mp3"); F("PPSA01234/x/e.mp3"); F("sce_sys/f.mp3"); F("$RECYCLE.BIN/g.mp3");
    F("CUSA12345-app/h.mp3"); F("PPSA99515/music/Portal2-2x13-Want_You_Gone.mp3");
    F("PPSA99515/music/Portal 2/n.mp3"); F("PPSA99515/sce_sys/snd0.wav");
    F("i.M4A"); F("k.opus"); F("l.txt"); F("m3"); F("._j.mp3");
    walk_t w = { cb, 0, 0, 0, 0, 0, time(NULL), note };
    int k = walk_root(&w, r);
    int bad = walk_root(&w, "/no/existe/xyz");
    for (int i = 0; i < n; i++) printf("  %s\n", got[i]);
    printf("pistas %d, carpetas %d, inexistente %d, cortado %d\n", k, w.dirs, bad, w.cut);
    int ok = k == 8 && n == 8 && bad == -1 && !w.cut && w.dirs == 8;
    puts(ok ? "walk: todo bien" : "walk: FALLA");
    return !ok;
}
