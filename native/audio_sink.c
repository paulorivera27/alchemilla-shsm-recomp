// SPDX-License-Identifier: GPL-3.0-or-later
#define _DEFAULT_SOURCE
#include "audio_sink.h"

#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WAV_HEADER_BYTES 44u

void audio_sink_init(AudioSink* sink, AudioSinkLoad16 load16) {
    memset(sink, 0, sizeof(*sink));
    sink->load16 = load16;
}

void audio_sink_set_output(AudioSink* sink, AudioSinkOutput output, void* ctx) {
    sink->output = output;
    sink->output_ctx = ctx;
}

void audio_sink_set_memory(AudioSink* sink, void* ctx) {
    sink->load_ctx = ctx;
}

void audio_sink_arm(AudioSink* sink, uint32_t address, uint32_t length) {
    sink->address = address;
    sink->length = length;
    sink->armed = length >= 4u;
}

void audio_sink_start(AudioSink* sink) {
    sink->started = true;
}

uint32_t audio_sink_last_armed(const AudioSink* sink) {
    return sink->address;
}

void audio_sink_stop(AudioSink* sink) {
    sink->started = false;
    sink->armed = false;
}

void audio_sink_period(AudioSink* sink) {
    if (!sink->started)
        return;
    if (!sink->armed) {
        sink->periods_unfed++;
        return;
    }
    sink->armed = false;
    uint32_t frames = sink->length / 4u;
    if (frames > AUDIO_SINK_FRAMES_MAX) {
        frames = AUDIO_SINK_FRAMES_MAX;
        sink->oversize++;
    }
    sink->periods_sent++;
    sink->frames_sent += frames;
    if (!sink->output)
        return;
    static int16_t samples[AUDIO_SINK_FRAMES_MAX * 2u];
    for (uint32_t i = 0; i < frames; i++) {
        const uint32_t pair = sink->address + i * 4u;
        const int16_t right = (int16_t)sink->load16(sink->load_ctx, pair);
        const int16_t left = (int16_t)sink->load16(sink->load_ctx, pair + 2u);
        samples[2u * i] = left;
        samples[2u * i + 1u] = right;
    }
    sink->output(sink->output_ctx, samples, frames);
}

/** Resolves path to an absolute path whose file need not exist, by resolving its directory; false when that fails. */
static bool resolve(const char* path, char* out, size_t size) {
    char copy[PATH_MAX];
    if (strlen(path) >= sizeof(copy))
        return false;
    strcpy(copy, path);
    char* slash = strrchr(copy, '/');
    char dir[PATH_MAX];
    const char* name = copy;
    if (slash) {
        *slash = '\0';
        name = slash + 1;
        if (!realpath(copy[0] ? copy : "/", dir))
            return false;
    } else if (!realpath(".", dir)) {
        return false;
    }
    if (!*name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || strlen(dir) + strlen(name) + 2u > size)
        return false;
    return (size_t)snprintf(out, size, "%s/%s", dir, name) < size;
}

bool audio_sink_path_allowed(const char* dir, const char* path) {
    char root[PATH_MAX];
    char target[PATH_MAX];
    if (!realpath(dir, root) || !resolve(path, target, sizeof(target)))
        return false;
    const size_t n = strlen(root);
    return strncmp(target, root, n) == 0 && target[n] == '/';
}

/** Writes a little-endian 32-bit number. */
static void put32(uint8_t* out, uint32_t value) {
    for (int i = 0; i < 4; i++)
        out[i] = (uint8_t)(value >> (8 * i));
}

/** Writes the 44-byte header of a 32 kHz 16-bit stereo WAV holding data_bytes bytes of samples. */
static void wav_header(uint8_t* out, uint32_t data_bytes) {
    memcpy(out, "RIFF", 4);
    put32(out + 4, 36u + data_bytes);
    memcpy(out + 8, "WAVEfmt ", 8);
    put32(out + 16, 16u);
    out[20] = 1;
    out[21] = 0;
    out[22] = 2;
    out[23] = 0;
    put32(out + 24, AUDIO_SINK_RATE_HZ);
    put32(out + 28, AUDIO_SINK_RATE_HZ * 4u);
    out[32] = 4;
    out[33] = 0;
    out[34] = 16;
    out[35] = 0;
    memcpy(out + 36, "data", 4);
    put32(out + 40, data_bytes);
}

FILE* audio_sink_open_wav(const char* path) {
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return NULL;
    FILE* file = fdopen(fd, "wb");
    if (!file) {
        close(fd);
        return NULL;
    }
    uint8_t header[WAV_HEADER_BYTES];
    wav_header(header, 0);
    if (fwrite(header, 1, sizeof(header), file) != sizeof(header)) {
        fclose(file);
        return NULL;
    }
    return file;
}

void audio_sink_write_wav(void* ctx, const int16_t* samples, uint32_t frames) {
    FILE* file = (FILE*)ctx;
    static uint8_t chunk[AUDIO_SINK_FRAMES_MAX * 4u];
    for (uint32_t i = 0; i < frames * 2u; i++) {
        chunk[2u * i] = (uint8_t)((uint16_t)samples[i] & 0xFFu);
        chunk[2u * i + 1u] = (uint8_t)((uint16_t)samples[i] >> 8);
    }
    fwrite(chunk, 1, (size_t)frames * 4u, file);
    fflush(file);
}

bool audio_sink_close_wav(FILE* file) {
    const long end = ftell(file);
    if (end >= (long)WAV_HEADER_BYTES) {
        uint8_t header[WAV_HEADER_BYTES];
        wav_header(header, (uint32_t)(end - (long)WAV_HEADER_BYTES));
        fseek(file, 0, SEEK_SET);
        fwrite(header, 1, sizeof(header), file);
    }
    const bool clean = !ferror(file);
    return fclose(file) == 0 && clean;
}
