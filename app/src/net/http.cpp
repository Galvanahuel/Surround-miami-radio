// Surround Test - descargas con libcurl. Ver http.hpp.
// Copyright (C) 2026 BlackBearReloaded (multi_reader.cpp de
// ps5-native-app-boilerplate y http_curl.cpp de youtube-tv, de donde sale)
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Lo que se aprendio en consola (docs/CURL.md de la plantilla): cada handle pasa
// por console_curl_setup(), y solo se espera si una pasada no trajo nada, porque
// la espera no termina antes aunque lleguen datos.

#include "net/http.hpp"

#include "net/console_curl.h"
#include "net/yt/http.hpp"

#include "audio.h"

#include <pthread.h>
#include <strings.h>
#include <time.h>

#include <atomic>
#include <cstring>

namespace
{

constexpr std::size_t kHighWater = 1024 * 1024;

std::int64_t now_ms()
{
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
}

// Un corte por hilo: el que reproduce y el que busca.
struct Slot
{
    pthread_t thread;
    const net_ctx_t *ctx;
};
pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
Slot g_slots[8];

const char *describe(CURLcode code)
{
    switch (code)
    {
    case CURLE_OPERATION_TIMEDOUT: return "no respondió a tiempo";
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_RESOLVE_PROXY: return "no se encontró el servidor (¿hay internet?)";
    case CURLE_COULDNT_CONNECT: return "no se pudo conectar";
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CACERT_BADFILE: return "falló la conexión segura (certificado)";
    case CURLE_ABORTED_BY_CALLBACK: return "cancelado";
    case CURLE_TOO_MANY_REDIRECTS: return "demasiadas redirecciones";
    default: return curl_easy_strerror(code);
    }
}

} // namespace

void http_set_cancel(const net_ctx_t *ctx)
{
    const pthread_t self = pthread_self();
    pthread_mutex_lock(&g_lock);
    Slot *free_slot = nullptr;
    for (Slot &slot : g_slots)
    {
        if (slot.ctx != nullptr && pthread_equal(slot.thread, self))
        {
            slot.ctx = ctx;
            pthread_mutex_unlock(&g_lock);
            return;
        }
        if (slot.ctx == nullptr && free_slot == nullptr)
            free_slot = &slot;
    }
    if (free_slot != nullptr && ctx != nullptr)
    {
        free_slot->thread = self;
        free_slot->ctx = ctx;
    }
    pthread_mutex_unlock(&g_lock);
}

bool http_cancelled()
{
    const pthread_t self = pthread_self();
    const net_ctx_t *ctx = nullptr;
    pthread_mutex_lock(&g_lock);
    for (const Slot &slot : g_slots)
        if (slot.ctx != nullptr && pthread_equal(slot.thread, self))
            ctx = slot.ctx;
    pthread_mutex_unlock(&g_lock);
    return ctx != nullptr && ctx->cancelled != nullptr && ctx->cancelled(ctx->ctx) != 0;
}

int http_link_family(const std::string &url)
{
    if (url.find(".googlevideo.com/") == std::string::npos)
        return 0;
    for (const char *mark : {"?ip=", "&ip=", "/ip/"})
    {
        const std::size_t at = url.find(mark);
        if (at == std::string::npos)
            continue;
        const std::string ip = url.substr(at + 4, url.find_first_of("&/", at + 4) - (at + 4));
        if (ip.find(':') != std::string::npos || ip.find("%3A") != std::string::npos ||
            ip.find("%3a") != std::string::npos)
            return 6;
        return ip.find('.') != std::string::npos ? 4 : 0;
    }
    return 0;
}

// ---- HttpStream -------------------------------------------------------------

HttpStream::~HttpStream()
{
    close();
    if (multi_ != nullptr)
        curl_multi_cleanup(multi_);
}

void HttpStream::close()
{
    if (easy_ != nullptr)
    {
        curl_multi_remove_handle(multi_, easy_);
        curl_easy_cleanup(easy_);
        easy_ = nullptr;
    }
    curl_slist_free_all(list_);
    list_ = nullptr;
}

bool HttpStream::open(const std::string &url, const HttpOptions &options)
{
    close();
    headers_.clear();
    body_.clear();
    taken_ = 0;
    status_ = 0;
    result_ = CURLE_OK;
    headers_done_ = done_ = paused_ = false;
    receive_ms_ = options.receive_ms;
    if (multi_ == nullptr)
        multi_ = curl_multi_init();
    easy_ = multi_ != nullptr ? curl_easy_init() : nullptr;
    if (easy_ == nullptr)
    {
        result_ = CURLE_FAILED_INIT;
        return false;
    }
    console_curl_setup(easy_); // sin senales, certificados de la consola, sockets sin bloqueo
    // Las radios SHOUTcast viejas contestan "ICY 200 OK" en vez de HTTP.
    static curl_slist icy_ok = {const_cast<char *>("ICY 200 OK"), nullptr};
    for (const std::string &line : options.headers)
        if (curl_slist *longer = curl_slist_append(list_, line.c_str()))
            list_ = longer;
    curl_easy_setopt(easy_, CURLOPT_URL, url.c_str());
    if (const int family = http_link_family(url))
        curl_easy_setopt(easy_, CURLOPT_IPRESOLVE,
                         static_cast<long>(family == 6 ? CURL_IPRESOLVE_V6 : CURL_IPRESOLVE_V4));
    curl_easy_setopt(easy_, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
    curl_easy_setopt(easy_, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(easy_, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(easy_, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(easy_, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(easy_, CURLOPT_HTTP200ALIASES, &icy_ok);
    curl_easy_setopt(easy_, CURLOPT_CONNECTTIMEOUT_MS, options.connect_ms);
    curl_easy_setopt(easy_, CURLOPT_HEADERFUNCTION, &HttpStream::on_header);
    curl_easy_setopt(easy_, CURLOPT_HEADERDATA, this);
    curl_easy_setopt(easy_, CURLOPT_WRITEFUNCTION, &HttpStream::on_body);
    curl_easy_setopt(easy_, CURLOPT_WRITEDATA, this);
    if (list_ != nullptr)
        curl_easy_setopt(easy_, CURLOPT_HTTPHEADER, list_);
    if (!options.user_agent.empty())
        curl_easy_setopt(easy_, CURLOPT_USERAGENT, options.user_agent.c_str());
    if (!options.range.empty())
        curl_easy_setopt(easy_, CURLOPT_RANGE, options.range.c_str());
    if (curl_multi_add_handle(multi_, easy_) != CURLM_OK)
    {
        result_ = CURLE_FAILED_INIT;
        return false;
    }

    const std::int64_t deadline = now_ms() + options.connect_ms + options.receive_ms;
    while (!headers_done_ && !done_)
    {
        if (http_cancelled())
            result_ = CURLE_ABORTED_BY_CALLBACK;
        else if (now_ms() > deadline)
            result_ = CURLE_OPERATION_TIMEDOUT;
        if (result_ != CURLE_OK)
            return false;
        drive();
    }
    return headers_done_ || result_ == CURLE_OK;
}

int HttpStream::read(void *data, std::size_t size)
{
    if (easy_ == nullptr || size == 0)
        return easy_ == nullptr ? -1 : 0;
    const std::int64_t since = now_ms();
    for (;;)
    {
        const std::size_t available = body_.size() - taken_;
        if (available != 0)
        {
            const std::size_t count = available < size ? available : size;
            std::memcpy(data, body_.data() + taken_, count);
            taken_ += count;
            if (taken_ == body_.size())
            {
                body_.clear();
                taken_ = 0;
            }
            else if (taken_ >= kHighWater)
            {
                body_.erase(0, taken_);
                taken_ = 0;
            }
            if (paused_ && body_.size() - taken_ < kHighWater / 2)
            {
                paused_ = false;
                curl_easy_pause(easy_, CURLPAUSE_CONT);
            }
            return static_cast<int>(count);
        }
        if (done_)
            return result_ == CURLE_OK ? 0 : -1;
        if (http_cancelled())
            result_ = CURLE_ABORTED_BY_CALLBACK;
        else if (now_ms() - since > receive_ms_)
            result_ = CURLE_OPERATION_TIMEDOUT;
        if (result_ != CURLE_OK)
        {
            done_ = true;
            return -1;
        }
        drive();
    }
}

void HttpStream::drive()
{
    const std::size_t before = body_.size();
    const bool had_headers = headers_done_;
    int running = 0;
    curl_multi_perform(multi_, &running);
    int queued = 0;
    while (const CURLMsg *message = curl_multi_info_read(multi_, &queued))
    {
        if (message->msg == CURLMSG_DONE && message->easy_handle == easy_)
        {
            done_ = true;
            result_ = message->data.result;
            if (status_ == 0)
                curl_easy_getinfo(easy_, CURLINFO_RESPONSE_CODE, &status_);
        }
    }
    if (body_.size() == before && headers_done_ == had_headers && !done_)
    {
        int ready = 0;
        curl_multi_poll(multi_, nullptr, 0, 10, &ready);
    }
}

std::size_t HttpStream::on_header(char *data, std::size_t size, std::size_t count, void *user)
{
    auto *self = static_cast<HttpStream *>(user);
    const std::size_t total = size * count;
    if (total >= 4 && (std::memcmp(data, "HTTP", 4) == 0 || std::memcmp(data, "ICY ", 4) == 0))
        self->headers_.clear(); // lo que dijo una redireccion no cuenta
    if (self->headers_.size() < 64 * 1024)
        self->headers_.append(data, total);
    if (total <= 2) // la linea vacia que cierra la cabecera
    {
        long status = 0;
        curl_easy_getinfo(self->easy_, CURLINFO_RESPONSE_CODE, &status);
        if (status >= 200 && !(status >= 300 && status < 400 && status != 304))
        {
            self->status_ = status;
            self->headers_done_ = true;
        }
    }
    return total;
}

std::size_t HttpStream::on_body(char *data, std::size_t size, std::size_t count, void *user)
{
    auto *self = static_cast<HttpStream *>(user);
    if (self->body_.size() - self->taken_ >= kHighWater)
    {
        self->paused_ = true;
        return CURL_WRITEFUNC_PAUSE; // libcurl guarda este pedazo y lo vuelve a ofrecer
    }
    if (!self->headers_done_)
    {
        curl_easy_getinfo(self->easy_, CURLINFO_RESPONSE_CODE, &self->status_);
        self->headers_done_ = true;
    }
    self->body_.append(data, size * count);
    return size * count;
}

std::string HttpStream::header(const char *name) const
{
    const std::size_t length = std::strlen(name);
    std::size_t at = 0;
    while (at < headers_.size())
    {
        std::size_t end = headers_.find('\n', at);
        if (end == std::string::npos)
            end = headers_.size();
        if (end - at > length && headers_[at + length] == ':' &&
            strncasecmp(headers_.c_str() + at, name, length) == 0)
        {
            std::size_t from = at + length + 1;
            while (from < end && headers_[from] == ' ')
                ++from;
            std::size_t to = end;
            while (to > from && (headers_[to - 1] == '\r' || headers_[to - 1] == ' '))
                --to;
            std::string value = headers_.substr(from, to - from);
            for (char &c : value)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c + ('a' - 'A'));
            return value;
        }
        at = end + 1;
    }
    return {};
}

std::string HttpStream::url() const
{
    const char *text = nullptr;
    if (easy_ != nullptr)
        curl_easy_getinfo(easy_, CURLINFO_EFFECTIVE_URL, &text);
    return text != nullptr ? text : "";
}

std::int64_t HttpStream::content_length() const
{
    curl_off_t length = -1;
    if (easy_ != nullptr)
        curl_easy_getinfo(easy_, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
    return static_cast<std::int64_t>(length);
}

std::string HttpStream::error() const
{
    if (result_ != CURLE_OK)
        return describe(result_);
    return status_ >= 400 ? "el servidor contestó error " + std::to_string(status_) : std::string();
}

// ---- los pedidos chicos del cliente de YouTube y del catalogo de radios ------

namespace
{
struct Sink
{
    std::string *body;
    std::size_t limit;
};

std::size_t on_write(char *data, std::size_t size, std::size_t count, void *user)
{
    auto *sink = static_cast<Sink *>(user);
    const std::size_t bytes = size * count;
    const std::size_t room = sink->limit > sink->body->size() ? sink->limit - sink->body->size() : 0;
    sink->body->append(data, bytes < room ? bytes : room);
    return bytes;
}

int on_progress(void *, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    return http_cancelled() ? 1 : 0;
}

// Por donde se le habla a YouTube: 6 o 4. El freno "confirm you're not a bot" es
// por direccion, y el 29/12/2026 la IPv4 de la casa estaba frenada y la IPv6 no.
std::atomic<int> g_route{6};

yt::http::Response transfer(const yt::http::Request &request, long resolve)
{
    yt::http::Response response;
    CURL *easy = curl_easy_init();
    if (easy == nullptr)
    {
        response.error = "sin memoria";
        return response;
    }
    console_curl_setup(easy);
    Sink sink{&response.body, request.max_bytes};
    curl_slist *headers = nullptr;
    for (const yt::http::Header &header : request.headers)
        if (curl_slist *longer = curl_slist_append(headers, (header.name + ": " + header.value).c_str()))
            headers = longer;
    const long timeout = request.timeout_s > 0 ? request.timeout_s : 20L;
    curl_easy_setopt(easy, CURLOPT_URL, request.url.c_str());
#ifdef TEST_SERVER
    const char *protocols = "http";
#else
    const char *protocols = "https";
#endif
    curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, protocols);
    curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, protocols);
    curl_easy_setopt(easy, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(easy, CURLOPT_TIMEOUT, timeout);
    // Con la IPv6 rota no se espera todo el plazo: atras esta la IPv4.
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, resolve == CURL_IPRESOLVE_V6 && timeout > 4 ? 4L : timeout);
    curl_easy_setopt(easy, CURLOPT_IPRESOLVE, resolve);
    curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, on_progress);
    if (headers != nullptr)
        curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers);
    if (request.method == "POST")
    {
        curl_easy_setopt(easy, CURLOPT_POST, 1L);
        curl_easy_setopt(easy, CURLOPT_POSTFIELDS, request.body.data());
        curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(request.body.size()));
    }
    const CURLcode code = curl_easy_perform(easy);
    curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &response.status);
    if (code != CURLE_OK)
        response.error = describe(code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(easy);
    return response;
}

// Una linea en el registro cada vez que cambia el camino.
void note_route(int family)
{
    static std::atomic<int> last{0};
    if (last.exchange(family) != family)
        lg("red: YouTube contesta por IPv%d", family);
}
} // namespace

bool yt::http::switch_route()
{
    if (!console_curl_has_ipv6())
        return false;
    const int route = g_route.load() == 6 ? 4 : 6;
    g_route.store(route);
    lg("red: YouTube, ahora por IPv%d", route);
    return true;
}

yt::http::Response yt::http::perform(const Request &request)
{
    if (!request.two_routes)
        return transfer(request, CURL_IPRESOLVE_WHATEVER);
    if (g_route.load() == 6 && console_curl_has_ipv6())
    {
        Response response = transfer(request, CURL_IPRESOLVE_V6);
        if (response.status != 0)
            note_route(6);
        if (response.status != 0 || response.error.empty() || http_cancelled())
            return response;
        lg("red: YouTube por IPv6: %s; sigo por IPv4", response.error.c_str());
        g_route.store(4);
    }
    Response response = transfer(request, CURL_IPRESOLVE_V4);
    if (response.status != 0)
        note_route(4);
    return response;
}
