// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_TIMERS_H
#define THAWMERE_TIMERS_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TIMERS_NO_DEADLINE 0xFFFFFFFFFFFFFFFFull
#define TIMERS_TIMEBASE_HZ 60750000ull
#define TIMERS_CYCLES_PER_TICK 12ull

/**
 * The timebase of the next retrace or decrementer expiry, TIMERS_NO_DEADLINE when neither is set, or 0 after a held
 * retrace is released until a poll runs with external interrupts enabled; timers_poll waits for it.
 */
extern u64 g_timers_due;

/**
 * Starts a retrace tick of 60000/1001 Hz when VIInit returns. Needs OSWakeupThread and the video library's
 * retrace count, retrace queue and pre- and post-retrace callback slots in the map; without them there is no tick.
 * Also watches __OSUnmaskInterrupts to deliver a retrace held while the video interrupt was masked.
 */
void timers_hooks_init(const SymMap* map);

/**
 * When external interrupts are enabled: signals a due retrace (count, callbacks and waking the retrace queue, run
 * as queued callbacks) and raises the decrementer exception when it has expired. While the OS masks the video
 * interrupt, one retrace is held and signalled at the first poll that finds it unmasked; after the return of
 * __OSUnmaskInterrupts, every poll is due until one runs with external interrupts enabled.
 */
void timers_poll(CPUState* cpu);

/**
 * Sets a periodic tick of period_ticks timebase ticks that queues, as timer callbacks, the guest function first and
 * then the function held in the guest word at slot (either may be 0 and is then skipped). A tick that is not running
 * starts one period from the current timebase; a running tick keeps its next deadline and uses the new period from
 * the tick after it. A period of 0 stops the tick. If the emulation falls behind, at most 8 ticks are queued at once
 * and the rest are counted as dropped.
 */
void timers_audio_set(CPUState* cpu, u64 period_ticks, u32 first, u32 slot);

/**
 * Stops the periodic tick and drops the tick callbacks that are queued but have not run. Every queued callback with
 * the same function is dropped, whoever queued it; the clock's functions are not shared with other timers today. The
 * slot function is tracked for its last four distinct values; callbacks queued under an older value are not dropped.
 */
void timers_audio_stop(CPUState* cpu);

/** Returns the number of ticks queued and the number dropped when the emulation fell behind. */
void timers_audio_counts(u64* queued, u64* dropped);

/** Returns the decrementer value at the current timebase. */
u32 timers_dec_read(CPUState* cpu);

/** Loads the decrementer. */
void timers_dec_write(CPUState* cpu, u32 value);

/** Returns the number of decrementer exceptions raised. */
u64 timers_dec_exceptions(void);

/** Returns the number of retraces signalled. */
u64 timers_retraces(void);

/** Sets a function called at each signalled retrace with its number (the new timers_retraces count), before the
 * retrace callbacks run; NULL removes it. */
void timers_set_retrace_observer(void (*observer)(u64 retrace));

/** Prints the decrementer and retrace state. */
void timers_report(CPUState* cpu);

#ifdef __cplusplus
}
#endif

#endif
