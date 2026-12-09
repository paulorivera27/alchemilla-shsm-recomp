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
 * key is missing or wrong (the optional by-name keys included) or GXInit cannot be hooked. Needs no window.
 */
bool gx_shadow_init(CPUState* cpu, const SymMap* map, const char* verified_map_path, const char* layout_path);

/**
 * Returns whether THAWMERE_GX_BYNAME asks for the by-name mode: 1 on; unset, empty or 0 off; any other value is
 * reported and off.
 */
bool gx_byname_requested(void);

/**
 * Starts the by-name mode next to the Aurora window: each function in the layout's byname_replace list (and in the
 * verified map at the symbol map's address) is replaced by the matching Aurora graphics API call, whose bytes join the
 * game's pipe bytes in Aurora's command buffer in program order; the game's function does not run, and the halfword it
 * would store in the state block is stored instead. GXInit, GXBegin, GXCopyDisp, GXSetZTexture and the handlers with no
 * Aurora counterpart are never replaced. Returns false when a file cannot be read or a layout key is wrong.
 */
bool gx_byname_init(CPUState* cpu, const SymMap* map, const char* verified_map_path, const char* layout_path);

/**
 * Prints the hook, compare and mismatch counts, or in by-name mode the calls replaced per name. With
 * THAWMERE_GX_BYNAME=1 the shadow mode becomes the by-name check: the replaced names pass their calls to Aurora's API
 * while the game's function still runs, its pipe bytes reach only the game's stream, and every other pipe byte reaches
 * both. Aurora's GXInit runs in neither by-name mode, so the Aurora stream matches the by-name mode's as long as the
 * replaced Aurora functions read no Aurora state that the game's skipped calls would have set.
 */
void gx_shadow_report(void);

#ifdef __cplusplus
}
#endif

#endif
