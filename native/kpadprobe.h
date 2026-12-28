// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_KPADPROBE_H
#define THAWMERE_KPADPROBE_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Measuring tools of the native WPAD measuring build, black box only (inputs and outputs of the game's KPAD):
 * THAWMERE_KPAD_LOG=1 prints the arguments of the game's KPAD set-up calls; THAWMERE_KPAD_DUMP=<n> prints the
 * records of the first n reads of the game's KPADRead that return at least one record; THAWMERE_KPADPROBE=<file
 * inside private_dir> runs, once, on entry to the first call of the game's KPADRead after one of its reads returned
 * a record, a fixed set of experiments that feed synthetic raw samples to the game's KPAD (synchronous guest calls,
 * records on scratch memory) and write what its reads return; the cases that use the game's own pos parameter pair and
 * revise mode take the values the game passed before the probe, and the probe sets them again at its end. A probe run
 * changes KPAD's state and takes arena memory, so it is never a baseline. THAWMERE_KPADPROBE_CASES selects the set:
 * stage1 (default) the experiments above; values only the tuning numbers read; stage2 the tuning numbers and the
 * stage-2 cases (pointer smoothing on a channel the game never set, sticks and triggers, acceleration limits, acc
 * vertical), each record written with the raw input of its sample. At the game's first KPADInit call the tuning
 * numbers are read by name through the layout file at layout_path and the verified map file at verified_path (the
 * loader's report on stderr); kpadprobe_report reads them again. Call after wpad_hooks_init succeeded.
 */
void kpadprobe_init(CPUState* cpu, const SymMap* map, const char* private_dir, const char* verified_path,
                    const char* layout_path);

/** Prints how many of the KPAD tuning numbers came from the game's data and which changed since; nothing before. */
void kpadprobe_report(void);

#ifdef __cplusplus
}
#endif

#endif
