/* Surround Test - ver phone.h. */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "audio.h"
#include "phone.h"
#include "phone_page.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define QUEUE 8

static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static int             g_port;
static phone_cmd_t     g_q[QUEUE];
static int             g_qn;
static phone_list_t    g_l;
static ol_item_t      *g_items;
static unsigned char   g_fav[OL_MAX_RESULTS];

void phone_publish(const phone_list_t *l) {
    pthread_mutex_lock(&g_mx);
    if (!g_items) g_items = calloc(OL_MAX_RESULTS, sizeof *g_items);
    g_l = *l;
    if (!g_items || g_l.n < 0) g_l.n = 0;
    if (g_l.n > OL_MAX_RESULTS) g_l.n = OL_MAX_RESULTS;
    if (g_l.n) {
        memcpy(g_items, l->items, sizeof *g_items * (size_t)g_l.n);
        memcpy(g_fav, l->fav, (size_t)g_l.n);
    }
    pthread_mutex_unlock(&g_mx);
}

int phone_poll(phone_cmd_t *c) {
    pthread_mutex_lock(&g_mx);
    const int have = g_qn > 0;
    if (have) {
        *c = g_q[0];
        memmove(g_q, g_q + 1, sizeof g_q[0] * (size_t)--g_qn);
    }
    pthread_mutex_unlock(&g_mx);
    return have;
}

/* La direccion propia: "conectar" un socket UDP no manda nada, pero hace que el
 * sistema elija la interfaz (lo mismo que hace miami-ytradio). */
void phone_address(char *out, size_t n) {
    out[0] = 0;
    if (!g_port) return;
    const int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;
    struct sockaddr_in a, me;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    a.sin_addr.s_addr = htonl(0x08080808);
    socklen_t l = sizeof me;
    if (connect(s, (struct sockaddr *)&a, sizeof a) == 0 && getsockname(s, (struct sockaddr *)&me, &l) == 0) {
        const uint32_t ip = ntohl(me.sin_addr.s_addr);
        if (ip) snprintf(out, n, "http://%u.%u.%u.%u:%d", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255, g_port);
    }
    close(s);
}

/* ------------------------------------------------------------ respuesta */

typedef struct { char *b; size_t n, cap; } buf_t;

static void put(buf_t *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        const size_t cap = (b->cap + n + 1) * 2;
        char *p = realloc(b->b, cap);
        if (!p) return;
        b->b = p, b->cap = cap;
    }
    memcpy(b->b + b->n, s, n);
    b->n += n;
    b->b[b->n] = 0;
}

static void putf(buf_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void putf(buf_t *b, const char *fmt, ...) {
    char t[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if (n > 0) put(b, t, (size_t)n < sizeof t ? (size_t)n : sizeof t - 1);
}

/* Un texto como cadena JSON. */
static void puts_json(buf_t *b, const char *s) {
    put(b, "\"", 1);
    for (; *s; s++) {
        const unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { put(b, "\\", 1); put(b, s, 1); }
        else if (c < 0x20) putf(b, "\\u%04x", c);
        else put(b, s, 1);
    }
    put(b, "\"", 1);
}

static void send_all(int fd, const char *p, size_t n) {
    while (n) {
        const ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) return;
        p += w;
        n -= (size_t)w;
    }
}

static void reply(int fd, const char *status, const char *type, const char *body, size_t n) {
    char h[256];
    const int k = snprintf(h, sizeof h, "HTTP/1.1 %s\r\nContent-Type: %s; charset=utf-8\r\nContent-Length: %zu\r\n"
                           "Cache-Control: no-store\r\nConnection: close\r\n\r\n", status, type, n);
    send_all(fd, h, (size_t)k);
    send_all(fd, body, n);
}

/* El estado. La lista va solo si el celular tiene otra (gen). */
static void reply_state(int fd, unsigned have) {
    buf_t b = { NULL, 0, 0 };
    st_status_t st;
    au_status_t au;
    au_cfg_t c;
    st_get(&st);
    au_get_status(&au);
    au_get_cfg(&c);
    putf(&b, "{\"estado\":\"%s\",\"online\":%d,\"titulo\":", st_state_name(st.state), au.online);
    puts_json(&b, au.online ? st.item.title : au.playing ? au.src : "");
    put(&b, ",\"ahora\":", 9);
    puts_json(&b, au.online ? st.now : "");
    put(&b, ",\"error\":", 9);
    puts_json(&b, au.online ? st.err : au.err);
    put(&b, ",\"info\":", 8);
    puts_json(&b, au.info);
    putf(&b, ",\"pos\":%.0f,\"largo\":%.0f,\"vol\":%d,\"mezcla\":%d,\"mando\":%d", au.pos_s, au.len_s,
         (int)(c.master * 100 + 0.5f), c.mix_mode, c.pad_mode);
    pthread_mutex_lock(&g_mx);
    putf(&b, ",\"gen\":%u,\"busca\":%d,\"encabezado\":", g_l.gen, g_l.busy);
    puts_json(&b, g_l.heading);
    put(&b, ",\"aviso\":", 9);
    puts_json(&b, g_l.err);
    if (g_l.gen != have) {
        put(&b, ",\"lista\":[", 10);
        for (int i = 0; i < g_l.n; i++) {
            put(&b, i ? ",{\"t\":" : "{\"t\":", i ? 6 : 5);
            puts_json(&b, g_items[i].title[0] ? g_items[i].title : g_items[i].ref);
            put(&b, ",\"s\":", 5);
            puts_json(&b, g_items[i].sub);
            putf(&b, ",\"l\":%d,\"v\":%d,\"f\":%d}", g_items[i].len_s, g_items[i].live, g_fav[i]);
        }
        put(&b, "]", 1);
    }
    pthread_mutex_unlock(&g_mx);
    put(&b, "}", 1);
    if (b.b) reply(fd, "200 OK", "application/json", b.b, b.n);
    free(b.b);
}

/* ------------------------------------------------------------- pedidos */

static int hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* El valor de 'name' en la parte ?a=1&b=2 de la direccion. */
static int param(const char *q, const char *name, char *out, size_t n) {
    const size_t k = strlen(name);
    out[0] = 0;
    while (q && *q) {
        if (!strncmp(q, name, k) && q[k] == '=') {
            size_t w = 0;
            for (q += k + 1; *q && *q != '&' && w + 1 < n; q++) {
                char c = *q;
                if (c == '+') c = ' ';
                else if (c == '%' && hex(q[1]) >= 0 && hex(q[2]) >= 0) { c = (char)(hex(q[1]) << 4 | hex(q[2])); q += 2; }
                if ((unsigned char)c >= 0x20) out[w++] = c;
            }
            out[w] = 0;
            return 1;
        }
        q = strchr(q, '&');
        if (q) q++;
    }
    return 0;
}

static int param_int(const char *q, const char *name) {
    char t[32];
    return param(q, name, t, sizeof t) ? atoi(t) : 0;
}

/* Los registros, para leerlos desde la PC sin el mod cargado: solo estos, y si
 * el archivo es grande, el final. */
static char g_dir[96];

void phone_logs(const char *dir) { snprintf(g_dir, sizeof g_dir, "%s", dir); }

static int reply_log(int fd, const char *name) {
    static const char *const names[] = { "log.txt", "log.prev.txt", "crash.txt", "crash.prev.txt", "system.txt" };
    const long most = 512 * 1024;
    int known = 0;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) known |= !strcmp(name, names[i]);
    if (!known || !g_dir[0]) return 0;
    char path[160];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (size > most) size = most;
    char *b = size >= 0 && fseek(f, -size, SEEK_END) == 0 ? malloc((size_t)size + 1) : NULL;
    const size_t n = b ? fread(b, 1, (size_t)size, f) : 0;
    fclose(f);
    if (b) reply(fd, "200 OK", "text/plain", b, n);
    free(b);
    return b != NULL;
}

static void handle(int fd) {
    char r[4096];
    size_t n = 0;
    while (n + 1 < sizeof r) {
        const ssize_t k = recv(fd, r + n, sizeof r - 1 - n, 0);
        if (k <= 0) return;
        n += (size_t)k;
        r[n] = 0;
        if (strstr(r, "\r\n\r\n")) break;
    }
    /* Solo por la direccion IP, y las acciones con una cabecera que una pagina
     * ajena no puede mandar: asi ninguna web abierta en el celular la maneja. */
    const char *host = strstr(r, "\r\nHost: ");
    if (!host) host = strstr(r, "\r\nhost: ");
    if (!host || host[8] < '0' || host[8] > '9') { reply(fd, "403 Forbidden", "text/plain", "", 0); return; }
    const int post = !strncmp(r, "POST ", 5);
    if (!post && strncmp(r, "GET ", 4) != 0) { reply(fd, "405 Method Not Allowed", "text/plain", "", 0); return; }
    const int ours = strstr(r, "\r\nX-Surround: 1") || strstr(r, "\r\nx-surround: 1");
    char *path = r + (post ? 5 : 4);
    path[strcspn(path, " \r\n")] = 0;
    char *q = strchr(path, '?');
    if (q) *q++ = 0;

    if (!post && !strcmp(path, "/")) reply(fd, "200 OK", "text/html", PHONE_PAGE, sizeof PHONE_PAGE - 1);
    else if (!post && !strcmp(path, "/api")) reply_state(fd, (unsigned)param_int(q, "gen"));
    else if (!post && !strncmp(path, "/registro/", 10) && reply_log(fd, path + 10)) return;
    else if (post && !strcmp(path, "/api") && ours) {
        static const char *const ops[] = { "", "buscar", "favoritos", "tocar", "favorito", "parar", "saltar", "volumen", "mezcla", "mando" };
        char op[24];
        phone_cmd_t c;
        memset(&c, 0, sizeof c);
        param(q, "op", op, sizeof op);
        for (int i = 1; i < (int)(sizeof ops / sizeof ops[0]); i++) if (!strcmp(op, ops[i])) c.op = i;
        c.a = param_int(q, "a");
        c.gen = (unsigned)param_int(q, "gen");
        param(q, "t", c.text, sizeof c.text);
        pthread_mutex_lock(&g_mx);
        if (c.op && g_qn < QUEUE) g_q[g_qn++] = c;
        pthread_mutex_unlock(&g_mx);
        reply(fd, c.op ? "200 OK" : "400 Bad Request", "application/json", "{}", 2);
    } else reply(fd, "404 Not Found", "text/plain", "", 0);
}

static void *server(void *arg) {
    const int s = (int)(intptr_t)arg;
    for (;;) {
        const int fd = accept(s, NULL, NULL);
        if (fd < 0) { usleep(200000); continue; }
        const struct timeval t = { 3, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof t);
        handle(fd);
        shutdown(fd, SHUT_WR);
        close(fd);
    }
    return NULL;
}

int phone_start(void) {
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { lg("celular: socket fallo (%d)", errno); return -1; }
    const int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    int port = 0;
    for (int p = 8090; p < 8094 && !port; p++) {         /* el 8080 es del mod */
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)p);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(s, (struct sockaddr *)&a, sizeof a) == 0) port = p;
    }
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    int rc = -1;
    if (port && listen(s, 8) == 0) rc = pthread_create(&t, &at, server, (void *)(intptr_t)s);
    pthread_attr_destroy(&at);
    if (rc != 0) { lg("celular: no se pudo atender (puerto %d, errno %d)", port, errno); close(s); return -1; }
    pthread_detach(t);
    g_port = port;
    lg("celular: atendiendo en el puerto %d", port);
    return 0;
}
