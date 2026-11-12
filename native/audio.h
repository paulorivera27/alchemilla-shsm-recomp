// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_AUDIO_H
#define THAWMERE_AUDIO_H

#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Registers the silent replacement for the AX output DSP boot and, when its callback slots are in the map, the one
 * for the AX output quit.
 */
void audio_hooks_init(const SymMap* map);

#ifdef __cplusplus
}
#endif

#endif
