// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include "audio_sink.h"

#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define WAV_HEADER_BYTES 44u
#define WAV_HEADER_SIZE_FIELD_BASE 36u
#define WAV_DATA_LIMIT (0xFFFFFFFFu - WAV_HEADER_SIZE_FIELD_BASE)
#define WAV_SLOTS 4u

typedef struct WavSlot {
    bool used;
    FILE* file;
    int fd;
    uint64_t dropped;
} WavSlot;

static WavSlot g_wav_slots[WAV_SLOTS];
static uint32_t g_wav_limit = WAV_DATA_LIMIT;
static AudioSinkWriteFn g_write = write;
static int64_t default_seek(int fd, int64_t offset, int whence);
static AudioSinkSeekFn g_seek = default_seek;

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

/**
 * Opens path for writing through its resolved directory: the canonical directory is opened once without following a
 * link in its last component, and the file is created relative to that descriptor without following a link in the
 * file name. The file is opened without blocking and without becoming the controlling terminal; a failed open prints
 * nothing. A file that opens and is not a regular file is closed again with nothing written and the reason is
 * reported; a regular one is made blocking again. It is not truncated. When root is not NULL the resolved path must
 * lie inside the resolved root. Returns the descriptor or -1.
 */
static int create_in_resolved_directory(const char* root, const char* path) {
    char target[PATH_MAX];
    if (!resolve(path, target, sizeof(target)))
        return -1;
    if (root) {
        char real_root[PATH_MAX];
        if (!realpath(root, real_root))
            return -1;
        const size_t n = strlen(real_root);
        if (strncmp(target, real_root, n) != 0 || target[n] != '/')
            return -1;
    }
    char* slash = strrchr(target, '/');
    if (!slash)
        return -1;
    *slash = '\0';
    const char* name = slash + 1;
    const int dir_fd = open(target[0] ? target : "/", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir_fd < 0)
        return -1;
    const int fd = openat(dir_fd, name, O_WRONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC, 0600);
    close(dir_fd);
    if (fd < 0)
        return -1;
    struct stat info;
    if (fstat(fd, &info) != 0) {
        fprintf(stderr, "[audio] cannot examine %s (%s), no capture\n", path, strerror(errno));
        close(fd);
        return -1;
    }
    if (!S_ISREG(info.st_mode)) {
        fprintf(stderr, "[audio] %s is not a regular file, no capture\n", path);
        close(fd);
        return -1;
    }
    const int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) != 0) {
        fprintf(stderr, "[audio] cannot make %s blocking (%s), no capture\n", path, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

/** The system seek, as AudioSinkSeekFn. */
static int64_t default_seek(int fd, int64_t offset, int whence) {
    return (int64_t)lseek(fd, (off_t)offset, whence);
}

/**
 * Stream write of a WAV sink: writes all of the buffer to the descriptor, retrying after an interrupted call. Returns
 * the bytes written, or -1 when nothing could be written; a call that writes 0 bytes counts as an error, so the loop
 * ends.
 */
static ssize_t wav_cookie_write(void* cookie, const char* buffer, size_t size) {
    const WavSlot* slot = (const WavSlot*)cookie;
    size_t done = 0;
    while (done < size) {
        const ssize_t n = g_write(slot->fd, buffer + done, size - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return done ? (ssize_t)done : -1;
        done += (size_t)n;
    }
    return (ssize_t)done;
}

/** Stream seek of a WAV sink: moves the descriptor and reports the new position through offset. */
static int wav_cookie_seek(void* cookie, off64_t* offset, int whence) {
    const WavSlot* slot = (const WavSlot*)cookie;
    const int64_t position = g_seek(slot->fd, (int64_t)*offset, whence);
    if (position < 0)
        return -1;
    *offset = (off64_t)position;
    return 0;
}

/** Stream close of a WAV sink: closes the descriptor and releases the slot, so no slot outlives its stream. */
static int wav_cookie_close(void* cookie) {
    WavSlot* slot = (WavSlot*)cookie;
    const int result = close(slot->fd);
    memset(slot, 0, sizeof(*slot));
    return result;
}

/** Returns the slot of a stream still open, or NULL. */
static WavSlot* slot_of(const FILE* file) {
    for (uint32_t i = 0; i < WAV_SLOTS; i++)
        if (g_wav_slots[i].used && g_wav_slots[i].file == file)
            return &g_wav_slots[i];
    return NULL;
}

/**
 * Opens a WAV sink at path, confined to root when root is not NULL. A free slot is taken first, and an existing file
 * is truncated only once the stream exists, so every refusal before that point (no slot, path, open, stream) leaves
 * an existing file as it was; a failure of the truncation or of the header write after it does not. The stream
 * releases its slot when it is closed, whichever call closes it. Writes the empty header; returns NULL on failure.
 */
static FILE* open_wav(const char* root, const char* path) {
    WavSlot* slot = NULL;
    for (uint32_t i = 0; i < WAV_SLOTS && !slot; i++)
        if (!g_wav_slots[i].used)
            slot = &g_wav_slots[i];
    if (!slot)
        return NULL;
    memset(slot, 0, sizeof(*slot));
    slot->used = true;
    slot->fd = create_in_resolved_directory(root, path);
    if (slot->fd < 0) {
        memset(slot, 0, sizeof(*slot));
        return NULL;
    }
    const cookie_io_functions_t functions = {NULL, wav_cookie_write, wav_cookie_seek, wav_cookie_close};
    FILE* file = fopencookie(slot, "w", functions);
    if (!file) {
        close(slot->fd);
        memset(slot, 0, sizeof(*slot));
        return NULL;
    }
    slot->file = file;
    uint8_t header[WAV_HEADER_BYTES];
    wav_header(header, 0);
    if (ftruncate(slot->fd, 0) != 0 || fwrite(header, 1, sizeof(header), file) != sizeof(header)) {
        fclose(file);
        return NULL;
    }
    return file;
}

FILE* audio_sink_open_wav(const char* path) {
    return open_wav(NULL, path);
}

FILE* audio_sink_open_wav_in(const char* dir, const char* path) {
    return open_wav(dir, path);
}

void audio_sink_set_io_hooks(AudioSinkWriteFn write_fn, AudioSinkSeekFn seek_fn) {
    g_write = write_fn ? write_fn : write;
    g_seek = seek_fn ? seek_fn : default_seek;
}

void audio_sink_set_wav_limit(uint32_t data_bytes) {
    g_wav_limit = data_bytes && data_bytes < WAV_DATA_LIMIT ? data_bytes : WAV_DATA_LIMIT;
}

void audio_sink_write_wav(void* ctx, const int16_t* samples, uint32_t frames) {
    FILE* file = (FILE*)ctx;
    static uint8_t chunk[AUDIO_SINK_FRAMES_MAX * 4u];
    WavSlot* slot = slot_of(file);
    while (frames) {
        const uint32_t count = frames < AUDIO_SINK_FRAMES_MAX ? frames : AUDIO_SINK_FRAMES_MAX;
        const off_t end = ftello(file);
        const uint64_t data = end >= (off_t)WAV_HEADER_BYTES ? (uint64_t)(end - (off_t)WAV_HEADER_BYTES) : 0u;
        bool failed = end < 0 || (slot && slot->dropped) || data + (uint64_t)count * 4u > g_wav_limit;
        if (!failed) {
            for (uint32_t i = 0; i < count * 2u; i++) {
                chunk[2u * i] = (uint8_t)((uint16_t)samples[i] & 0xFFu);
                chunk[2u * i + 1u] = (uint8_t)((uint16_t)samples[i] >> 8);
            }
            failed = fwrite(chunk, 1, (size_t)count * 4u, file) != (size_t)count * 4u || fflush(file) != 0;
        }
        if (failed && slot)
            slot->dropped++;
        samples += (size_t)count * 2u;
        frames -= count;
    }
}

bool audio_sink_close_wav(FILE* file) {
    const WavSlot* slot = slot_of(file);
    const uint64_t dropped = slot ? slot->dropped : 0;
    bool patched = false;
    const off_t end = ftello(file);
    if (end >= (off_t)WAV_HEADER_BYTES) {
        uint8_t header[WAV_HEADER_BYTES];
        const uint64_t data = (uint64_t)(end - (off_t)WAV_HEADER_BYTES);
        wav_header(header, (uint32_t)(data < WAV_DATA_LIMIT ? data : WAV_DATA_LIMIT));
        patched = fseeko(file, 0, SEEK_SET) == 0 && fwrite(header, 1, sizeof(header), file) == sizeof(header);
    }
    if (dropped)
        fprintf(stderr, "[audio] the WAV capture dropped sample pieces: %" PRIu64 " (size limit or a stream error)\n",
                dropped);
    const bool clean = !ferror(file);
    return fclose(file) == 0 && clean && patched && dropped == 0;
}
