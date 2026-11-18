// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_AUDIO_H
#define THAWMERE_AUDIO_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Registers the silent replacement for the AX output DSP boot and, when its callback slots are in the map, the one
 * for the AX output quit. Also registers the audio clock: while an AI DMA is started, every time the buffer would
 * have played (its length as 16-bit stereo at 32 kHz) the DSP resume callback and then the registered AI DMA
 * callback are queued. Needs the three AI DMA functions, the resume callback and the quit replacement in the
 * map, otherwise there is no clock.
 */
void audio_hooks_init(const SymMap* map);

/**
 * The audio clock alone, for when the native audio library replaces the AX output code: while an AI DMA is started,
 * every time the buffer would have played, the callback in the AI DMA callback slot is queued. The DSP callbacks and
 * the output quit are not touched; the library stops the clock itself by stopping the DMA. Needs the three AI DMA
 * functions and the slot in the map, otherwise there is no clock.
 */
void audio_hooks_init_native(const SymMap* map);

/**
 * One audio period begins: sends the DMA buffer armed during the previous period to the sink (see audio_sink_period).
 * The clock queues the DSP resume callback first in every tick of the native clock; the native audio library hooks
 * that function and calls this.
 */
void audio_period(CPUState* cpu);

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
