// Surround Test - prueba en la PC de la parte en linea: net/*.cpp, stream.c,
// io.c y decode.c tal cual, contra tests/net_server.py (127.0.0.1). No sale a
// internet: TEST_SERVER reemplaza las direcciones de YouTube y del catalogo.
//
//   net_test
#include "net/hls.hpp"
#include "net/http.hpp"
#include "net/links.hpp"
#include "net/yt/http.hpp"

#include "audio.h"
#include "decode.h"
#include "online.h"

#include <curl/curl.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// Lo que en la app viene de audio.c.
extern "C" void lg(const char *format, ...)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    va_list arguments;
    va_start(arguments, format);
    pthread_mutex_lock(&lock);
    std::fputs("      | ", stdout);
    std::vprintf(format, arguments);
    std::putchar('\n');
    pthread_mutex_unlock(&lock);
    va_end(arguments);
}

extern std::atomic<int> test_ipv6; // stub_curl.cpp

namespace
{

int fails = 0;

double now()
{
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) / 1e9;
}

void check(bool ok, const std::string &what)
{
    std::printf("  [%s] %s\n", ok ? "ok" : "FALLA", what.c_str());
    std::fflush(stdout);
    if (!ok)
        ++fails;
}

// En el canal k suena un tono de 300 + 200*k Hz. Se mide en ventanas de 0,2 s y
// se toma la mediana: donde una radio repite el audio hay un salto de fase.
constexpr std::size_t kWindow = 9600;

double tone(const std::vector<float> &pcm, int ch, int c, int k)
{
    std::vector<double> all;
    const std::size_t frames = pcm.size() / static_cast<std::size_t>(ch);
    for (std::size_t at = kWindow * 2; at + kWindow <= frames; at += kWindow)
    {
        double s = 0, q = 0;
        for (std::size_t i = 0; i < kWindow; ++i)
        {
            const double w = 2 * M_PI * (300 + 200 * k) * static_cast<double>(i) / 48000.0;
            const double v = pcm[(at + i) * static_cast<std::size_t>(ch) + static_cast<std::size_t>(c)];
            s += v * std::sin(w);
            q += v * std::cos(w);
        }
        all.push_back(2 * std::sqrt(s * s + q * q) / kWindow);
    }
    if (all.empty())
        return -1;
    std::sort(all.begin(), all.end());
    return all[all.size() / 2];
}

bool tones_ok(const std::vector<float> &pcm, int ch)
{
    bool ok = true;
    for (int c = 0; c < ch; ++c)
        for (int k = 0; k < ch; ++k)
        {
            if (ch == 6 && (c == 3 || k == 3)) // el LFE: los codecs le recortan los agudos
                continue;
            const double a = tone(pcm, ch, c, k);
            if (k == c ? std::fabs(a - 0.25) > 0.05 : a > 0.03)
            {
                std::printf("      canal %d, tono %d: %.3f\n", c, k, a);
                ok = false;
            }
        }
    return ok;
}

ol_item_t make(int kind, const std::string &ref, const char *title = "")
{
    ol_item_t item{};
    item.kind = kind;
    std::snprintf(item.ref, sizeof item.ref, "%s", ref.c_str());
    std::snprintf(item.title, sizeof item.title, "%s", title);
    return item;
}

std::string g_title;
int never(void *) { return 0; }
void titled(void *, const char *title) { g_title = title; }

struct Played
{
    std::vector<float> pcm;
    int ch = 0, endless = 0, failed = 0;
    std::string kind, what, error;
    double said = 0; // el largo que dice el archivo
    double seconds() const { return ch != 0 ? static_cast<double>(pcm.size()) / ch / 48000.0 : 0; }
};

// Abre y decodifica todo, o hasta 'most' segundos.
Played play(const ol_item_t &item, double most = 100, int plain = 0)
{
    Played out;
    char what[64] = "", err[160] = "";
    const net_ctx_t ctx = {never, titled, nullptr, plain};
    g_title.clear();
    io_t *io = net_open(&item, &ctx, &out.endless, what, sizeof what, err, sizeof err);
    dec_t *dec = io != nullptr ? dec_open_io(io, item.kind == OL_YOUTUBE ? "" : item.ref, err, sizeof err) : nullptr;
    out.what = what;
    out.error = err;
    if (dec == nullptr)
        return out;
    out.ch = dec_channels(dec);
    out.kind = dec_kind(dec);
    out.said = static_cast<double>(dec_total_frames(dec)) / dec_rate(dec);
    static float block[1024 * DEC_MAX_CH];
    unsigned n;
    while (out.seconds() < most && (n = dec_read48k(dec, block, 1024)) > 0)
        out.pcm.insert(out.pcm.end(), block, block + n * static_cast<unsigned>(out.ch));
    out.failed = io->failed;
    dec_close(dec);
    return out;
}

void sound(const char *name, const ol_item_t &item, int ch, double seconds, double most = 100, int endless = 0)
{
    const Played p = play(item, most);
    char line[400];
    std::snprintf(line, sizeof line, "%s: %s, %s, %d can., %.2f s (dice %.2f)%s %s", name, p.what.c_str(),
                  p.kind.c_str(), p.ch, p.seconds(), p.said, p.failed ? " CORTADO" : "", p.error.c_str());
    check(p.ch == ch && std::fabs(p.seconds() - seconds) < 0.35 && p.failed == 0 && p.endless == endless &&
              tones_ok(p.pcm, ch),
          line);
}

void refused(const char *name, const ol_item_t &item, const char *reason)
{
    const double from = now();
    const Played p = play(item, 2);
    char line[400];
    std::snprintf(line, sizeof line, "%s: \"%s\" en %.1f s", name, p.error.c_str(), now() - from);
    check(p.ch == 0 && p.error.find(reason) != std::string::npos && now() - from < 15, line);
}

std::string at(const char *path) { return std::string(TEST_SERVER) + path; }

void test_links()
{
    std::puts("1) enlaces");
    const struct { const char *text, *video, *playlist, *url; } cases[] = {
        {"https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=10s", "dQw4w9WgXcQ", "", ""},
        {" youtu.be/dQw4w9WgXcQ?si=abc \n", "dQw4w9WgXcQ", "", ""},
        {"https://m.youtube.com/shorts/dQw4w9WgXcQ", "dQw4w9WgXcQ", "", ""},
        {"https://youtube.com/live/dQw4w9WgXcQ?feature=share", "dQw4w9WgXcQ", "", ""},
        {"https://music.youtube.com/watch?v=dQw4w9WgXcQ", "dQw4w9WgXcQ", "", ""},
        {"https://www.youtube.com/playlist?list=PLprueba12345", "", "PLprueba12345", ""},
        {"dQw4w9WgXcQ", "dQw4w9WgXcQ", "", ""},
        {"http://radio.example:8000/vivo.mp3", "", "", "http://radio.example:8000/vivo.mp3"},
        {"radio.example/vivo", "", "", "https://radio.example/vivo"},
        {"ftp://radio.example/x", "", "", ""},
        {"hola que tal", "", "", ""},
        {"", "", "", ""},
    };
    for (const auto &c : cases)
    {
        const Link link = parse_link(c.text);
        check(link.video == c.video && link.playlist == c.playlist && link.url == c.url,
              std::string("\"") + c.text + "\" -> " + link.video + "|" + link.playlist + "|" + link.url);
    }
}

void test_hls_lists()
{
    std::puts("2) listas HLS");
    HlsPlaylist list;
    check(hls_parse("#EXTM3U\r\n#EXT-X-TARGETDURATION:4\r\n#EXT-X-MEDIA-SEQUENCE:7\r\n#EXT-X-MAP:URI=\"i.mp4\",BYTERANGE=\"10@5\"\r\n"
                    "#EXTINF:4,\r\n#EXT-X-BYTERANGE:100@20\r\na.mp4\r\n#EXTINF:4,\r\n#EXT-X-BYTERANGE:50\r\na.mp4\r\n",
                    "http://h/x/l.m3u8", &list) &&
              list.segments.size() == 2 && list.segments[0].url == "http://h/x/a.mp4" && list.segments[0].sequence == 7 &&
              list.segments[0].map == "http://h/x/i.mp4" && list.segments[0].map_offset == 5 && list.segments[0].map_length == 10 &&
              list.segments[1].offset == 120 && list.segments[1].length == 50 && !list.ended && list.target_s == 4,
          "segmentos, numeros y rangos");
    check(hls_parse("#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"x, y\",URI=\"en.m3u8\"\n"
                    "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",DEFAULT=YES,URI=\"/es.m3u8\"\n"
                    "#EXT-X-STREAM-INF:AUDIO=\"a\",BANDWIDTH=500\nv.m3u8\n",
                    "https://h/x/l.m3u8", &list) && list.variant == "https://h/es.m3u8",
          "la pista de audio aparte, la predeterminada");
    check(!hls_parse("<html>", "http://h/", &list) && !hls_parse("", "http://h/", &list) && !hls_parse("#EXTM3U\n", "http://h/", &list),
          "lo que no es una lista se rechaza");
}

void test_files()
{
    std::puts("3) archivos por la red");
    sound("MP3", make(OL_URL, at("/a/archivo.mp3")), 2, 12);
    sound("FLAC", make(OL_URL, at("/a/archivo.flac")), 2, 12);
    sound("M4A con el indice al final", make(OL_URL, at("/a/al_final.m4a")), 2, 12);
    sound("WebM", make(OL_URL, at("/a/largo.webm")), 2, 45);
    sound("MP3 que se corta cada 150 KB", make(OL_URL, at("/corta/archivo.mp3")), 2, 12);
    sound("FLAC que se corta cada 150 KB", make(OL_URL, at("/corta/archivo.flac")), 2, 12);
    sound("servidor sin rangos", make(OL_URL, at("/sinrango/archivo.mp3")), 2, 12);
    const Played p = play(make(OL_URL, at("/muere/archivo.flac")));
    check(p.failed == 1 && p.seconds() > 1 && p.seconds() < 11, "un servidor que deja de contestar se informa como corte");
}

void test_radios()
{
    std::puts("4) radios");
    sound("MP3 con titulos ICY", make(OL_RADIO, at("/icy/radio.mp3")), 2, 8, 8, 1);
    check(g_title == "Artista - Tema 0" || g_title == "Artista - Tema 1", "titulo: \"" + g_title + "\"");
    sound("AAC", make(OL_RADIO, at("/icy/radio.aac")), 2, 8, 8, 1);
    sound("Ogg Opus encadenado", make(OL_RADIO, at("/icy/radio.opus")), 2, 8, 8, 1);
    sound("Ogg Vorbis encadenado", make(OL_RADIO, at("/icy/radio.ogg")), 2, 8, 8, 1);
    sound("redireccion", make(OL_RADIO, at("/salta")), 2, 4, 4, 1);
    sound("M3U que lleva a un PLS", make(OL_RADIO, at("/lista.m3u")), 2, 4, 4, 1);
}

void test_hls()
{
    std::puts("5) HLS");
    for (const char *name : {"ts", "video", "aac", "mp4", "uno"})
        sound(name, make(OL_URL, at("/a/hls/") + name + ".m3u8"), 2, 20);
    sound("en vivo", make(OL_RADIO, at("/vivo/lista.m3u8")), 2, 9, 9, 1);
}

void test_youtube()
{
    std::puts("6) YouTube simulado");
    sound("un video corto", make(OL_YOUTUBE, "corto______"), 2, 3);
    check(g_title == "Tema corto", "avisa el titulo: \"" + g_title + "\"");
    sound("en pedazos de 1 MiB, con enlaces que vencen", make(OL_YOUTUBE, "largo______"), 2, 45);
    sound("prefiere el 5.1", make(OL_YOUTUBE, "envolvente_"), 6, 45);
    sound("video doblado: el idioma original", make(OL_YOUTUBE, "doblado____"), 2, 3);
    sound("enlaces rechazados: prueba con otro cliente", make(OL_YOUTUBE, "rechazado__"), 2, 3);
    sound("la sesion de visitante gastada se cambia por otra", make(OL_YOUTUBE, "gastada____"), 2, 3);
    sound("en vivo", make(OL_YOUTUBE, "en_vivo____"), 2, 8, 8, 1);
    check(play(make(OL_YOUTUBE, "roto51_____")).ch == 0 && play(make(OL_YOUTUBE, "roto51_____"), 100, 1).ch == 2,
          "un 5.1 que no se decodifica, y el mismo video sin 5.1");
}

void test_routes()
{
    std::puts("6b) YouTube por IPv6 y por IPv4");
    const std::string video = "https://rr1---sn-x.googlevideo.com/videoplayback?expire=1&ip=";
    check(http_link_family(video + "2001%3Adb8%3A%3A1&id=o-A") == 6 && http_link_family(video + "192.0.2.7&id=o-A") == 4 &&
              http_link_family("https://manifest.googlevideo.com/api/manifest/hls_playlist/ip/2001:db8::1/id/x.0/a.m3u8") == 6 &&
              http_link_family("https://manifest.googlevideo.com/api/manifest/hls_playlist/ip/192.0.2.7/id/a:b/a.m3u8") == 4 &&
              http_link_family("https://radio.example/x?ip=2001%3Adb8%3A%3A1") == 0,
          "el audio se baja por donde se pidio el enlace");
    sound("frenada la IPv4", make(OL_YOUTUBE, "solo_ipv6__"), 2, 3);
    sound("frenada la IPv6: sigue por IPv4", make(OL_YOUTUBE, "solo_ipv4__"), 2, 3);
    sound("y vuelve a la IPv6", make(OL_YOUTUBE, "solo_ipv6__"), 2, 3);
    http_set_cancel(nullptr); // el de play() ya no existe
    yt::http::Request request;
    request.url = TEST_ONLY4 "/json";
    request.two_routes = true;
    check(yt::http::perform(request).http_ok(), "si por IPv6 no hay nadie, contesta la IPv4");
    test_ipv6 = 0;
    sound("sin IPv6", make(OL_YOUTUBE, "solo_ipv4__"), 2, 3);
    refused("sin IPv6 y con la IPv4 frenada", make(OL_YOUTUBE, "solo_ipv6__"), OL_BLOCKED);
    test_ipv6 = 1;
}

void test_errors()
{
    std::puts("7) errores claros");
    refused("video que no existe", make(OL_YOUTUBE, "inexistente"), "Video unavailable");
    refused("YouTube frena la conexion", make(OL_YOUTUBE, "bloqueado__"), OL_BLOCKED);
    refused("video con firma", make(OL_YOUTUBE, "cifrado____"), "no dio un audio");
    refused("pagina web", make(OL_URL, at("/pagina")), "página web");
    refused("404", make(OL_URL, at("/no.mp3")), "404");
    refused("puerto cerrado", make(OL_RADIO, "http://127.0.0.1:9/x"), "");
    refused("HLS cifrado", make(OL_RADIO, at("/a/hls/cifrada.m3u8")), "protegida");
    refused("lista que se apunta a si misma", make(OL_RADIO, at("/circular.m3u")), "encadenadas");
    refused("algo que no es audio", make(OL_URL, at("/a/hls/ts.m3u8x")), "");
}

// ---- busquedas ------------------------------------------------------------------

ol_search_t search(int what, const char *text, std::vector<ol_item_t> *items)
{
    ol_search(what, text, "titulo");
    ol_search_t s{};
    items->resize(OL_MAX_RESULTS);
    for (int i = 0; i < 400; ++i)
    {
        ol_results(&s, items->data(), OL_MAX_RESULTS);
        if (!s.busy)
            break;
        usleep(50000);
    }
    items->resize(static_cast<std::size_t>(s.n));
    return s;
}

void test_search()
{
    std::puts("8) busquedas");
    std::vector<ol_item_t> r;
    ol_search_t s = search(Q_YOUTUBE, "un \"tema\" con ñ", &r);
    check(s.n == 4 && !std::strcmp(r[0].ref, "corto______") && !std::strcmp(r[0].title, "Primero: “música” 🎵") &&
              !std::strcmp(r[0].sub, "Canal Ñandú") && r[0].len_s == 3 && !std::strcmp(r[3].title, "Página dos") && r[3].len_s == 3723,
          "YouTube: dos paginas, sin repetidos (" + std::to_string(s.n) + ")");
    s = search(Q_YOUTUBE, "nada", &r);
    check(s.n == 0 && s.err[0] != 0, std::string("sin resultados: \"") + s.err + "\"");
    s = search(Q_RADIO_COUNTRY, "AR", &r);
    check(s.n == 2 && !std::strcmp(r[0].title, "Radio Uno") && !std::strcmp(r[0].sub, "AR · MP3 · 192 kbps") && r[1].kind == OL_RADIO,
          "radios: otro servidor si el primero esta caido, sin repetidas ni vacias");
    s = search(Q_RADIO_COUNTRY, "ZZ", &r);
    check(s.n == 0 && s.err[0] != 0, "un pais sin radios");
    s = search(Q_LINK, "https://youtu.be/corto______", &r);
    check(s.n == 1 && s.direct && r[0].kind == OL_YOUTUBE && !std::strcmp(r[0].ref, "corto______"), "enlace a un video");
    s = search(Q_LINK, "https://www.youtube.com/playlist?list=PLprueba12345", &r);
    check(s.n == 2 && !s.direct, "enlace a una lista de YouTube");
    s = search(Q_LINK, "https://music.youtube.com/playlist?list=PLL3kXj-prueba&drli=1", &r);
    check(s.n == 123 && !s.direct && !std::strcmp(r[0].ref, "lista000000") && !std::strcmp(r[122].title, "Tema 122") &&
              !std::strcmp(r[0].sub, "Canal Ñandú") && r[0].len_s == 220,
          "lista de YouTube Music de 123 temas en dos paginas, sin las sugeridas");
    s = search(Q_LINK, "cualquier cosa", &r);
    check(s.n == 0 && s.err[0] != 0, std::string("no es un enlace: \"") + s.err + "\"");
}

// ---- el hilo de reproduccion -------------------------------------------------------

struct Heard
{
    std::vector<float> pcm;
    int ch = 0;
    bool reconnected = false;
    st_status_t st{};
};

// Lee como el hilo de audio, pero mas rapido, hasta un estado final o 'most'
// segundos de musica.
Heard hear(const ol_item_t &item, double most, double patience = 40)
{
    Heard out;
    st_play(&item);
    static float block[1024 * DEC_MAX_CH];
    const double from = now();
    while (now() - from < patience)
    {
        int ch = 0;
        const unsigned n = st_read(block, 1024, &ch);
        st_get(&out.st);
        out.reconnected |= out.st.state == ST_RECONNECTING;
        if (n != 0)
        {
            out.ch = ch;
            out.pcm.insert(out.pcm.end(), block, block + n * static_cast<unsigned>(ch));
            if (static_cast<double>(out.pcm.size()) / ch / 48000.0 >= most)
                break;
        }
        if (out.st.state == ST_ENDED || out.st.state == ST_ERROR)
            break;
        usleep(n != 0 ? 500 : 5000);
    }
    return out;
}

double length(const Heard &h) { return h.ch != 0 ? static_cast<double>(h.pcm.size()) / h.ch / 48000.0 : 0; }

void test_stream()
{
    std::puts("9) reproduccion con el hilo aparte");
    Heard h = hear(make(OL_YOUTUBE, "corto______", "x"), 60);
    check(h.st.state == ST_ENDED && std::fabs(length(h) - 3) < 0.3 && tones_ok(h.pcm, h.ch), "un video entero, y termina");
    h = hear(make(OL_YOUTUBE, "envolvente_", "x"), 60);
    check(h.st.state == ST_ENDED && h.ch == 6 && std::fabs(length(h) - 45) < 0.3 && tones_ok(h.pcm, 6), std::string("5.1: ") + h.st.info);
    h = hear(make(OL_YOUTUBE, "roto51_____", "x"), 60);
    check(h.st.state == ST_ENDED && h.ch == 2 && tones_ok(h.pcm, 2), std::string("vuelve al estereo si el 5.1 no anda: ") + h.st.what);
    h = hear(make(OL_RADIO, at("/icycorta/radio.mp3"), "x"), 14);
    check(h.reconnected && length(h) >= 14 && tones_ok(h.pcm, h.ch), "una radio que se corta vuelve sola");
    check(!std::strncmp(h.st.now, "Artista - Tema", 14), std::string("dice lo que suena: ") + h.st.now);
    h = hear(make(OL_URL, at("/muere/archivo.mp3"), "x"), 60);
    check(h.st.state == ST_ERROR && h.st.err[0] != 0, std::string("descarga que muere: \"") + h.st.err + "\"");

    // Cambiar de tema mientras el anterior no contesta.
    const ol_item_t stuck = make(OL_RADIO, at("/cuelga"));
    st_play(&stuck);
    usleep(500000);
    const double from = now();
    h = hear(make(OL_YOUTUBE, "corto______", "x"), 1);
    check(length(h) >= 1 && now() - from < 5, "cambiar de tema con el anterior colgado: " + std::to_string(now() - from) + " s");

    // Muchos cambios seguidos: gana el ultimo.
    for (int i = 0; i < 20; ++i)
    {
        const ol_item_t item = make(i % 2 ? OL_YOUTUBE : OL_RADIO, i % 2 ? "largo______" : at("/icy/radio.mp3"));
        st_play(&item);
        usleep(static_cast<useconds_t>(i * 7000));
    }
    h = hear(make(OL_YOUTUBE, "envolvente_", "x"), 5);
    check(h.ch == 6 && length(h) >= 5 && tones_ok(h.pcm, 6), "veinte cambios seguidos");
    st_stop();
    st_status_t st;
    st_get(&st);
    int ch;
    static float block[1024 * DEC_MAX_CH];
    check(st.state == ST_IDLE && st_read(block, 1024, &ch) == 0, "parar deja todo en silencio");
    usleep(300000);
}

} // namespace

int main()
{
    net_start();
    if (st_start() != 0)
        return 1;
    test_links();
    test_hls_lists();
    test_files();
    test_radios();
    test_hls();
    test_youtube();
    test_routes();
    test_errors();
    test_search();
    test_stream();
    std::printf("en linea: %s (%d fallas)\n", fails != 0 ? "HAY FALLAS" : "todo bien", fails);
    std::fflush(stdout);
    _exit(fails != 0); // el hilo de busqueda sigue esperando pedidos
}
