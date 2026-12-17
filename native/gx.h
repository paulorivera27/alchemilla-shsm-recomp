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

/** Source of the command bytes queued for the frame being written, used to place each synchronisation call in it. */
typedef u32 (*GxFrameBytesFn)(void);

/** Sets the frame byte source; without one every call counts at offset 0. */
void gx_hooks_set_frame_bytes(GxFrameBytesFn fn);

/**
 * Counts GXFlush calls in the synchronisation statistics. Only for the mode in which no other handler takes GXFlush;
 * the shadow and by-name modes hook it themselves.
 */
void gx_hooks_count_flushes(const SymMap* map);

/** Closes a frame of the synchronisation statistics; frame_bytes is the command bytes the frame wrote. */
void gx_hooks_frame_end(u32 frame_bytes);

/** Prints how often and where in a frame the game flushes, waits for draw done, sets and reads draw syncs. */
void gx_hooks_report(void);

#ifdef __cplusplus
}
#endif

#endif
