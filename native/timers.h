// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_TIMERS_H
#define THAWMERE_TIMERS_H

#include "core/cpu.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TIMERS_NO_DEADLINE 0xFFFFFFFFFFFFFFFFull
#define TIMERS_TIMEBASE_HZ 60750000ull
#define TIMERS_CYCLES_PER_TICK 12ull

/** The timebase of the next decrementer expiry, or TIMERS_NO_DEADLINE; timers_poll does nothing before it. */
extern u64 g_timers_due;

/** Raises the decrementer exception when it has expired and external interrupts are enabled. */
void timers_poll(CPUState* cpu);

/** Returns the decrementer value at the current timebase. */
u32 timers_dec_read(CPUState* cpu);

/** Loads the decrementer. */
void timers_dec_write(CPUState* cpu, u32 value);

/** Returns the number of decrementer exceptions raised. */
u64 timers_dec_exceptions(void);

/** Prints the decrementer state. */
void timers_report(CPUState* cpu);

#ifdef __cplusplus
}
#endif

#endif
