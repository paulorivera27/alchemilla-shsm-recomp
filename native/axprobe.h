// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_AXPROBE_H
#define THAWMERE_AXPROBE_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Measurement tool for the voice setters of the audio library, off unless THAWMERE_AXPROBE names an output file
 * inside private_dir and THAWMERE_AXTRACE is unset. Once, at the first wait for a retrace, it calls every setter found
 * in the map many times on a scratch voice with made-up arguments and writes down which bytes of the voice and of the
 * argument block each call changed, for several initial contents, and whether anything else in guest memory changed;
 * it ends with the low-pass coefficient helper's results for every 16-bit frequency. A replaced setter is called
 * through its replacement, so the outputs of a run with and without the replacements can be compared; the output does
 * not say which it was, so keep it with the run log. It takes memory from the top of the arena, so a probe run is not
 * comparable with the baselines. A run that cannot start the probe says so, creates no file and leaves an existing one
 * unchanged; arena memory already taken is not given back. Must be called after boot_setup and after every replacement
 * is registered.
 */
void axprobe_init(CPUState* cpu, const SymMap* map, const char* private_dir);

#ifdef __cplusplus
}
#endif

#endif
