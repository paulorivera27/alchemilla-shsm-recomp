// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_AUDIO_SINK_H
#define THAWMERE_AUDIO_SINK_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_SINK_FRAMES_MAX 0x2000u
#define AUDIO_SINK_RATE_HZ 32000u

/** Receives interleaved stereo 16-bit samples in host byte order, left first, at AUDIO_SINK_RATE_HZ. */
typedef void (*AudioSinkOutput)(void* ctx, const int16_t* samples, uint32_t frames);

/** Reads a big-endian 16-bit word of guest memory. */
typedef uint16_t (*AudioSinkLoad16)(void* ctx, uint32_t address);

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
 * Opens a WAV file sink (32 kHz, 16-bit stereo) at path, which must pass audio_sink_path_allowed; NULL on failure.
 * A link in the last component of the path is not followed, so the file cannot end up outside the checked directory.
 */
FILE* audio_sink_open_wav(const char* path);

/** Writes samples to a WAV sink opened by audio_sink_open_wav; ctx is the FILE. A failed write shows in the result of
 * audio_sink_close_wav. */
void audio_sink_write_wav(void* ctx, const int16_t* samples, uint32_t frames);

/** Patches the sizes into the header of a WAV sink and closes it. Returns false when a write failed at any time. */
bool audio_sink_close_wav(FILE* file);

#ifdef __cplusplus
}
#endif

#endif
