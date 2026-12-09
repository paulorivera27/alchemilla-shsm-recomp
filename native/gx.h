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
 * value is tracked, for GXReadDrawSync.
 */
void gx_hooks_init(const SymMap* map);

/** Sets a function called with the CPU at each GXSetDrawSync entry, before the game's function runs; NULL for none. */
void gx_set_draw_sync_check(void (*check)(CPUState* cpu));

#ifdef __cplusplus
}
#endif

#endif
