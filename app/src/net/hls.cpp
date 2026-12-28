// Surround Test - ver hls.hpp.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "net/hls.hpp"

#include "net/radio_playlist.hpp"

#include <time.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>

namespace
{

constexpr std::size_t kMaxList = 2 * 1024 * 1024;
constexpr std::size_t kMaxSegments = 20000;
// Las calidades de un video en vivo: la mejor que no pase de esto (el video se
// descarta, y con mas no mejora el audio).
constexpr long kMaxBandwidth = 1500000;

std::int64_t now_ms()
{
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
}

// "largo@desde" (EXT-X-BYTERANGE); sin "desde", sigue donde termino el anterior.
void byte_range(const char *text, std::int64_t *offset, std::int64_t *length, std::int64_t *end)
{
    char *rest = nullptr;
    *length = std::strtoll(text, &rest, 10);
    *offset = *rest == '@' ? std::strtoll(rest + 1, nullptr, 10) : *end;
    *end = *offset + *length;
}

bool starts(const std::string &line, const char *text)
{
    return line.compare(0, std::strlen(text), text) == 0;
}

// El valor de NOMBRE=... en una lista de atributos.
std::string attribute(const std::string &line, const char *name)
{
    const std::string key = std::string(name) + "=";
    std::size_t at = line.find(':');
    at = at == std::string::npos ? line.size() : at + 1;
    while (at < line.size())
    {
        const bool mine = line.compare(at, key.size(), key) == 0;
        std::size_t value = line.find('=', at);
        if (value == std::string::npos)
            return {};
        ++value;
        std::size_t end;
        std::string text;
        if (value < line.size() && line[value] == '"')
        {
            end = line.find('"', value + 1);
            if (end == std::string::npos)
                return {};
            text = line.substr(value + 1, end - value - 1);
            end = line.find(',', end);
        }
        else
        {
            end = line.find(',', value);
            text = line.substr(value, end == std::string::npos ? std::string::npos : end - value);
        }
        if (mine)
            return text;
        if (end == std::string::npos)
            return {};
        at = end + 1;
        while (at < line.size() && line[at] == ' ')
            ++at;
    }
    return {};
}

std::string resolve(const std::string &base, const std::string &reference)
{
    std::string out(8192, '\0');
    if (radio_playlist_resolve_url(base.c_str(), reference.c_str(), out.data(), out.size()) != RADIO_PLAYLIST_OK)
        return {};
    out.resize(std::strlen(out.c_str()));
    return out;
}

void nap(int ms)
{
    for (; ms > 0 && !http_cancelled(); ms -= 50)
        usleep(50000);
}

} // namespace

bool hls_parse(const std::string &text, const std::string &url, HlsPlaylist *out)
{
    *out = HlsPlaylist{};
    std::uint64_t sequence = 0;
    std::string map, audio;
    std::int64_t offset = -1, length = -1, range_end = 0, map_offset = -1, map_length = -1;
    long bandwidth = -1, best = -1;
    bool segment = false, header = false;
    std::size_t at = text.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3 : 0;
    while (at < text.size())
    {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        if (line.empty())
            continue;
        if (line[0] == '#')
        {
            if (starts(line, "#EXTM3U"))
                header = true;
            else if (starts(line, "#EXT-X-STREAM-INF:"))
                bandwidth = std::atol(attribute(line, "BANDWIDTH").c_str());
            else if (starts(line, "#EXT-X-MEDIA:"))
            {
                // Una pista de audio aparte: la predeterminada, o la primera.
                const std::string uri = attribute(line, "URI");
                if (attribute(line, "TYPE") == "AUDIO" && !uri.empty() &&
                    (audio.empty() || attribute(line, "DEFAULT") == "YES"))
                    audio = uri;
            }
            else if (starts(line, "#EXT-X-TARGETDURATION:"))
                out->target_s = std::atof(line.c_str() + 22);
            else if (starts(line, "#EXT-X-MEDIA-SEQUENCE:"))
                sequence = std::strtoull(line.c_str() + 22, nullptr, 10);
            else if (starts(line, "#EXTINF:"))
                segment = true;
            else if (starts(line, "#EXT-X-ENDLIST"))
                out->ended = true;
            else if (starts(line, "#EXT-X-KEY:"))
                out->encrypted = attribute(line, "METHOD") != "NONE";
            else if (starts(line, "#EXT-X-MAP:"))
            {
                map = resolve(url, attribute(line, "URI"));
                map_offset = map_length = -1;
                const std::string range = attribute(line, "BYTERANGE");
                std::int64_t from = 0;
                if (!range.empty())
                    byte_range(range.c_str(), &map_offset, &map_length, &from);
            }
            else if (starts(line, "#EXT-X-BYTERANGE:"))
                byte_range(line.c_str() + 17, &offset, &length, &range_end);
            continue;
        }
        if (bandwidth >= 0)
        {
            const bool better = best < 0 || (bandwidth <= kMaxBandwidth ? best > kMaxBandwidth || bandwidth > best
                                                                       : bandwidth < best);
            if (better)
            {
                best = bandwidth;
                out->variant = resolve(url, line);
            }
            bandwidth = -1;
        }
        else if (segment && out->segments.size() < kMaxSegments)
        {
            HlsSegment item;
            item.url = resolve(url, line);
            item.map = map;
            item.map_offset = map_offset;
            item.map_length = map_length;
            item.sequence = sequence++;
            item.offset = offset;
            item.length = length;
            if (!item.url.empty())
                out->segments.push_back(std::move(item));
            segment = false;
            offset = length = -1;
        }
    }
    if (!audio.empty() && best >= 0)
    {
        const std::string only = resolve(url, audio);
        if (!only.empty())
            out->variant = only;
    }
    if (!(out->target_s >= 1 && out->target_s <= 60))
        out->target_s = 6;
    return header && (!out->variant.empty() || !out->segments.empty());
}

HlsReader::HlsReader()
{
    radio_ts_aac_init(&ts_, &HlsReader::on_audio, this);
}

int HlsReader::on_audio(const std::uint8_t *data, std::size_t size, void *user)
{
    static_cast<HlsReader *>(user)->out_.append(reinterpret_cast<const char *>(data), size);
    return 0;
}

// Baja la lista (y, si es la principal, la de la calidad elegida).
bool HlsReader::load(std::string *error)
{
    for (int depth = 0; depth < 4; ++depth)
    {
        HttpOptions options;
        if (!list_http_.open(url_, options) || list_http_.status() != 200)
        {
            *error = list_http_.error();
            return false;
        }
        std::string text;
        char chunk[16384];
        int got;
        while ((got = list_http_.read(chunk, sizeof chunk)) > 0 && text.size() < kMaxList)
            text.append(chunk, static_cast<std::size_t>(got));
        const std::string base = list_http_.url();
        if (got < 0 || !hls_parse(text, base.empty() ? url_ : base, &list_))
        {
            *error = "la lista HLS no se entiende";
            return false;
        }
        loaded_ms_ = now_ms();
        if (list_.variant.empty())
        {
            if (list_.encrypted)
                *error = "la transmisión está protegida";
            return !list_.encrypted;
        }
        url_ = list_.variant;
    }
    *error = "demasiadas listas encadenadas";
    return false;
}

bool HlsReader::open(const std::string &url, std::string *error)
{
    url_ = url;
    if (!load(error))
        return false;
    // En vivo se empieza tres segmentos antes del ultimo (RFC 8216, 6.3.3).
    const std::size_t count = list_.segments.size();
    next_ = list_.segments[list_.ended || count <= 3 ? 0 : count - 3].sequence;
    return true;
}

int HlsReader::fetch(const std::string &url, std::int64_t offset, std::int64_t length)
{
    HttpOptions options;
    if (length > 0)
        options.range = std::to_string(offset) + "-" + std::to_string(offset + length - 1);
    if (!http_.open(url, options))
        return -1;
    return http_.status() == 200 || http_.status() == 206 ? 0 : -1;
}

// Abre el segmento que sigue; en vivo espera a que aparezca. false = no hay mas.
bool HlsReader::next_segment()
{
    const std::int64_t since = now_ms();
    while (!http_cancelled())
    {
        const HlsSegment *found = nullptr;
        for (const HlsSegment &segment : list_.segments)
            if (segment.sequence >= next_)
            {
                found = &segment;
                break;
            }
        if (found != nullptr)
        {
            next_ = found->sequence + 1;
            if (!found->map.empty() && !map_sent_)
            {
                char chunk[8192];
                int got = fetch(found->map, found->map_offset, found->map_length);
                while (got == 0 && (got = http_.read(chunk, sizeof chunk)) > 0)
                {
                    out_.append(chunk, static_cast<std::size_t>(got));
                    got = 0;
                }
                map_sent_ = !out_.empty();
            }
            if (fetch(found->url, found->offset, found->length) == 0)
            {
                in_segment_ = first_ = true;
                return true;
            }
            if (++fails_ > 5)
                return false;
            continue; // un segmento que falta no corta la radio
        }
        if (list_.ended || now_ms() - since > 45000)
            return false;
        const std::int64_t wait = loaded_ms_ + static_cast<std::int64_t>(list_.target_s * 500) - now_ms();
        nap(static_cast<int>(wait > 700 ? wait : 700));
        std::string error;
        if (!load(&error))
        {
            if (++fails_ > 5)
                return false;
            continue;
        }
        // La lista empezo de nuevo, o quedamos muy atras: volver al vivo.
        const std::uint64_t last = list_.segments.back().sequence;
        if (next_ > last + 1 || next_ < list_.segments.front().sequence)
        {
            const std::size_t count = list_.segments.size();
            next_ = list_.segments[count > 3 ? count - 3 : 0].sequence;
            radio_ts_aac_reset(&ts_);
        }
    }
    return false;
}

int HlsReader::read(void *data, std::size_t size)
{
    for (;;)
    {
        if (taken_ < out_.size())
        {
            const std::size_t left = out_.size() - taken_;
            const std::size_t count = left < size ? left : size;
            std::memcpy(data, out_.data() + taken_, count);
            taken_ += count;
            if (taken_ == out_.size())
            {
                out_.clear();
                taken_ = 0;
            }
            return static_cast<int>(count);
        }
        if (!in_segment_)
        {
            if (!next_segment())
                return list_.ended && fails_ <= 5 && !http_cancelled() ? 0 : -1;
            continue;
        }
        std::uint8_t chunk[16384];
        const int got = http_.read(chunk, sizeof chunk);
        if (got <= 0)
        {
            in_segment_ = false;
            if (got < 0 && ++fails_ > 5)
                return -1;
            continue;
        }
        fails_ = 0;
        dry_ += static_cast<std::size_t>(got);
        if (dry_ > 12 * 1024 * 1024)
            return -1; // un TS sin audio AAC
        if (first_)
        {
            is_ts_ = chunk[0] == 0x47;
            first_ = false;
        }
        if (!is_ts_)
            out_.append(reinterpret_cast<const char *>(chunk), static_cast<std::size_t>(got));
        else if (radio_ts_aac_feed(&ts_, chunk, static_cast<std::size_t>(got)) != RADIO_TS_AAC_OK)
            radio_ts_aac_reset(&ts_); // un paquete roto: seguir con el proximo
        if (!out_.empty())
            dry_ = 0;
    }
}
