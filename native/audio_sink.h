// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_AUDIO_SINK_H
#define ALCHEMILLA_AUDIO_SINK_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_SINK_FRAMES_MAX 0x2000u
#define AUDIO_SINK_RATE_HZ 32000u

/** Receives interleaved stereo 16-bit samples in host byte order, left first, at AUDIO_SINK_RATE_HZ. */
typedef void (*AudioSinkOutput)(void* ctx, const int16_t* samples, uint32_t frames);

/** Reads a big-endian 16-bit word of guest memory. */
typedef uint16_t (*AudioSinkLoad16)(void* ctx, uint32_t address);

/**
 * The sink state. The sink and the WAV functions below are single-threaded: the WAV slot table and the sample chunk
 * buffer are not locked, so all calls must come from one thread.
 */
typedef struct AudioSink {
    AudioSinkLoad16 load16;
    void* load_ctx;
    AudioSinkOutput output;
    void* output_ctx;
    bool started;
    bool armed;
    uint32_t address;
    uint32_t length;
    uint64_t periods_sent;
    uint64_t periods_unfed;
    uint64_t frames_sent;
    uint64_t oversize;
} AudioSink;

/** Prepares an idle sink that reads guest memory through load16; it has no output until one is set. */
void audio_sink_init(AudioSink* sink, AudioSinkLoad16 load16);

/** Sets where samples go; a null output drops them (the default). */
void audio_sink_set_output(AudioSink* sink, AudioSinkOutput output, void* ctx);

/** Sets the context passed to the guest memory reader. */
void audio_sink_set_memory(AudioSink* sink, void* ctx);

/** An audio DMA buffer was armed: the most recent arm of a period is the one that will play. */
void audio_sink_arm(AudioSink* sink, uint32_t address, uint32_t length);

/** The DMA started: periods are delivered from now on. */
void audio_sink_start(AudioSink* sink);

/** The DMA stopped: nothing further is sent and the armed buffer is forgotten. */
void audio_sink_stop(AudioSink* sink);

/**
 * One audio period begins. Sends the buffer armed since the previous period (its pairs are big-endian s16, right
 * sample first, as the console's audio interface plays them) and forgets it; when none was armed nothing is sent and
 * the unfed count grows. Does nothing before start or after stop. A buffer longer than AUDIO_SINK_FRAMES_MAX frames
 * is cut and counted.
 */
void audio_sink_period(AudioSink* sink);

/** Returns the address, as armed, of the buffer most recently armed; it stays after a period consumed the buffer. */
uint32_t audio_sink_last_armed(const AudioSink* sink);

/**
 * Accepts path for a file sink only when it names a file inside the private directory of the repository, which
 * holds everything derived from the game. dir is that directory. Returns false for any other path, including ones
 * that climb out of it.
 */
bool audio_sink_path_allowed(const char* dir, const char* path);

/**
 * Opens a WAV file sink (32 kHz, 16-bit stereo) at path; NULL on failure. The directory part of the path is resolved
 * once and the resolved directory is opened with O_DIRECTORY and O_NOFOLLOW; the file is then created relative to
 * that descriptor, and a link as the file name is not followed (a dangling link included). A swap of an earlier
 * component of the path between the resolution and the open is not closed. Links in earlier components are resolved,
 * not refused: use audio_sink_open_wav_in to confine the file to a directory. The file is opened without blocking and
 * must be a regular file. A non-regular file that opens (a device, a FIFO with a reader) is closed again with nothing
 * written and reported on stderr; one whose open itself fails (a FIFO with no reader, a directory) is refused without
 * a message. Blocking mode is restored before anything is written. At most four sinks are open at once. An existing
 * file is truncated only once the stream exists, so a refused open (no free place, path, open, file type) leaves it as
 * it was. A sink releases its place when its stream is closed by any call.
 */
FILE* audio_sink_open_wav(const char* path);

/**
 * As audio_sink_open_wav, and the resolved path must also lie inside the resolved directory dir, checked on the same
 * resolution that is opened (see audio_sink_path_allowed for the rules); NULL otherwise.
 */
FILE* audio_sink_open_wav_in(const char* dir, const char* path);

/** Replacement for write(2), for tests. */
typedef ssize_t (*AudioSinkWriteFn)(int fd, const void* buffer, size_t size);

/** Replacement for lseek(2), for tests; offsets are 64 bits whatever the translation unit's file offset size. */
typedef int64_t (*AudioSinkSeekFn)(int fd, int64_t offset, int whence);

/**
 * Replaces the write and seek calls a WAV sink makes on its descriptor, for tests; a NULL argument restores the
 * system call. Applies to all sinks, at their next call.
 */
void audio_sink_set_io_hooks(AudioSinkWriteFn write_fn, AudioSinkSeekFn seek_fn);

/**
 * Sets how many bytes of sample data a WAV sink accepts, for tests; 0, or a value above the largest the 32-bit header
 * sizes can describe (0xFFFFFFFF less 36), selects that largest value. Applies to all sinks, at their next write.
 */
void audio_sink_set_wav_limit(uint32_t data_bytes);

/**
 * Writes frames stereo frames of samples to a WAV sink opened by audio_sink_open_wav; ctx is the FILE. Any number of
 * frames is accepted and handled in pieces of at most AUDIO_SINK_FRAMES_MAX frames. A piece that would take the sample
 * data past the limit, or that is written when the position of the stream cannot be read, is dropped whole and
 * counted. A piece whose write or flush fails is counted as dropped too, though part of it may already be in the
 * file. Every later piece of that sink is skipped and counted, so samples never follow a gap, and
 * audio_sink_close_wav returns false.
 */
void audio_sink_write_wav(void* ctx, const int16_t* samples, uint32_t frames);

/**
 * Patches the sizes into the header of a WAV sink and closes it. Returns false when a write failed at any time, the
 * header could not be read back in position or written, or any piece of samples was dropped (the count of dropped
 * pieces is printed to stderr).
 */
bool audio_sink_close_wav(FILE* file);

#ifdef __cplusplus
}
#endif

#endif
