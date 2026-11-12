// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_AUDIO_H
#define THAWMERE_AUDIO_H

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

#ifdef __cplusplus
}
#endif

#endif
