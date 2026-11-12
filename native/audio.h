// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_AUDIO_H
#define THAWMERE_AUDIO_H

#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Registers the temporary silent stand-ins for the AX output and its DSP task. They keep the library's
 * initialisation and shutdown from waiting on a DSP that does not exist; no audio frame is ever produced.
 */
void audio_hooks_init(const SymMap* map);

#ifdef __cplusplus
}
#endif

#endif
