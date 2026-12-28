// Surround Test - que es un enlace: video, lista de YouTube, u otra cosa.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

struct Link
{
    std::string video;    // id de 11 caracteres
    std::string playlist; // id de la lista
    std::string url;      // cualquier otra direccion http(s)
};

// Acepta enlaces de YouTube (watch, youtu.be, shorts, live, embed, playlist,
// music.youtube.com), un id de video suelto, o la direccion de una radio o de un
// archivo, con o sin "https://".
Link parse_link(std::string text);
