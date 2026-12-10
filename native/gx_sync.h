// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_GX_SYNC_H
#define THAWMERE_GX_SYNC_H

#include "core/cpu.h"
#include "hooks.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Byte offsets of the words of the game's FIFO object, and its size; every value comes from the private layout. */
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
 * that consumes every command when it is written (Aurora decodes the bytes at once). Resolves the break point,
 * draw-sync and draw-done callback slots and the draw-done flag through the map. Returns false, after reporting the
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
 * GXEnableBreakPt queues the registered break point callback (the break point counts as reached at once);
 * GXDisableBreakPt drops the queued ones that have not run. GXAbortFrame drops them too and puts the CPU FIFO's write
 * position back at its base; it does not clear the guest dirty word or send padding (nothing is pending). GXSetDrawSync
 * records the token and queues the draw-sync callback with it; GXReadDrawSync returns the last token. GXDrawDone sets
 * the draw-done flag, queues the draw-done callback and returns at once. GXSetDrawSync, GXDrawDone and GXAbortFrame
 * first run the check set with gx_sync_set_check. The status word the SDK keeps for GXGetGPStatus is not stored. No
 * hardware register is read or written.
 */
const GxSyncHook* gx_sync_hooks(u32* count);

/**
 * Sets a function called with the CPU and the function name at each GXSetDrawSync, GXDrawDone and GXAbortFrame, before
 * anything else; NULL for none.
 */
void gx_sync_set_check(void (*check)(CPUState* cpu, const char* name));

/** Prints the calls handled per replacement. */
void gx_sync_report(void);

#ifdef __cplusplus
}
#endif

#endif
