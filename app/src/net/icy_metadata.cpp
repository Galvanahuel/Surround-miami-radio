// ProsperoRadio - Native PlayStation 5 radio application.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "icy_metadata.hpp"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static char ascii_lower(char value)
{
    return value >= 'A' && value <= 'Z' ? (char)(value + ('a' - 'A')) : value;
}

static bool equal_case(const char *value, size_t size, const char *text)
{
    const size_t length = strlen(text);
    if (size != length)
        return false;
    for (size_t i = 0U; i < size; ++i)
    {
        if (ascii_lower(value[i]) != ascii_lower(text[i]))
            return false;
    }
    return true;
}

size_t icy_metadata_interval_from_headers(const char *headers, size_t size)
{
    if (headers == nullptr)
        return 0U;
    size_t position = 0U;
    while (position < size)
    {
        const size_t start = position;
        while (position < size && headers[position] != '\r' && headers[position] != '\n')
            ++position;
        const size_t end = position;
        while (position < size && (headers[position] == '\r' || headers[position] == '\n'))
            ++position;

        size_t colon = start;
        while (colon < end && headers[colon] != ':')
            ++colon;
        if (colon == end || !equal_case(headers + start, colon - start, "icy-metaint"))
            continue;

        size_t at = colon + 1U;
        while (at < end && (headers[at] == ' ' || headers[at] == '\t'))
            ++at;
        size_t interval = 0U;
        const size_t digits = at;
        while (at < end && headers[at] >= '0' && headers[at] <= '9')
        {
            const size_t digit = (size_t)(headers[at] - '0');
            if (interval > (SIZE_MAX - digit) / 10U)
                return 0U;
            interval = interval * 10U + digit;
            ++at;
        }
        while (at < end && (headers[at] == ' ' || headers[at] == '\t'))
            ++at;
        return at == end && at != digits && interval != 0U ? interval : 0U;
    }
    return 0U;
}

void icy_metadata_reader_init(icy_metadata_reader_t *reader, icy_metadata_read_fn read,
                              void *context, size_t interval)
{
    if (reader == nullptr)
        return;
    memset(reader, 0, sizeof(*reader));
    reader->read = read;
    reader->context = context;
    reader->interval = interval;
    reader->audio_remaining = interval;
}

int icy_metadata_read(void *context, void *data, size_t size)
{
    auto *reader = static_cast<icy_metadata_reader_t *>(context);
    if (reader == nullptr || reader->read == nullptr || (data == nullptr && size != 0U))
        return -1;
    if (size == 0U)
        return 0;
    if (reader->interval == 0U)
        return reader->read(reader->context, data, size);

    for (;;)
    {
        if (reader->metadata_remaining != 0U)
        {
            // The block is kept whole: it is at most 4080 bytes.
            const size_t room = sizeof(reader->block) - reader->block_size;
            const size_t wanted =
                reader->metadata_remaining < room ? reader->metadata_remaining : room;
            const int received =
                reader->read(reader->context, reader->block + reader->block_size, wanted);
            if (received <= 0)
                return received;
            if ((size_t)received > wanted)
                return -1;
            reader->block_size += (size_t)received;
            reader->metadata_remaining -= (size_t)received;
            if (reader->metadata_remaining == 0U && reader->on_metadata != nullptr)
                reader->on_metadata(reader->metadata_context, reader->block, reader->block_size);
            continue;
        }
        if (reader->audio_remaining == 0U)
        {
            uint8_t length = 0U;
            const int received = reader->read(reader->context, &length, 1U);
            if (received <= 0)
                return received;
            if (received != 1)
                return -1;
            reader->metadata_remaining = (size_t)length * 16U;
            reader->block_size = 0U;
            reader->audio_remaining = reader->interval;
            continue;
        }

        const size_t wanted = size < reader->audio_remaining ? size : reader->audio_remaining;
        const int received = reader->read(reader->context, data, wanted);
        if (received <= 0)
            return received;
        if ((size_t)received > wanted)
            return -1;
        reader->audio_remaining -= (size_t)received;
        return received;
    }
}

static size_t append_utf8(char *out, size_t capacity, size_t at, unsigned codepoint)
{
    if (codepoint < 0x80U)
    {
        if (at + 1U < capacity)
            out[at++] = (char)codepoint;
        return at;
    }
    if (at + 2U < capacity)
    {
        out[at++] = (char)(0xC0U | (codepoint >> 6));
        out[at++] = (char)(0x80U | (codepoint & 0x3FU));
    }
    return at;
}

/* Valid UTF-8 as it is; anything else is read as Latin-1. */
static bool valid_utf8(const unsigned char *text, size_t size)
{
    size_t i = 0;
    while (i < size)
    {
        const unsigned char c = text[i];
        size_t extra = 0;
        if (c >= 0x80U)
        {
            if ((c >> 5) == 6U)
                extra = 1;
            else if ((c >> 4) == 14U)
                extra = 2;
            else if ((c >> 3) == 30U)
                extra = 3;
            else
                return false;
            if (i + extra >= size)
                return false;
        }
        for (size_t k = 1; k <= extra; ++k)
            if ((text[i + k] & 0xC0U) != 0x80U)
                return false;
        i += extra + 1U;
    }
    return true;
}

size_t icy_stream_title(const char *block, size_t size, char *out, size_t capacity)
{
    if (out == nullptr || capacity == 0U)
        return 0U;
    out[0] = '\0';
    if (block == nullptr)
        return 0U;
    // The block may be padded with NULs: it ends at the first.
    size_t length = 0;
    while (length < size && block[length] != '\0')
        ++length;
    static const char kKey[] = "StreamTitle='";
    const size_t key = sizeof(kKey) - 1U;
    size_t start = SIZE_MAX;
    for (size_t i = 0; i + key <= length; ++i)
    {
        if (memcmp(block + i, kKey, key) == 0)
        {
            start = i + key;
            break;
        }
    }
    if (start == SIZE_MAX)
        return 0U;
    // A title may hold apostrophes: it ends at "';", or at the last quote.
    size_t end = SIZE_MAX;
    for (size_t i = start; i + 1U < length; ++i)
    {
        if (block[i] == '\'' && block[i + 1U] == ';')
        {
            end = i;
            break;
        }
    }
    if (end == SIZE_MAX)
    {
        end = length;
        while (end > start && block[end - 1U] != '\'')
            --end;
        if (end == start)
            end = length;
        else
            --end;
    }
    while (start < end && (block[start] == ' ' || block[start] == '\t'))
        ++start;
    while (end > start && (block[end - 1U] == ' ' || block[end - 1U] == '\t'))
        --end;
    const auto *text = reinterpret_cast<const unsigned char *>(block + start);
    const size_t count = end - start;
    size_t at = 0;
    if (valid_utf8(text, count))
    {
        at = count < capacity - 1U ? count : capacity - 1U;
        // Never cut a character in two.
        while (at > 0U && at < count && (text[at] & 0xC0U) == 0x80U)
            --at;
        memcpy(out, text, at);
    }
    else
    {
        for (size_t i = 0; i < count; ++i)
            at = append_utf8(out, capacity, at, text[i]);
    }
    out[at] = '\0';
    // " - " alone is what a station sends between songs.
    bool meaningful = false;
    for (size_t i = 0; i < at; ++i)
        meaningful = meaningful || (out[i] != ' ' && out[i] != '-');
    if (!meaningful)
    {
        out[0] = '\0';
        return 0U;
    }
    return at;
}
