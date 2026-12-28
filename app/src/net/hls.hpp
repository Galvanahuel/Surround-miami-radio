// Surround Test - HLS (.m3u8, RFC 8216): el audio de una transmision, como un
// flujo corrido de bytes. Los segmentos MPEG-TS salen como AAC (ADTS); los que
// ya son AAC suelto o MP4 fragmentado salen tal cual.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "net/http.hpp"
#include "net/radio_ts_aac.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct HlsSegment
{
    std::string url;
    std::string map;        // EXT-X-MAP: la cabecera del MP4
    std::int64_t map_offset = -1, map_length = -1;
    std::uint64_t sequence = 0;
    std::int64_t offset = -1, length = -1; // EXT-X-BYTERANGE
};

struct HlsPlaylist
{
    std::string variant; // lista principal: la direccion de la calidad elegida
    std::vector<HlsSegment> segments;
    double target_s = 6;
    bool ended = false; // no es en vivo
    bool encrypted = false;
};

// Lee una lista. false = no es HLS o no trae nada.
bool hls_parse(const std::string &text, const std::string &url, HlsPlaylist *out);

class HlsReader
{
  public:
    HlsReader();
    bool open(const std::string &url, std::string *error);
    int read(void *data, std::size_t size); // >0 bytes, 0 = final, <0 = se corto
    bool live() const { return !list_.ended; }

  private:
    bool load(std::string *error);
    bool next_segment();
    int fetch(const std::string &url, std::int64_t offset, std::int64_t length);
    static int on_audio(const std::uint8_t *data, std::size_t size, void *user);

    std::string url_;
    HlsPlaylist list_;
    HttpStream http_;
    HttpStream list_http_;
    radio_ts_aac_parser_t ts_;
    std::string out_;
    std::size_t taken_ = 0;
    std::uint64_t next_ = 0;
    std::int64_t loaded_ms_ = 0;
    bool in_segment_ = false;
    bool first_ = true; // primeros bytes del segmento: dicen el contenedor
    bool is_ts_ = false;
    bool map_sent_ = false;
    int fails_ = 0;
    std::size_t dry_ = 0; // bytes seguidos sin nada de audio
};
