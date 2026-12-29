// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_INTERP_H
#define ALCHEMILLA_INTERP_H

#include "core/cpu.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Executes one PowerPC instruction the recompiled module does not run itself (supervisor, cache and SPR
 * instructions, and code outside the module such as the exception vectors) and sets cpu->pc to the next one.
 */
void interp_instruction(CPUState* cpu, u32 raw, u32 cia);

/** Returns the stored value of a special-purpose register. */
u32 interp_spr_read(CPUState* cpu, u16 spr, u32 cia);

/** Stores a special-purpose register value. */
void interp_spr_write(CPUState* cpu, u16 spr, u32 value, u32 cia);

/** Handles a cache maintenance operation; caches are not modelled. */
void interp_cache_control(CPUState* cpu, u8 operation, u32 ea, u32 cia);

/** Returns the number of instructions that could not be decoded. */
u64 interp_unhandled(void);

/** Saves or loads the special purpose registers kept outside the CPU state. */
void interp_state(StateIo* io);

#ifdef __cplusplus
}
#endif

#endif
