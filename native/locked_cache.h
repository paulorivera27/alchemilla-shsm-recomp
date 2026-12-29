// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_LOCKED_CACHE_H
#define ALCHEMILLA_LOCKED_CACHE_H

#include "core/cpu.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Reads the locked cache at ea into out. Returns false for an address outside the locked cache. */
bool locked_cache_read(u32 ea, u8 size, u64* out);

/** Writes value to the locked cache at ea. Returns false for an address outside the locked cache. */
bool locked_cache_write(u32 ea, u64 value, u8 size);

/** Handles a write to the locked cache DMA registers, running the transfer when the trigger bit is set. */
bool locked_cache_spr_write(CPUState* cpu, u16 spr, u32 value);

/** Stores the value of a locked cache DMA register into out. Returns false for other registers. */
bool locked_cache_spr_read(u16 spr, u32* out);

/** Called before a DMA from the locked cache writes guest memory, so a consumer of that memory can finish with it
 * first. */
typedef void (*LockedCacheBarrierFn)(void);

/** Sets the write barrier; NULL removes it. */
void locked_cache_set_write_barrier(LockedCacheBarrierFn fn);

/** Saves or loads the locked cache and its DMA registers. */
void locked_cache_state(StateIo* io);

#ifdef __cplusplus
}
#endif

#endif
