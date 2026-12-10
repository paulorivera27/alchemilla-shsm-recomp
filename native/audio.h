// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_AUDIO_H
#define THAWMERE_AUDIO_H

#include "audio_sink.h"
#include "core/cpu.h"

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

/** Finishes the WAV capture, if any. */
void audio_sink_finish(void);

/** Prints how many periods the sink delivered, how many found no new buffer and the capture state. */
void audio_report(void);

#ifdef __cplusplus
}
#endif

#endif
