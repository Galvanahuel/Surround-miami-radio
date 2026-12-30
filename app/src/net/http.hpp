// Surround Test - descargas con libcurl.
// Copyright (C) 2026 BlackBearReloaded (multi_reader.cpp de
// ps5-native-app-boilerplate y http_curl.cpp de youtube-tv, de donde sale)
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "online.h"

#include <curl/curl.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// El corte de los pedidos de este hilo (yt::http::perform y HttpStream): se
// consulta mientras se espera a la red.
void http_set_cancel(const net_ctx_t *ctx);
bool http_cancelled();

// 4 o 6: la clase de direccion que pidio un enlace de audio de YouTube, que solo
// se deja bajar desde esa misma. 0 = no es uno de esos.
int http_link_family(const std::string &url);

struct HttpOptions
{
    std::vector<std::string> headers;
    std::string user_agent;
    std::string range; // "0-1048575"
    long connect_ms = 12000;
    long receive_ms = 12000;
};

// Una descarga que se lee de a poco. El hilo que llama a open() o read() es el
// que mueve la transferencia; lo recibido y no leido queda en un buffer que, al
// llegar a 1 MiB, pausa la descarga. La conexion se reutiliza entre pedidos.
class HttpStream
{
  public:
    HttpStream() = default;
    HttpStream(const HttpStream &) = delete;
    HttpStream &operator=(const HttpStream &) = delete;
    ~HttpStream();

    // Espera la cabecera de la respuesta final. false = no hubo respuesta.
    bool open(const std::string &url, const HttpOptions &options);
    // >0 bytes, 0 = final del cuerpo, <0 = se corto o se cancelo.
    int read(void *data, std::size_t size);
    void close();

    long status() const { return status_; }
    const std::string &headers() const { return headers_; }
    std::string header(const char *name) const; // en minusculas
    std::string url() const;                    // despues de las redirecciones
    std::int64_t content_length() const;        // -1 = no lo dice
    std::string error() const;                  // motivo legible

  private:
    void drive();
    static std::size_t on_header(char *data, std::size_t size, std::size_t count, void *user);
    static std::size_t on_body(char *data, std::size_t size, std::size_t count, void *user);

    CURLM *multi_ = nullptr;
    CURL *easy_ = nullptr;
    curl_slist *list_ = nullptr;
    std::string headers_;
    std::string body_; // recibido; sin leer desde taken_
    std::size_t taken_ = 0;
    long status_ = 0;
    long receive_ms_ = 0;
    CURLcode result_ = CURLE_OK;
    bool headers_done_ = false;
    bool done_ = false;
    bool paused_ = false;
};
