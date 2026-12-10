// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_AXFRAMEPROBE_H
#define THAWMERE_AXFRAMEPROBE_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Measurement tool for the audio library's own frame function, off unless THAWMERE_AXFRAMEPROBE names an output file
 * inside private_dir. Refuses to start when the native audio library, THAWMERE_AXTRACE or THAWMERE_AXPROBE is on. At
 * the entry of the audio frame numbered THAWMERE_AXFRAMEPROBE_AT (default 3000) it acquires one voice through the
 * game's own acquire function, with no callback and the highest priority. Then, once per audio frame, it makes chosen
 * bytes of that voice's parameter area differ from its parameter block, writes one mask into the change-flag word and,
 * at the next frame, writes down which block bytes took the parameter area's value, which parameter bytes changed and
 * the flag word, and puts parameter area, flag word, stop-pending word and block back as they were two frames after the
 * acquire. Masks: none and each single bit, in two scrambled passes and two passes over the on and running words (low
 * and high byte); then a few with the voice running. At the next frame it frees the voice through the game's own free
 * function and reports any difference from the voice as found before the acquire. Geometry comes from the descriptor at
 * layout_path; the block's address from the voice's own parameter area. The run is not comparable with the baselines.
 * Must be called after every replacement is registered.
 */
void axframeprobe_init(CPUState* cpu, const SymMap* map, const char* private_dir, const char* layout_path);

#ifdef __cplusplus
}
#endif

#endif
