// Surround Test - busquedas en segundo plano: YouTube y el catalogo publico de
// radios (radio-browser.info).
// SPDX-License-Identifier: GPL-3.0-or-later

#include "net/http.hpp"
#include "net/links.hpp"
#include "net/third_party/yyjson/yyjson.h"
#include "net/yt/http.hpp"
#include "net/yt/innertube.hpp"
#include "net/yt/log.hpp"

#include "audio.h"
#ifdef __PROSPERO__
#include "heap.h"
extern "C" void diag_step(const char *step); // diag.h, solo en la consola
#endif

#include <pthread.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

void yt::log::line(const char *format, ...)
{
    char text[700];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(text, sizeof text, format, arguments);
    va_end(arguments);
    lg("yt: %s", text);
}

namespace
{

pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_wake = PTHREAD_COND_INITIALIZER;
bool g_ready = false;

// el pedido
int g_what;
std::string g_text;
unsigned g_wanted = 0;

// el resultado
ol_search_t g_state;
std::vector<ol_item_t> g_items;

// Deja en crash.txt y en log.txt por donde iba la busqueda y cuanta memoria usa.
void trace(const char *step, bool memory)
{
#ifdef __PROSPERO__
    diag_step(step);
    if (memory)
    {
        std::size_t size, live, peak, misses;
        heap_stats(&size, &live, &peak, &misses);
        lg("memoria: %zu KB en uso, maximo %zu KB, bloque de %zu KB, %zu pedidos afuera", live / 1024, peak / 1024,
           size / 1024, misses);
    }
#else
    (void)step;
    (void)memory;
#endif
}

int stale(void *context)
{
    pthread_mutex_lock(&g_lock);
    const int is = *static_cast<unsigned *>(context) != g_wanted;
    pthread_mutex_unlock(&g_lock);
    return is;
}

// Copia un texto en una linea, sin cortar un caracter UTF-8 por la mitad.
void copy(char *out, std::size_t size, const std::string &text)
{
    std::size_t w = 0;
    bool space = true;
    for (char c : text)
    {
        const bool blank = static_cast<unsigned char>(c) <= ' ';
        if (blank && space)
            continue;
        if (w + 1 >= size)
            break;
        out[w++] = blank ? ' ' : c;
        space = blank;
    }
    if (w + 1 >= size)
    {
        while (w > 0 && (static_cast<unsigned char>(out[w - 1]) & 0xC0) == 0x80)
            --w;
        if (w > 0 && static_cast<unsigned char>(out[w - 1]) >= 0xC0)
            --w;
    }
    while (w > 0 && out[w - 1] == ' ')
        --w;
    out[w] = '\0';
}

std::string field(yyjson_val *object, const char *name)
{
    const char *text = yyjson_get_str(yyjson_obj_get(object, name));
    return text != nullptr ? text : "";
}

std::string escape(const std::string &text)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (char c : text)
    {
        const auto byte = static_cast<unsigned char>(c);
        if ((byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
            byte == '-' || byte == '_' || byte == '.')
            out += c;
        else
        {
            out += '%';
            out += hex[byte >> 4];
            out += hex[byte & 15];
        }
    }
    return out;
}

void add_videos(const yt::FeedPage &page, std::set<std::string> *seen, std::vector<ol_item_t> *out)
{
    for (const yt::FeedItem &video : page.items)
    {
        if (out->size() >= OL_MAX_RESULTS || video.video_id.size() != 11 || !seen->insert(video.video_id).second)
            continue;
        ol_item_t item{};
        item.kind = OL_YOUTUBE;
        copy(item.ref, sizeof item.ref, video.video_id);
        copy(item.title, sizeof item.title, video.title);
        copy(item.sub, sizeof item.sub, video.author);
        item.len_s = static_cast<int>(video.length_s);
        item.live = video.live ? 1 : 0;
        out->push_back(item);
    }
}

constexpr int kMaxRadios = 100; // las mas escuchadas alcanzan

bool radios(const std::string &filter, std::vector<ol_item_t> *out, std::string *error)
{
    // "all" reparte entre los servidores del catalogo; los otros, por si falla.
#ifdef TEST_SERVER
    static const char *const hosts[] = {TEST_SERVER "/caido", TEST_SERVER};
#else
    static const char *const hosts[] = {"https://all.api.radio-browser.info", "https://de1.api.radio-browser.info",
                                        "https://de2.api.radio-browser.info"};
#endif
    for (const char *host : hosts)
    {
        if (http_cancelled())
            return false;
        yt::http::Request request;
        request.url = std::string(host) + "/json/stations/search?limit=" +
                      std::to_string(kMaxRadios) + "&hidebroken=true&order=clickcount&reverse=true" + filter;
        request.headers = {{"User-Agent", "HomebrewRadio/1.0"}};
        request.timeout_s = 12;
        const yt::http::Response response = yt::http::perform(request);
        if (!response.http_ok())
        {
            *error = "el catálogo de radios " +
                     (response.error.empty() ? "contestó error " + std::to_string(response.status) : response.error);
            lg("radios: %s: %s", host, error->c_str());
            continue;
        }
        yyjson_doc *doc = yyjson_read(response.body.data(), response.body.size(), 0);
        yyjson_val *root = yyjson_doc_get_root(doc);
        std::set<std::string> seen;
        std::size_t index, count;
        yyjson_val *station;
        yyjson_arr_foreach(root, index, count, station)
        {
            std::string url = field(station, "url_resolved");
            if (url.empty())
                url = field(station, "url");
            if (parse_link(url).url.empty() || url.size() >= sizeof(ol_item_t::ref) || !seen.insert(url).second)
                continue;
            ol_item_t item{};
            item.kind = OL_RADIO;
            std::memcpy(item.ref, url.c_str(), url.size() + 1);
            copy(item.title, sizeof item.title, field(station, "name"));
            std::string sub = field(station, "countrycode");
            const std::string codec = field(station, "codec");
            const long long bitrate = yyjson_get_sint(yyjson_obj_get(station, "bitrate"));
            if (!codec.empty() && codec != "UNKNOWN")
                sub += (sub.empty() ? "" : " · ") + codec;
            if (bitrate > 0)
                sub += (sub.empty() ? "" : " · ") + std::to_string(bitrate) + " kbps";
            copy(item.sub, sizeof item.sub, sub);
            if (item.title[0] != '\0')
                out->push_back(item);
        }
        const bool parsed = yyjson_is_arr(root);
        yyjson_doc_free(doc);
        if (parsed)
            return true;
        *error = "el catálogo de radios contestó algo que no se entiende";
    }
    return false;
}

bool run(int what, const std::string &text, std::vector<ol_item_t> *out, bool *direct, std::string *error)
{
    switch (what)
    {
    case Q_RADIO_NAME: return radios("&name=" + escape(text), out, error);
    case Q_RADIO_TAG: return radios("&tag=" + escape(text), out, error);
    case Q_RADIO_COUNTRY: return radios("&countrycode=" + escape(text), out, error);
    case Q_RADIO_TOP: return radios("", out, error);
    default: break;
    }

    std::string playlist;
    if (what == Q_LINK)
    {
        const Link link = parse_link(text);
        if (link.playlist.empty())
        {
            ol_item_t item{};
            if (!link.video.empty())
            {
                item.kind = OL_YOUTUBE;
                copy(item.ref, sizeof item.ref, link.video);
                copy(item.sub, sizeof item.sub, "YouTube");
            }
            else if (!link.url.empty() && link.url.size() < sizeof item.ref)
            {
                item.kind = OL_URL;
                std::memcpy(item.ref, link.url.c_str(), link.url.size() + 1);
                copy(item.title, sizeof item.title, link.url);
                copy(item.sub, sizeof item.sub, "enlace");
            }
            else
            {
                *error = "no es un enlace que se pueda abrir";
                return false;
            }
            out->push_back(item);
            *direct = true;
            return true;
        }
        playlist = link.playlist;
    }

    yt::InnerTube tube;
    tube.set_timeout(10);
    tube.set_cancel(http_cancelled);
    std::set<std::string> seen;
    std::string next;
    for (int page_number = 0; page_number < 8 && out->size() < OL_MAX_RESULTS; ++page_number)
    {
        yt::FeedPage page;
        const bool ok = playlist.empty() ? tube.search(text, &page, next) : tube.playlist(playlist, &page, next);
        if (!ok)
        {
            if (out->empty())
                *error = "YouTube: " + (page.error.empty() ? std::string("no contestó") : page.error);
            return !out->empty();
        }
        const std::size_t before = out->size();
        add_videos(page, &seen, out);
        next = page.continuation;
        // Para una busqueda alcanzan dos paginas; una lista se trae hasta el tope.
        if (next.empty() || out->size() == before || http_cancelled() || (playlist.empty() && page_number >= 1))
            break;
    }
    if (out->empty() && !playlist.empty())
        *error = "la lista está vacía o es privada";
    return error->empty();
}

void *worker(void *)
{
    unsigned done = 0;
    for (;;)
    {
        pthread_mutex_lock(&g_lock);
        while (g_wanted == done)
            pthread_cond_wait(&g_wake, &g_lock);
        done = g_wanted;
        const int what = g_what;
        const std::string text = g_text;
        pthread_mutex_unlock(&g_lock);

        const net_ctx_t context = {stale, nullptr, &done, 0};
        http_set_cancel(&context);
        std::vector<ol_item_t> found;
        std::string error;
        bool direct = false;
        trace(what == Q_LINK ? "abriendo un enlace o una lista" : "buscando en linea", true);
        const bool ok = run(what, text, &found, &direct, &error);
        trace("bucle principal", true);
        http_set_cancel(nullptr);

        pthread_mutex_lock(&g_lock);
        if (done == g_wanted)
        {
            g_items.swap(found);
            g_state.n = static_cast<int>(g_items.size());
            g_state.direct = direct ? 1 : 0;
            g_state.busy = 0;
            ++g_state.gen;
            std::snprintf(g_state.err, sizeof g_state.err, "%s",
                          !ok ? error.c_str() : g_items.empty() ? "sin resultados" : "");
            lg("busqueda %d: %d resultados%s%s", what, g_state.n, ok ? "" : ", error: ", ok ? "" : error.c_str());
        }
        pthread_mutex_unlock(&g_lock);
    }
    return nullptr;
}

} // namespace

extern "C" void net_start(void)
{
    if (g_ready)
        return;
    const CURLcode code = curl_global_init(CURL_GLOBAL_DEFAULT);
    lg("libcurl: %s (%s)", curl_version(), curl_easy_strerror(code));
    pthread_t thread;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 2 * 1024 * 1024);
    const int result = pthread_create(&thread, &attributes, worker, nullptr);
    pthread_attr_destroy(&attributes);
    if (result != 0)
    {
        lg("busquedas: pthread_create fallo: %d", result);
        return;
    }
    pthread_detach(thread);
    g_ready = true;
}

extern "C" void ol_search(int what, const char *text, const char *heading)
{
    pthread_mutex_lock(&g_lock);
    g_what = what;
    g_text = text;
    ++g_wanted;
    g_items.clear();
    ++g_state.gen;
    g_state.n = 0;
    g_state.direct = 0;
    g_state.busy = g_ready ? 1 : 0;
    std::snprintf(g_state.heading, sizeof g_state.heading, "%s", heading);
    std::snprintf(g_state.err, sizeof g_state.err, "%s", g_ready ? "" : "la red no arrancó (ver log.txt)");
    pthread_cond_signal(&g_wake);
    pthread_mutex_unlock(&g_lock);
}

extern "C" void ol_results(ol_search_t *state, ol_item_t *items, int max)
{
    pthread_mutex_lock(&g_lock);
    *state = g_state;
    if (items != nullptr)
    {
        if (state->n > max)
            state->n = max;
        for (int i = 0; i < state->n; ++i)
            items[i] = g_items[static_cast<std::size_t>(i)];
    }
    pthread_mutex_unlock(&g_lock);
}
