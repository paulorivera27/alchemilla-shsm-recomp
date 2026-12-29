// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_AUDIO_H
#define ALCHEMILLA_AUDIO_H

#include "audio_sink.h"
#include "core/cpu.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Returns the audio sink, created on first use, reading guest memory through cpu. */
AudioSink* audio_sink_for(CPUState* cpu);

/**
 * Sends everything the sink receives to a WAV file at path (32 kHz, 16-bit stereo). The file must lie inside
 * private_dir; a capture is game audio and is never committed. Returns false, with a message, when it does not.
 */
bool audio_sink_to_wav(const char* private_dir, const char* path);

/**
 * Sends everything the sink receives also to output (with ctx), next to a WAV capture if one is open; a null output
 * removes it. The output is called on the thread that runs the sink.
 */
void audio_set_live(AudioSinkOutput output, void* ctx);

/** Finishes the WAV capture, if any; a live output stays set. */
void audio_sink_finish(void);

/** Prints how many periods the sink delivered, how many found no new buffer and the capture state. */
void audio_report(void);

/** Saves or loads whether the sink plays and the buffer armed for its next period. */
void audio_state(StateIo* io);

#ifdef __cplusplus
}
#endif

#endif
