// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_GX_H
#define THAWMERE_GX_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Registers the graphics replacements that stand in for the command processor, which treats every command as
 * consumed once it is written. Draw data is discarded. Draw-sync token callbacks are never raised; only the token
 * value is tracked, for GXReadDrawSync. bp_sent_not is the offset in the game's graphics state of the pending-register
 * halfword that GXDrawDone clears, or negative when unknown, which leaves the halfword alone.
 */
void gx_hooks_init(const SymMap* map, s32 bp_sent_not);

#ifdef __cplusplus
}
#endif

#endif
