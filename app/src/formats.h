/* Surround Test - las extensiones de musica. Las comparten la app (decode.c) y
 * el escaner (walk.h). El formato real se decide por el contenido (decode.c). */
#pragma once

#include <string.h>
#include <strings.h>

#define FMT_NAMES "MP3, M4A/AAC, OGG, Opus, FLAC, WAV y AIFF"

static inline int fmt_is_music(const char *name) {
    static const char *const ext[] = {
        "mp3", "m4a", "m4b", "aac", "ogg", "oga", "opus", "flac", "wav", "aif", "aiff",
    };
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    for (size_t i = 0; i < sizeof ext / sizeof ext[0]; i++)
        if (!strcasecmp(dot + 1, ext[i])) return 1;
    return 0;
}
