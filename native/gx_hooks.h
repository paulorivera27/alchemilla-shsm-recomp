// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_GX_HOOKS_H
#define THAWMERE_GX_HOOKS_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Starts the shadow comparison of the graphics library: each hooked SDK graphics function still runs in the game,
 * Aurora's graphics API gets the same call, and the registers the two command streams produce are compared at each
 * draw and display-list call. Only names in the verified map at the symbol map's address are hooked; others are
 * reported. The layout file (key = value) supplies the library range, the state block pointer and the state words
 * the handlers read. Settings: THAWMERE_GX_OMIT (comma-separated names left unhooked), THAWMERE_GX_DUMP_AT=n and
 * THAWMERE_GX_DUMP_COUNT (default 60, at most 1000000) to print both streams from compare point n - 3. The viewport
 * z scale and offset are read once, at the first viewport call. Returns false when a file cannot be read, a layout
 * key is missing or GXInit cannot be hooked. Needs no window.
 */
bool gx_shadow_init(CPUState* cpu, const SymMap* map, const char* verified_map_path, const char* layout_path);

/** Prints the hook, compare and mismatch counts. */
void gx_shadow_report(void);

#ifdef __cplusplus
}
#endif

#endif
