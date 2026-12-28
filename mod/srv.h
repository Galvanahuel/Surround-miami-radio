/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * El socket del menu web, que se revive solo.
 *
 * La v4 abria el puerto una sola vez, al cargar el payload, y no miraba los errores de
 * accept(). En las sesiones posteriores al modo reposo (28/12/2026) el menu no contesto
 * nunca mas, aunque el mod seguia andando. Aca el puerto se vuelve a abrir si:
 *   - accept() da un error que no sea "no hay nadie";
 *   - paso mucho tiempo sin que el mod corriera (la consola estuvo en reposo);
 *   - el mod se llama a si mismo por el puerto y no se contesta (srv_ping).
 * Si otro programa se quedo con el puerto (el Homebrew Launcher de websrv tambien usa el
 * 8080), se prueba el siguiente: SRV_PORTS puertos seguidos.
 *
 * Solo POSIX, sin nada de la consola: se prueba en la PC (tests/srv_test.c).
 * Quien lo incluye define antes  static double now_s(void)  y  static void L(...).
 */
#ifndef RS_SRV_H
#define RS_SRV_H

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define SRV_PORTS  4        /* puertos que se prueban, desde el primero */
#define SRV_SLEPT  10.0     /* segundos sin atender = la consola estuvo en reposo */
#define SRV_RETRY  3.0      /* si no se pudo abrir, cada cuanto se intenta */
#define SRV_PING   15.0     /* sin visitas en este tiempo, se prueba solo */
#define SRV_PONG   3.0      /* cuanto se espera la propia respuesta */

struct srv {
    int fd, port, first;    /* port: el que quedo (0 = cerrado); first: el preferido */
    int opens;              /* veces que se abrio */
    double seen;            /* ultima vuelta */
    double next;            /* proximo intento de abrir */
    double alive;           /* ultima prueba de que contesta */
    int ping;               /* conexion propia en curso (-1 = ninguna) */
    double ping_t;
};

static void srv_close(struct srv *s) {
    if (s->fd >= 0) close(s->fd);
    if (s->ping >= 0) close(s->ping);
    s->fd = s->ping = -1, s->port = 0;
}

static int srv_nonblock(int fd) { return fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }

static int srv_try(int port) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 8) != 0 || srv_nonblock(fd) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Cierra lo que haya y abre de nuevo. Devuelve 1 si quedo abierto. */
static int srv_open(struct srv *s, const char *why) {
    const int was = s->port;
    srv_close(s);
    const double t = now_s();
    for (int k = 0; k < SRV_PORTS && s->fd < 0; k++)
        if ((s->fd = srv_try(s->first + k)) >= 0) s->port = s->first + k;
    s->next = t + SRV_RETRY, s->alive = t;
    if (s->fd < 0) {
        if (was || !s->opens) L("menu web: ningun puerto libre entre %d y %d (%s, error %d): sigo intentando", s->first,
                                s->first + SRV_PORTS - 1, why, errno);
        return 0;
    }
    s->opens++;
    L("menu web: abierto en el puerto %d (%s)", s->port, why);
    return 1;
}

static void srv_init(struct srv *s, int port) {
    memset(s, 0, sizeof *s);
    s->fd = s->ping = -1, s->first = port, s->seen = now_s();
    srv_open(s, "al cargar");
}

/* La prueba contesto: la llama quien atiende /api/ping. */
static void srv_pong(struct srv *s) {
    s->alive = now_s();
    if (s->ping >= 0) close(s->ping), s->ping = -1;
}

/* El mod se visita a si mismo. La conexion queda en la cola de listen() y la atiende el
 * mismo bucle en la vuelta siguiente, asi que nunca bloquea. */
static void srv_ping(struct srv *s) {
    s->ping = socket(AF_INET, SOCK_STREAM, 0);
    s->ping_t = now_s();
    if (s->ping < 0) return;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)s->port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    static const char q[] = "GET /api/ping HTTP/1.0\r\n\r\n";
    struct timeval tv = {0, 100000};
    setsockopt(s->ping, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(s->ping, (struct sockaddr *)&a, sizeof a) != 0 ||
        send(s->ping, q, sizeof q - 1, MSG_NOSIGNAL) != (ssize_t)(sizeof q - 1)) {
        close(s->ping);
        s->ping = -1;        /* ping_t queda: cuenta como intento fallido */
    }
}

/* Una vuelta. Devuelve una conexion para atender (bloqueante, con tope de tiempo) o -1.
 * *reopened = 1 si se volvio a abrir. */
static int srv_accept(struct srv *s, int *reopened) {
    const double t = now_s(), idle = t - s->seen;
    s->seen = t;
    *reopened = 0;
    if (s->fd < 0) {
        if (t >= s->next) *reopened = srv_open(s, "reintento");
        return -1;
    }
    if (idle > SRV_SLEPT) {
        L("menu web: %.0f s sin correr (reposo?)", idle);
        *reopened = srv_open(s, "despues de una pausa larga");
        return -1;
    }
    const int c = accept(s->fd, NULL, NULL);
    if (c < 0) {
        const int e = errno;
        if (e != EAGAIN && e != EWOULDBLOCK && e != EINTR && e != ECONNABORTED) {
            L("menu web: accept dio el error %d", e);
            *reopened = srv_open(s, "se habia caido");
            return -1;
        }
        if (s->ping_t > s->alive) {                       /* hay una prueba sin contestar */
            if (t - s->ping_t > SRV_PONG) {
                s->ping_t = 0;
                *reopened = srv_open(s, "no se contestaba a si mismo");
            }
        } else if (t - s->alive > SRV_PING) srv_ping(s);
        return -1;
    }
    /* En FreeBSD el socket aceptado hereda O_NONBLOCK. */
    const int fl = fcntl(c, F_GETFL, 0);
    if (fl >= 0) fcntl(c, F_SETFL, fl & ~O_NONBLOCK);
    struct timeval tv = {0, 150000};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    return c;
}

#endif
