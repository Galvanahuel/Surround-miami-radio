// ProsperoRadio - Native PlayStation 5 radio application.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <stddef.h>

using icy_metadata_read_fn = int (*)(void * context, void * data, size_t size);
// A whole metadata block, as the station sent it (not terminated).
using icy_metadata_fn = void (*)(void * context, const char * block, size_t size);

#define ICY_METADATA_MAX (255U * 16U)

struct icy_metadata_reader_t {
    icy_metadata_read_fn read;
    void * context;
    size_t interval;
    size_t audio_remaining;
    size_t metadata_remaining;
    // Optional: told of every non-empty block once it is complete.
    icy_metadata_fn on_metadata;
    void * metadata_context;
    size_t block_size;
    char block[ICY_METADATA_MAX];
};

size_t icy_metadata_interval_from_headers(const char * headers, size_t size);
void icy_metadata_reader_init(icy_metadata_reader_t * reader,
                              icy_metadata_read_fn read, void * context,
                              size_t interval);
int icy_metadata_read(void * context, void * data, size_t size);
// The StreamTitle of a metadata block, as UTF-8 (a Latin-1 title is
// converted), trimmed. Returns its length; 0 when the block has none.
size_t icy_stream_title(const char * block, size_t size, char * out, size_t capacity);
