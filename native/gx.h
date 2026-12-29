// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_GX_H
#define ALCHEMILLA_GX_H

#include "core/cpu.h"
#include "hooks.h"
#include "sym_map.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Registers the graphics replacements that stand in for the command processor, which treats every command as
 * consumed once it is written. Draw data is discarded. Draw-sync token callbacks are never raised; only the token
 * value is tracked, for GXReadDrawSync. Nothing is written to guest memory.
 */
void gx_hooks_init(const SymMap* map);

/**
 * What the command decoder offers the synchronisation replacements. frame_bytes gives the command bytes queued for the
 * frame being written (the position of a call in it). The others are set only while the decoder runs on its own thread:
 * flush is called at each GXFlush; wait returns once every command written so far is decoded; token gives the draw sync
 * token the decoder has reached, last_set being the token the game set most recently; send_token puts a draw sync token
 * into the command stream, for replacements whose game code would have written it.
 */
typedef struct GxDecodeOps {
    u32 (*frame_bytes)(void);
    void (*flush)(void);
    void (*wait)(void);
    u32 (*token)(u32 last_set);
    void (*send_token)(u32 token);
} GxDecodeOps;

/** Sets the decoder operations (copied); without them every call counts at offset 0 and nothing waits. */
void gx_hooks_set_decode(const GxDecodeOps* ops);

/**
 * Counts GXFlush and GXGetGPStatus calls in the synchronisation statistics. Only for the mode in which no other handler
 * takes them; the shadow and by-name modes hook GXFlush themselves.
 */
void gx_hooks_count_sync_calls(const SymMap* map);

/** Sets a function called at each GXSetDrawSync before the game's code runs; it may use hooks_after. NULL for none. */
void gx_hooks_on_draw_sync(HookFn fn);

/** Returns the draw sync token the game set most recently. */
u16 gx_hooks_last_draw_sync(void);

/** Closes a frame of the synchronisation statistics; frame_bytes is the command bytes the frame wrote. */
void gx_hooks_frame_end(u32 frame_bytes);

/** Prints how often and where in a frame the game flushes, waits for draw done, sets and reads draw syncs. */
void gx_hooks_report(void);

/** Saves or loads the pending break points and the draw sync token of the runs without the by-name library. */
void gx_state(StateIo* io);

#ifdef __cplusplus
}
#endif

#endif
