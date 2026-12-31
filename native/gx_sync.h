// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_GX_SYNC_H
#define ALCHEMILLA_GX_SYNC_H

#include "core/cpu.h"
#include "gx.h"
#include "hooks.h"
#include "sym_map.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Byte offsets of the words of the game's FIFO object, and its size; every value comes from the graphics layout. */
typedef struct {
    u32 object_size;
    u32 base;
    u32 size;
    u32 read;
    u32 write;
    u32 count;
} GxSyncFifoLayout;

/** One native replacement: the SDK function name it replaces and its handler, which never lets the original run. */
typedef struct {
    const char* name;
    HookFilterFn fn;
} GxSyncHook;

/**
 * Prepares the native synchronisation and FIFO functions of the by-name mode, which stand for a command processor
 * that consumes every command when it is written (Aurora decodes the bytes at the present or on its decode thread).
 * Resolves the break point, draw-sync and draw-done callback slots through the map. Returns false, after reporting the
 * missing names, when one is absent, or when the FIFO layout is unusable.
 */
bool gx_sync_init(const SymMap* map, const GxSyncFifoLayout* fifo);

/**
 * Returns the replacements and their number. GXSetCPUFifo records a copy of the FIFO object (a null object detaches
 * the CPU FIFO); GXSetGPFifo does nothing. GXSaveCPUFifo writes the recorded copy back with the read and write
 * pointers both at the write position the pipe bytes since GXSetCPUFifo give (in whole 32-byte bursts counted from the
 * attach, so an attach in the middle of a burst is one burst off; wrapping at the FIFO size; the rest of the object,
 * its wrap flag included, as recorded) and a count of 0, and returns 1, or returns 0 while no CPU FIFO is attached.
 * GXGetGPStatus reports not over the high mark, under the low mark, read idle, command idle and no break point.
 * GXEnableBreakPt queues the registered break point callback (the break point counts as reached once the decoder
 * has caught up); GXDisableBreakPt drops the queued ones that have not run. GXAbortFrame drops them too and puts the
 * CPU FIFO's write position back at its base; it does not clear the guest dirty word or send padding (nothing is
 * pending). GXSetDrawSync records the token (with the decoder on its own thread also sending it into the command
 * stream; inside a by-name draw it is held until the next hand-over) and queues the draw-sync callback with it;
 * GXReadDrawSync returns the last token, or with the decoder on its own thread the token the decoder has reached.
 * GXDrawDone queues the draw-done callback when one is set, writes no guest memory and returns. With the decoder on its
 * own thread, GXEnableBreakPt and GXDrawDone first wait for it (see gx_sync_set_decode). GXSetDrawSync, GXDrawDone and
 * GXAbortFrame first run the check set with gx_sync_set_check. The status word the SDK keeps for GXGetGPStatus is not
 * stored. No hardware register is read or written.
 */
const GxSyncHook* gx_sync_hooks(u32* count);

/**
 * Sets a function called with the CPU and the function name at each GXSetDrawSync, GXDrawDone and GXAbortFrame, before
 * anything else; NULL for none.
 */
void gx_sync_set_check(void (*check)(CPUState* cpu, const char* name));

/**
 * Sets the decoder operations (copied): wait is called at GXEnableBreakPt and GXDrawDone, send_token at GXSetDrawSync,
 * token at GXReadDrawSync and flush by gx_sync_flush. Unset operations do nothing; GXReadDrawSync then returns the last
 * token set.
 */
void gx_sync_set_decode(const GxDecodeOps* ops);

/** Hands the commands written so far to the decoder when it has its own thread (the by-name GXFlush calls it). */
void gx_sync_flush(void);

/** Prints the calls handled per replacement. */
void gx_sync_report(void);

/** Saves or loads the pending break points, the draw sync token and the recorded CPU FIFO object. */
void gx_sync_state(StateIo* io);

#ifdef __cplusplus
}
#endif

#endif
