/* SPDX-License-Identifier: GPL-3.0-or-later
 * Prueba en la PC del socket del menu web (srv.h): se lo rompe de varias formas y tiene
 * que volver a contestar solo. El reloj es simulado: no espera de verdad. */
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static double reloj = 1000.0;
static double now_s(void) { return reloj; }
static void L(const char *f, ...) { va_list a; va_start(a, f); printf("       "); vprintf(f, a); puts(""); va_end(a); }
#include "../srv.h"

static int fails;
#define CHECK(c, ...) do { int ok_ = (c); printf("%s ", ok_ ? "ok   " : "FALLA"); printf(__VA_ARGS__); puts(""); fails += !ok_; } while (0)

static struct srv s;
/* el bucle del payload: n vueltas de `paso` segundos */
static int servidas;
static void girar(int n, double paso) {
    for (int i = 0; i < n; i++) {
        int re;
        const int c = srv_accept(&s, &re);
        if (c >= 0) {
            char q[256];
            const ssize_t r = recv(c, q, sizeof q - 1, 0);
            q[r > 0 ? r : 0] = 0;
            if (strstr(q, "/api/ping")) srv_pong(&s);
            else servidas++;
            send(c, "HTTP/1.0 200 OK\r\n\r\nhola", 23, MSG_NOSIGNAL);
            close(c);
        }
        reloj += paso;
    }
}
/* una visita desde el celular */
static int visita(int port) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET, a.sin_port = htons((unsigned short)port), a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    char b[64] = "";
    if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0 && send(fd, "GET / HTTP/1.0\r\n\r\n", 18, MSG_NOSIGNAL) == 18) {
        girar(20, 0.02);
        struct timeval tv = {1, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        const ssize_t r = recv(fd, b, sizeof b - 1, 0);
        b[r > 0 ? r : 0] = 0;
    }
    close(fd);
    return strstr(b, "hola") != NULL;
}

int main(void) {
    const int P = 38080;
    srv_init(&s, P);
    CHECK(s.port == P && visita(P), "abre y contesta en el puerto pedido");
    int o = s.opens;
    girar(20000, 0.02);
    CHECK(s.opens == o && s.fd >= 0 && s.alive > reloj - SRV_PING - 2, "400 s sin visitas: se prueba solo y no lo reabre");

    shutdown(s.fd, SHUT_RDWR);                       /* el sistema mata el socket */
    girar(3, 0.02);
    CHECK(s.opens > o && visita(P), "el sistema mato el socket: vuelve");

    close(s.fd);                                     /* el descriptor quedo invalido */
    o = s.opens;
    girar(3, 0.02);
    CHECK(s.opens > o && visita(P), "descriptor invalido: vuelve");

    o = s.opens, reloj += 168000;                    /* dos dias en reposo */
    girar(3, 0.02);
    CHECK(s.opens == o + 1 && visita(P), "dos dias en reposo: vuelve");

    /* sordo sin dar error: un socket que nadie puede alcanzar */
    close(s.fd);
    s.fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in z;
    memset(&z, 0, sizeof z);
    z.sin_family = AF_INET, z.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s.fd, (struct sockaddr *)&z, sizeof z), listen(s.fd, 4), srv_nonblock(s.fd);
    o = s.opens;
    girar(2000, 0.02);
    CHECK(s.opens > o && visita(P), "sordo sin dar error: se da cuenta solo y vuelve");

    /* otro programa se queda con el puerto durante el reposo */
    srv_close(&s);
    const int otro = srv_try(P);
    girar(300, 0.02);
    CHECK(s.port == P + 1 && visita(P + 1), "otro programa ocupo el puerto: usa el siguiente (%d)", s.port);
    int todos[SRV_PORTS] = {0};
    srv_close(&s);
    for (int k = 1; k < SRV_PORTS; k++) todos[k] = srv_try(P + k);
    girar(300, 0.02);
    CHECK(s.fd < 0, "todos ocupados: espera");
    close(otro);
    for (int k = 1; k < SRV_PORTS; k++) close(todos[k]);
    girar(300, 0.02);
    CHECK(s.port == P && visita(P), "se liberaron: vuelve al primero");
    printf(fails ? "srv: %d FALLAS\n" : "srv: todo bien (%d fallas)\n", fails);
    return fails != 0;
}
