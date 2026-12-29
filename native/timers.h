// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_TIMERS_H
#define ALCHEMILLA_TIMERS_H

#include "core/cpu.h"
#include "sym_map.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TIMERS_NO_DEADLINE 0xFFFFFFFFFFFFFFFFull
#define TIMERS_TIMEBASE_HZ 60750000ull
#define TIMERS_CYCLES_PER_TICK 12ull
#define TIMERS_TICK_BEHIND_MAX 8ull

/**
 * The timebase of the next retrace or decrementer expiry, TIMERS_NO_DEADLINE when neither is set, or 0 after a held
 * retrace is released until a poll runs with external interrupts enabled; timers_poll waits for it.
 */
extern u64 g_timers_due;

/**
 * Returns the CPU cycles from now to g_timers_due, bounded when no deadline is near, or 0 when it is reached.
 * cycles_uncharged is the part of a timebase tick already run, less than TIMERS_CYCLES_PER_TICK.
 */
s64 timers_cycles_left(const CPUState* cpu, u64 cycles_uncharged);

/**
 * Resets the native tick and resolves what a retrace tick needs from the map: OSWakeupThread and the video library's
 * retrace count, retrace queue and pre- and post-retrace callback slots. Hooks and prints nothing.
 */
void timers_hooks_init(const SymMap* map);

/** Does the work of one signalled retrace of a native source: count, flush, callbacks and waking the waiting threads.
 */
typedef void (*TimersRetraceWorkFn)(CPUState* cpu);

/** Returns the retrace count a native source keeps, for the report. */
typedef u32 (*TimersRetraceCountFn)(void);

/**
 * Hooks VIInit so that a retrace tick of 60000/1001 Hz starts when it returns, and __OSUnmaskInterrupts to deliver a
 * retrace held while the video interrupt was masked. Call after timers_hooks_init, once. Returns false, with no tick,
 * when the retrace state or VIInit is not in the map or VIInit cannot be hooked; a missing retrace state is reported.
 */
bool timers_watch_vi_init(const SymMap* map);

/**
 * Makes the retrace tick a native source instead of the guest-slot one: at each signalled retrace work runs where the
 * guest slots' work would, and the report prints count's value as the native count. Hooks __OSUnmaskInterrupts to
 * deliver a retrace held while the video interrupt was masked, as timers_watch_vi_init does. The tick stays off until
 * timers_native_start. Call after timers_hooks_init, once, instead of timers_watch_vi_init, and before the run starts.
 * Returns false and changes nothing when work or count is NULL or __OSUnmaskInterrupts cannot be hooked.
 */
bool timers_native_setup(const SymMap* map, TimersRetraceWorkFn work, TimersRetraceCountFn count);

/** Starts the retrace tick of a native source at the current timebase; does nothing when it runs or is not set up. */
void timers_native_start(CPUState* cpu);

/**
 * For a running retrace tick, fills the number of whole retrace periods between its start and timebase, the ticks of
 * the current period already gone and that period's length, and returns true; otherwise leaves them and returns false.
 */
bool timers_retrace_phase(u64 timebase, u64* periods, u64* into, u64* length);

/**
 * When external interrupts are enabled: signals a due retrace (count, callbacks and waking the retrace queue, run
 * as queued callbacks) and raises the decrementer exception when it has expired. While the OS masks the video
 * interrupt, one retrace is held and signalled at the first poll that finds it unmasked; after the return of
 * __OSUnmaskInterrupts, every poll is due until one runs with external interrupts enabled.
 */
void timers_poll(CPUState* cpu);

/** Called at a due period of the native tick; returns the length of the next period in timebase ticks, 0 to stop. */
typedef u64 (*TimersTickFn)(CPUState* cpu);

/**
 * Starts a native periodic tick whose first period of period_ticks timebase ticks begins now; every later period has
 * the length the previous call of fn returned. One period is handled per poll, so the work of fn and the callbacks it
 * queues run before the next due period is handled. When the emulation is more than TIMERS_TICK_BEHIND_MAX periods
 * behind, the oldest are skipped and counted. Does nothing when the tick is running or period_ticks is 0.
 */
void timers_tick_start(CPUState* cpu, u64 period_ticks, TimersTickFn fn);

/** Stops the native tick. */
void timers_tick_stop(void);

/** Returns true while the native tick runs, with the timebase of its next deadline and the current period length. */
bool timers_tick_phase(u64* next, u64* period);

/** Returns the number of native tick periods handled and skipped. */
void timers_tick_counts(u64* handled, u64* skipped);

/**
 * Starts a second native periodic clock, independent of the tick, with the same rules: the first period of
 * period_ticks begins now, each later one has the length fn returned (0 stops it), one period is handled per poll and
 * periods more than TIMERS_TICK_BEHIND_MAX behind are skipped. Does nothing when it runs, when period_ticks is 0 or
 * when fn is NULL.
 */
void timers_clock_start(CPUState* cpu, u64 period_ticks, TimersTickFn fn);

/** Stops the second native clock. */
void timers_clock_stop(void);

/** Returns the number of second-clock periods handled and skipped since timers_hooks_init. */
void timers_clock_counts(u64* handled, u64* skipped);

/**
 * Sets a function called at each signalled retrace with its number, before the retrace observer and the retrace
 * callbacks; for the controller library. NULL removes it.
 */
void timers_set_input_observer(void (*observer)(u64 retrace));

/** Returns the decrementer value at the current timebase. */
u32 timers_dec_read(CPUState* cpu);

/** Loads the decrementer. */
void timers_dec_write(CPUState* cpu, u32 value);

/** Returns the number of decrementer exceptions raised. */
u64 timers_dec_exceptions(void);

/** Returns whether the retrace tick runs. */
bool timers_retrace_running(void);

/** Returns the number of retraces signalled. */
u64 timers_retraces(void);

/** Sets a function called at each signalled retrace with its number (the new timers_retraces count), before the
 * retrace callbacks run; NULL removes it. */
void timers_set_retrace_observer(void (*observer)(u64 retrace));

/** Prints the decrementer and retrace state. */
void timers_report(CPUState* cpu);

/**
 * Saves or loads the decrementer, the retrace grid with the retrace count, the native tick and the second clock. A load
 * fails while the retrace tick, or a tick or clock the state has running, was never started in this process.
 */
void timers_state(StateIo* io);

#ifdef __cplusplus
}
#endif

#endif
