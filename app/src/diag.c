/* Archivos de diagnostico. Ver diag.h.
 *
 * El informe de crash es un port a C del ejemplo crash-report de la plantilla
 * en la version de ProsperoStore (examples/crash-report/crash_report.cpp,
 * "ProsperoEden's crash/restart flow for native apps", Copyright (C) 2026
 * BlackBearReloaded, GPL-3.0-or-later): el manejador no reserva memoria, no usa
 * stdio ni locks, escribe un texto acotado con open/write/fsync y vuelve a
 * lanzar la senal con la accion por defecto. Los offsets del contexto de
 * FreeBSD (rip, rsp, rbp) son los de ese ejemplo. Lo que no se porto es el
 * reinicio automatico: aca solo se deja el informe.
 */
#include "diag.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const int k_signals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGSYS, SIGTRAP };
#define NSIG_DIAG ((int)(sizeof k_signals / sizeof k_signals[0]))

static char g_dir[128];
static char g_crash_path[160];
static char g_version[48];
static volatile char g_step[96] = "arranque";
static volatile sig_atomic_t g_reporting;
static struct timespec g_t0;

double diag_uptime(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)(t.tv_sec - g_t0.tv_sec) + (double)(t.tv_nsec - g_t0.tv_nsec) / 1e9;
}

void diag_step(const char *step) {
    size_t i = 0;
    for (; step[i] && i < sizeof g_step - 1; i++) g_step[i] = step[i];
    g_step[i] = 0;
}

/* ---- texto acotado sin formateador (como Text en crash_report.cpp) ---- */

typedef struct { char b[2048]; size_t n; } text_t;

static void t_put(text_t *t, const char *s) {
    while (*s && t->n + 1 < sizeof t->b) t->b[t->n++] = *s++;
}

static void t_putv(text_t *t, const volatile char *s) {
    while (*s && t->n + 1 < sizeof t->b) t->b[t->n++] = *s++;
}

static void t_hex(text_t *t, uint64_t v) {
    char s[17];
    for (int i = 15; i >= 0; i--) { s[i] = "0123456789abcdef"[v & 15]; v >>= 4; }
    s[16] = 0;
    t_put(t, s);
}

static void t_dec(text_t *t, uint64_t v) {
    char s[24];
    int i = 23;
    s[i] = 0;
    do { s[--i] = (char)('0' + v % 10); v /= 10; } while (v && i > 0);
    t_put(t, s + i);
}

static int write_all(const char *path, const char *data, size_t size) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return -1;
    size_t done = 0;
    while (done < size) {
        ssize_t c = write(fd, data + done, size - done);
        if (c > 0) done += (size_t)c;
        else if (c == 0 || errno != EINTR) break;
    }
    int synced = fsync(fd) == 0;
    return (close(fd) == 0 && synced && done == size) ? 0 : -1;
}

static void default_action(int sig) {
    struct sigaction a;
    memset(&a, 0, sizeof a);
    a.sa_handler = SIG_DFL;
    sigemptyset(&a.sa_mask);
    sigaction(sig, &a, NULL);
    kill(getpid(), sig);
}

static void on_crash(int sig, siginfo_t *info, void *context) {
    if (g_reporting) { default_action(sig); return; }
    g_reporting = 1;

    text_t t;
    t.n = 0;
    t_put(&t, "Surround Test: informe de crash\nversion: ");
    t_put(&t, g_version);
    t_put(&t, "\nsenal: ");
    t_dec(&t, (uint64_t)sig);
    t_put(&t, sig == SIGSEGV ? " (SIGSEGV)" : sig == SIGBUS ? " (SIGBUS)" : sig == SIGILL ? " (SIGILL)" :
              sig == SIGFPE ? " (SIGFPE)" : sig == SIGABRT ? " (SIGABRT)" : sig == SIGSYS ? " (SIGSYS)" :
              sig == SIGTRAP ? " (SIGTRAP)" : "");
    t_put(&t, "\ndireccion de la falla: 0x");
    t_hex(&t, info ? (uint64_t)(uintptr_t)info->si_addr : 0);
    if (context) {
        /* contexto de FreeBSD: el contexto de maquina empieza en el byte 64 */
        const uint64_t *r = (const uint64_t *)context + 8;
        t_put(&t, "\nrip: 0x"); t_hex(&t, r[20]);
        t_put(&t, "\nrsp: 0x"); t_hex(&t, r[23]);
        t_put(&t, "\nrbp: 0x"); t_hex(&t, r[9]);
    }
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    t_put(&t, "\nsegundos desde el arranque: ");
    t_dec(&t, (uint64_t)(now.tv_sec - g_t0.tv_sec));
    t_put(&t, "\nultimo paso: ");
    t_putv(&t, g_step);
    t_put(&t, "\n");
    write_all(g_crash_path, t.b, t.n);
    default_action(sig);
}

int diag_init(const char *dir, const char *version) {
    clock_gettime(CLOCK_MONOTONIC, &g_t0);
    snprintf(g_dir, sizeof g_dir, "%s", dir);
    snprintf(g_version, sizeof g_version, "%s", version);
    snprintf(g_crash_path, sizeof g_crash_path, "%s/crash.txt", dir);

    struct sigaction a;
    memset(&a, 0, sizeof a);
    a.sa_sigaction = on_crash;
    a.sa_flags = SA_SIGINFO;
    sigemptyset(&a.sa_mask);
    int ok = 0;
    for (int i = 0; i < NSIG_DIAG; i++)
        if (sigaction(k_signals[i], &a, NULL) == 0) ok++;
    return ok == NSIG_DIAG ? 0 : -1;
}

int diag_write(const char *name, const char *text) {
    char path[192], tmp[200];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (write_all(tmp, text, strlen(text)) != 0) return -1;
    return rename(tmp, path) == 0 ? 0 : -1;
}
