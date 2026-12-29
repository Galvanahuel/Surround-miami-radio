// Surround Test - abre una fuente en linea y la entrega como io_t.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tres clases de fuente:
//  - RemoteFile: un archivo con largo conocido, pedido por rangos. Si se corta
//    sigue desde donde estaba. YouTube va asi, en pedazos de 1 MiB, y si rechaza
//    un enlace (403) se le pide otro para el mismo formato: es lo que hace
//    miami-ytradio, que anduvo en consola;
//  - Radio: una transmision HTTP, con los titulos ICY intercalados;
//  - HlsReader: una transmision HLS (radios, y los videos en vivo de YouTube).

#include "net/hls.hpp"
#include "net/http.hpp"
#include "net/icy_metadata.hpp"
#include "net/links.hpp"
#include "net/radio_playlist.hpp"
#include "net/yt/innertube.hpp"

#include "audio.h"

#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace
{

// Un nombre generico: la direccion de la consola ya la ve el servidor, el
// programa no hace falta que se identifique mas que esto.
constexpr const char *kUserAgent = "HomebrewRadio/1.0";
constexpr std::int64_t kPiece = 1024 * 1024;
constexpr std::int64_t kSkip = 256 * 1024; // hasta aca, adelantarse leyendo sale mas barato que otro pedido
constexpr std::size_t kHead = 128 * 1024;

void put(char *out, std::size_t size, const std::string &text)
{
    if (size != 0)
        std::snprintf(out, size, "%s", text.c_str());
}

// ---- un archivo remoto --------------------------------------------------------

struct RemoteFile
{
    io_t io{}; // tiene que ser el primero
    HttpStream http;
    std::string url;
    std::string user_agent;
    std::int64_t size = -1;
    std::int64_t pos = 0;   // lo proximo que se le entrega al decodificador
    std::int64_t at = 0;    // lo proximo que manda el servidor
    std::int64_t piece = 0; // 0 = de corrido
    std::string head;       // el comienzo: los decodificadores vuelven a leerlo
    bool opened = false;
    bool whole = false; // el servidor ignora los rangos y manda todo desde cero
    bool moved = false; // este pedido ya trajo algo
    int fails = 0;
    std::string error;
    // YouTube: para pedir otro enlace al mismo formato
    std::string video;
    int itag = 0;
    std::string track;

    bool start();
    bool renew();
    std::size_t read(void *data, std::size_t want);
};

struct Choice
{
    yt::Format format;
    std::string client;
};

// Orden de preferencia: los que traen 5.1 de verdad y despues los estereo, por
// calidad. (itag 258, 327 y 256 son AAC de 6 canales; 251, 250 y 249, Opus; 140
// y 139, AAC.)
int rank(int itag, bool plain)
{
    static const int order[] = {258, 327, 256, 251, 140, 250, 249, 139};
    for (int i = plain ? 3 : 0; i < 8; ++i)
        if (order[i] == itag)
            return i;
    return -1;
}

bool original_track(const std::string &id)
{
    return id.size() > 2 && id.compare(id.size() - 2, 2, ".4") == 0;
}

std::vector<Choice> choices(const yt::VideoInfo &info, bool plain)
{
    std::vector<Choice> out;
    // Un video doblado trae el mismo formato en varios idiomas: el original.
    bool has_original = false, has_default = false;
    for (const yt::Format &f : info.formats)
    {
        has_original |= original_track(f.audio_track);
        has_default |= f.audio_default;
    }
    for (int drc = 0; drc < 2 && out.empty(); ++drc)
        for (const yt::Format &f : info.formats)
        {
            if (f.ciphered || f.content_length <= 0 || rank(f.itag, plain) < 0 || (f.drc && drc == 0))
                continue;
            if (has_original ? !original_track(f.audio_track) : has_default && !f.audio_default)
                continue;
            out.push_back({f, info.client});
        }
    std::sort(out.begin(), out.end(), [plain](const Choice &a, const Choice &b)
              { return rank(a.format.itag, plain) < rank(b.format.itag, plain); });
    return out;
}

// Pide otro enlace para lo que ya se estaba bajando.
bool RemoteFile::renew()
{
    if (video.empty())
        return false;
    for (int pass = 0; pass < 2 && !http_cancelled(); ++pass)
    {
        yt::InnerTube tube;
        tube.set_timeout(8);
        tube.set_first_answer(pass == 0);
        tube.set_cancel(http_cancelled);
        std::vector<yt::VideoInfo> answers;
        std::string why;
        if (!tube.player_variants(video, &answers, &why))
        {
            if (tube.blocked())
                return false;
            continue;
        }
        for (const yt::VideoInfo &info : answers)
            for (const yt::Format &f : info.formats)
                if (f.itag == itag && f.content_length == size && !f.ciphered && f.audio_track == track &&
                    f.url != url)
                {
                    lg("youtube: enlace nuevo para %s (itag %d, %s)", video.c_str(), itag, info.client.c_str());
                    url = f.url;
                    return true;
                }
    }
    return false;
}

// Pide desde 'pos'. Reintenta con espera; false = no hubo caso.
bool RemoteFile::start()
{
    while (!http_cancelled())
    {
        HttpOptions options;
        options.user_agent = user_agent;
        std::int64_t last = -1;
        if (piece != 0)
            last = std::min(pos + piece, size) - 1;
        if (piece != 0 || pos != 0)
            options.range = std::to_string(pos) + "-" + (last >= 0 ? std::to_string(last) : std::string());
        const bool answered = http.open(url, options);
        const long status = http.status();
        if (answered && (status == 206 || status == 200))
        {
            at = status == 206 ? pos : 0;
            whole = at != pos;
            opened = true;
            moved = false;
            return true;
        }
        error = http.error();
        http.close();
        if (http_cancelled() || ++fails > 4 || status == 404)
            break;
        lg("descarga: %s en el byte %lld, intento %d", error.c_str(), static_cast<long long>(pos), fails);
        if ((status == 403 || status == 410) && !renew())
            break;
        for (int i = 0; i < fails * 5 && !http_cancelled(); ++i)
            usleep(100000);
    }
    return false;
}

std::size_t RemoteFile::read(void *data, std::size_t want)
{
    char *out = static_cast<char *>(data);
    std::size_t got = 0;
    while (got < want && !(size >= 0 && pos >= size))
    {
        if (pos < static_cast<std::int64_t>(head.size()))
        {
            const std::size_t n = std::min(want - got, head.size() - static_cast<std::size_t>(pos));
            std::memcpy(out + got, head.data() + pos, n);
            got += n;
            pos += static_cast<std::int64_t>(n);
            continue;
        }
        if (opened && (pos < at || (pos - at > kSkip && !whole)))
            opened = false;
        if (!opened && !start())
        {
            io.failed = 1;
            break;
        }
        char skipped[4096];
        const bool skipping = at < pos;
        char *to = skipping ? skipped : out + got;
        const std::size_t room =
            skipping ? static_cast<std::size_t>(std::min<std::int64_t>(pos - at, sizeof skipped)) : want - got;
        const int n = http.read(to, room);
        if (n > 0)
        {
            if (at == static_cast<std::int64_t>(head.size()) && head.size() < kHead)
                head.append(to, std::min(static_cast<std::size_t>(n), kHead - head.size()));
            at += n;
            if (!skipping)
            {
                got += static_cast<std::size_t>(n);
                pos += n;
                fails = 0;
                moved = true;
            }
            continue;
        }
        opened = false;
        if (n == 0 && size < 0)
            break;
        if (http_cancelled() || ((n < 0 || !moved) && ++fails > 4))
        {
            io.failed = 1;
            break;
        }
    }
    return got;
}

RemoteFile *remote(io_t *io) { return reinterpret_cast<RemoteFile *>(io); }

std::size_t file_read(io_t *io, void *data, std::size_t size) { return remote(io)->read(data, size); }
std::int64_t file_tell(io_t *io) { return remote(io)->pos; }
void file_close(io_t *io) { delete remote(io); }

int file_seek(io_t *io, std::int64_t offset, int whence)
{
    RemoteFile *file = remote(io);
    if (whence == SEEK_CUR)
        offset += file->pos;
    else if (whence == SEEK_END)
    {
        if (file->size < 0)
            return -1;
        offset += file->size;
    }
    if (offset < 0 || (file->size >= 0 && offset > file->size))
        return -1;
    file->pos = offset; // el pedido, si hace falta, al leer
    file->io.failed = 0;
    return 0;
}

RemoteFile *new_file()
{
    auto *file = new (std::nothrow) RemoteFile;
    if (file != nullptr)
        file->io = io_t{file_read, file_seek, file_tell, file_close, 1, 0, 0};
    return file;
}

// ---- una radio ----------------------------------------------------------------

struct Radio
{
    HttpStream http;
    icy_metadata_reader_t icy{};
    const net_ctx_t *ctx = nullptr;
};

int radio_raw(void *context, void *data, std::size_t size)
{
    return static_cast<Radio *>(context)->http.read(data, size);
}

void radio_title(void *context, const char *block, std::size_t size)
{
    auto *radio = static_cast<Radio *>(context);
    char title[160];
    if (icy_stream_title(block, size, title, sizeof title) != 0 && radio->ctx->title != nullptr)
        radio->ctx->title(radio->ctx->ctx, title);
}

int radio_read(void *context, void *data, std::size_t size)
{
    return icy_metadata_read(&static_cast<Radio *>(context)->icy, data, size);
}
void radio_close(void *context) { delete static_cast<Radio *>(context); }

int hls_read(void *context, void *data, std::size_t size) { return static_cast<HlsReader *>(context)->read(data, size); }
void hls_close(void *context) { delete static_cast<HlsReader *>(context); }

io_t *open_hls(const std::string &url, int *endless, std::string *error)
{
    auto *reader = new (std::nothrow) HlsReader;
    if (reader == nullptr || !reader->open(url, error))
    {
        delete reader;
        return nullptr;
    }
    *endless = reader->live() ? 1 : 0;
    io_t *io = io_open_live(hls_read, hls_close, reader);
    if (io == nullptr)
        delete reader;
    return io;
}

// Una direccion cualquiera: una radio, una lista que apunta a una, o un archivo.
io_t *open_url(std::string url, const net_ctx_t *ctx, int *endless, std::string *what, std::string *error)
{
    for (int depth = 0; depth < 6; ++depth)
    {
        if (radio_playlist_kind_from_url(url.c_str()) == RADIO_PLAYLIST_HLS)
        {
            *what = "HLS";
            return open_hls(url, endless, error);
        }
        auto *radio = new (std::nothrow) Radio;
        if (radio == nullptr)
            return nullptr;
        HttpOptions options;
        options.user_agent = kUserAgent;
        options.headers = {"Icy-MetaData: 1"};
        const bool answered = radio->http.open(url, options);
        if (!answered || radio->http.status() < 200 || radio->http.status() >= 300)
        {
            *error = radio->http.error();
            delete radio;
            return nullptr;
        }
        const std::string final_url = radio->http.url().empty() ? url : radio->http.url();
        const std::string type = radio->http.header("content-type");
        radio_playlist_kind_t kind =
            radio_playlist_kind_from_headers(radio->http.headers().data(), radio->http.headers().size());
        if (kind == RADIO_PLAYLIST_NONE)
            kind = radio_playlist_kind_from_url(final_url.c_str());
        if (kind == RADIO_PLAYLIST_NONE && type.rfind("text/html", 0) == 0)
        {
            delete radio;
            *error = "es una página web, no la dirección del audio";
            return nullptr;
        }
        if (kind == RADIO_PLAYLIST_NONE)
        {
            const std::int64_t length = radio->http.content_length();
            const std::size_t interval =
                icy_metadata_interval_from_headers(radio->http.headers().data(), radio->http.headers().size());
            if (length > 0 && interval == 0)
            {
                delete radio;
                RemoteFile *file = new_file();
                if (file == nullptr)
                    return nullptr;
                file->url = final_url;
                file->user_agent = kUserAgent;
                file->size = length;
                *what = "archivo";
                return &file->io;
            }
            radio->ctx = ctx;
            icy_metadata_reader_init(&radio->icy, radio_raw, radio, interval);
            radio->icy.on_metadata = radio_title;
            radio->icy.metadata_context = radio;
            *endless = 1;
            *what = "radio";
            io_t *io = io_open_live(radio_read, radio_close, radio);
            if (io == nullptr)
                delete radio;
            return io;
        }
        std::string text;
        char chunk[4096];
        int got;
        while (text.size() < 512 * 1024 && (got = radio->http.read(chunk, sizeof chunk)) > 0)
            text.append(chunk, static_cast<std::size_t>(got));
        delete radio;
        const radio_playlist_kind_t body = radio_playlist_kind_from_body(text.data(), text.size());
        if (body == RADIO_PLAYLIST_HLS || kind == RADIO_PLAYLIST_HLS)
        {
            *what = "HLS";
            return open_hls(final_url, endless, error);
        }
        char next[2048];
        if (radio_playlist_first_url(body != RADIO_PLAYLIST_NONE ? body : kind, text.data(), text.size(),
                                     final_url.c_str(), next, sizeof next) != RADIO_PLAYLIST_OK)
        {
            *error = "la lista de la radio no trae ninguna dirección";
            return nullptr;
        }
        url = next;
    }
    *error = "demasiadas listas encadenadas";
    return nullptr;
}

// ---- YouTube --------------------------------------------------------------------

io_t *open_youtube(const ol_item_t *item, const net_ctx_t *ctx, int *endless, std::string *what,
                   std::string *error)
{
    for (int pass = 0; pass < 2 && !http_cancelled(); ++pass)
    {
        yt::InnerTube tube;
        tube.set_timeout(8);
        tube.set_first_answer(pass == 0); // primero el que contesto la ultima vez; despues todos
        tube.set_cancel(http_cancelled);
        std::vector<yt::VideoInfo> answers;
        std::string why;
        if (!tube.player_variants(item->ref, &answers, &why))
        {
            if (tube.blocked())
            {
                *error = OL_BLOCKED;
                return nullptr;
            }
            *error = "YouTube: " + (why.empty() ? std::string("no contestó") : why);
            continue;
        }
        for (const yt::VideoInfo &info : answers)
        {
            if (http_cancelled())
                return nullptr;
            if (!info.title.empty() && item->title[0] == '\0' && ctx->title != nullptr)
                ctx->title(ctx->ctx, info.title.c_str());
            const std::vector<Choice> list = choices(info, ctx->plain != 0);
            if (list.empty() && !info.hls_url.empty()) // en vivo no hay archivos: hay una lista HLS
            {
                *what = "YouTube en vivo";
                if (io_t *io = open_hls(info.hls_url, endless, error))
                    return io;
                continue;
            }
            if (list.empty())
                *error = "YouTube no dio un audio que se pueda abrir";
            for (const Choice &choice : list)
            {
                RemoteFile *file = new_file();
                if (file == nullptr)
                    return nullptr;
                file->url = choice.format.url;
                file->size = choice.format.content_length;
                file->piece = kPiece;
                file->fails = 4; // aca no se insiste: hay otros formatos y otros clientes
                if (file->start())
                {
                    file->fails = 0;
                    file->video = item->ref;
                    file->itag = choice.format.itag;
                    file->track = choice.format.audio_track;
                    *what = "YouTube, formato " + std::to_string(file->itag);
                    lg("youtube: %s con %s, itag %d, %lld bytes", item->ref, choice.client.c_str(), file->itag,
                       static_cast<long long>(file->size));
                    return &file->io;
                }
                *error = "YouTube: " + file->error;
                lg("youtube: %s con %s, itag %d: %s", item->ref, choice.client.c_str(), choice.format.itag,
                   file->error.c_str());
                const bool refused = file->http.status() == 403;
                delete file;
                if (refused)
                    break; // rechaza los enlaces de toda la respuesta: la siguiente
            }
        }
    }
    return nullptr;
}

} // namespace

extern "C" io_t *net_open(const ol_item_t *item, const net_ctx_t *ctx, int *endless, char *what, std::size_t whatn,
                          char *err, std::size_t errn)
{
    *endless = 0;
    std::string source, error;
    http_set_cancel(ctx);
    io_t *io = item->kind == OL_YOUTUBE ? open_youtube(item, ctx, endless, &source, &error)
                                        : open_url(item->ref, ctx, endless, &source, &error);
    put(what, whatn, source);
    if (io == nullptr)
        put(err, errn, error.empty() ? "no se pudo abrir" : error);
    return io;
}
