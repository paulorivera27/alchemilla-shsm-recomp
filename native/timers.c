// SPDX-License-Identifier: GPL-3.0-or-later
#include "timers.h"

#include "events.h"
#include "hooks.h"
#include "state_io.h"

#include <inttypes.h>
#include <stdio.h>

#define CYCLES_LEFT_TICKS_MAX 0x100000000ull
#define DEC_SIGN 0x80000000u
#define DEC_EXCEPTION_FLAG 0x00000040u
#define DEC_VECTOR 0x00900u

#define RETRACE_NUMERATOR 1001ull
#define RETRACE_DENOMINATOR 60000ull
#define RETRACE_TICKS_PER_TWO (TIMERS_TIMEBASE_HZ * 2ull * RETRACE_NUMERATOR / RETRACE_DENOMINATOR)

#define LOMEM_PREV_INTERRUPT_MASK 0x800000C4u
#define LOMEM_CURRENT_INTERRUPT_MASK 0x800000C8u
#define VI_INTERRUPT 24u

_Static_assert(TIMERS_TIMEBASE_HZ * 2ull * RETRACE_NUMERATOR % RETRACE_DENOMINATOR == 0,
               "two retrace periods are a whole number of timebase ticks");

typedef enum RetraceState {
    RETRACE_UNMAPPED,
    RETRACE_UNHOOKED,
    RETRACE_WAITING,
    RETRACE_UNWATCHED,
    RETRACE_RUNNING,
} RetraceState;

static u32 g_dec_value;
static u64 g_dec_loaded_at;
static bool g_dec_armed;
static u64 g_dec_exceptions;

static u32 g_wakeup_thread;
static u32 g_retrace_count;
static u32 g_retrace_queue;
static u32 g_pre_callback;
static u32 g_post_callback;
static bool g_retrace_mapped;
static RetraceState g_retrace_state;
static u64 g_retrace_start;
static u64 g_next_slot;
static u64 g_next_retrace;
static u64 g_retraces;
static void (*g_retrace_observer)(u64 retrace);
static u64 g_retraces_held;
static bool g_retrace_held;
static bool g_retrace_released;
static bool g_native_source;
static TimersRetraceWorkFn g_native_work;
static TimersRetraceCountFn g_native_count;

static bool g_tick_running;
static u64 g_tick_next;
static u64 g_tick_period;
static TimersTickFn g_tick_fn;
static u64 g_tick_handled;
static u64 g_tick_skipped;

static bool g_clock_running;
static u64 g_clock_next;
static u64 g_clock_period;
static TimersTickFn g_clock_fn;
static u64 g_clock_handled;
static u64 g_clock_skipped;
static void (*g_input_observer)(u64 retrace);

u64 g_timers_due = TIMERS_NO_DEADLINE;

/**
 * Sets g_timers_due to the earliest of the next retrace, the decrementer expiry, the native tick and the second native
 * clock, or to 0 after a release.
 */
static void refresh_due(void) {
    if (g_retrace_released) {
        g_timers_due = 0;
        return;
    }
    u64 next = g_retrace_state == RETRACE_RUNNING ? g_next_retrace : TIMERS_NO_DEADLINE;
    if (g_dec_armed) {
        const u64 dec = g_dec_loaded_at + (u64)g_dec_value + 1u;
        if (dec < next)
            next = dec;
    }
    if (g_tick_running && g_tick_next < next)
        next = g_tick_next;
    if (g_clock_running && g_clock_next < next)
        next = g_clock_next;
    g_timers_due = next;
}

/** Refreshes g_timers_due after a timer was set; an earlier deadline ends the module's direct calls. */
static void refresh_due_during_run(CPUState* cpu) {
    const u64 before = g_timers_due;
    refresh_due();
    if (g_timers_due < before)
        cpu->cycle_budget = 0;
}

s64 timers_cycles_left(const CPUState* cpu, u64 cycles_uncharged) {
    if (cpu->timebase >= g_timers_due)
        return 0;
    const u64 ticks = g_timers_due - cpu->timebase;
    return (s64)((ticks < CYCLES_LEFT_TICKS_MAX ? ticks : CYCLES_LEFT_TICKS_MAX) * TIMERS_CYCLES_PER_TICK -
                 cycles_uncharged);
}

/** Returns the timebase of retrace slot n, counted in whole retrace periods from the start of the tick. */
static u64 retrace_time(u64 n) {
    return g_retrace_start + n * RETRACE_TICKS_PER_TWO / 2u;
}

/** Starts the retrace tick at the current timebase unless it runs. */
static void start_retrace_tick(CPUState* cpu) {
    if (g_retrace_state == RETRACE_RUNNING)
        return;
    g_retrace_state = RETRACE_RUNNING;
    g_retrace_start = cpu->timebase;
    g_next_slot = 1;
    g_next_retrace = retrace_time(1);
    refresh_due_during_run(cpu);
}

/** Starts the retrace tick once VIInit has returned. */
static void vi_init_done(CPUState* cpu, void* context) {
    (void)context;
    start_retrace_tick(cpu);
}

/** Lets VIInit run and arranges for the tick to start when it returns. */
static bool vi_init(CPUState* cpu) {
    if (g_retrace_state == RETRACE_RUNNING || hooks_return_pending(&g_retrace_state))
        return false;
    if (!hooks_after(cpu, vi_init_done, &g_retrace_state)) {
        g_retrace_state = RETRACE_UNWATCHED;
        fprintf(stderr, "[timers] cannot watch the VIInit return; the retrace tick stays off\n");
    }
    return false;
}

/** Makes a retrace held while the video interrupt was masked due at once when __OSUnmaskInterrupts returns. */
static void unmask_done(CPUState* cpu, void* context) {
    (void)context;
    if (!g_retrace_held)
        return;
    g_retrace_released = true;
    refresh_due_during_run(cpu);
}

/** Lets __OSUnmaskInterrupts run and watches its return while a retrace is held. */
static bool unmask_interrupts(CPUState* cpu) {
    if (g_retrace_held && !hooks_return_pending(&g_retrace_held))
        hooks_after(cpu, unmask_done, &g_retrace_held);
    return false;
}

void timers_hooks_init(const SymMap* map) {
    g_tick_running = false;
    g_tick_fn = NULL;
    g_tick_handled = 0;
    g_tick_skipped = 0;
    g_clock_running = false;
    g_clock_fn = NULL;
    g_clock_handled = 0;
    g_clock_skipped = 0;
    g_input_observer = NULL;
    g_native_source = false;
    g_native_work = NULL;
    g_native_count = NULL;
    g_wakeup_thread = sym_map_address_of(map, "OSWakeupThread");
    g_retrace_count = sym_map_address_of(map, "vi_retrace_count");
    g_retrace_queue = sym_map_address_of(map, "vi_retrace_queue");
    g_pre_callback = sym_map_address_of(map, "vi_pre_retrace_callback");
    g_post_callback = sym_map_address_of(map, "vi_post_retrace_callback");
    g_retrace_state = RETRACE_UNMAPPED;
    refresh_due();
    g_retrace_mapped = g_wakeup_thread && g_retrace_count && g_retrace_queue && g_pre_callback && g_post_callback;
}

bool timers_watch_vi_init(const SymMap* map) {
    if (!g_retrace_mapped) {
        fprintf(stderr, "[timers] retrace state not in the map; no retrace tick\n");
        return false;
    }
    if (!sym_map_address_of(map, "VIInit"))
        return false;
    g_retrace_state = hooks_filter(map, "VIInit", vi_init) ? RETRACE_WAITING : RETRACE_UNHOOKED;
    if (!hooks_filter(map, "__OSUnmaskInterrupts", unmask_interrupts))
        fprintf(stderr, "[timers] __OSUnmaskInterrupts not hooked; a held retrace waits for the next timer poll\n");
    return g_retrace_state == RETRACE_WAITING;
}

bool timers_native_setup(const SymMap* map, TimersRetraceWorkFn work, TimersRetraceCountFn count) {
    if (!work || !count || !hooks_filter(map, "__OSUnmaskInterrupts", unmask_interrupts))
        return false;
    g_native_source = true;
    g_native_work = work;
    g_native_count = count;
    g_retrace_state = RETRACE_WAITING;
    refresh_due();
    return true;
}

void timers_native_start(CPUState* cpu) {
    if (g_native_source)
        start_retrace_tick(cpu);
}

bool timers_retrace_phase(u64 timebase, u64* periods, u64* into, u64* length) {
    if (g_retrace_state != RETRACE_RUNNING || timebase < g_retrace_start)
        return false;
    const u64 n = ((timebase - g_retrace_start) * 2u + 1u) / RETRACE_TICKS_PER_TWO;
    *periods = n;
    *into = timebase - retrace_time(n);
    *length = retrace_time(n + 1u) - retrace_time(n);
    return true;
}

void timers_tick_start(CPUState* cpu, u64 period_ticks, TimersTickFn fn) {
    if (g_tick_running || !period_ticks || !fn)
        return;
    g_tick_running = true;
    g_tick_fn = fn;
    g_tick_period = period_ticks;
    g_tick_next = cpu->timebase + period_ticks;
    refresh_due_during_run(cpu);
}

void timers_tick_stop(void) {
    g_tick_running = false;
    refresh_due();
}

bool timers_tick_phase(u64* next, u64* period) {
    if (!g_tick_running)
        return false;
    *next = g_tick_next;
    *period = g_tick_period;
    return true;
}

void timers_tick_counts(u64* handled, u64* skipped) {
    *handled = g_tick_handled;
    *skipped = g_tick_skipped;
}

/** Handles the one due period of the native tick, after skipping those beyond the bound of periods behind. */
static void signal_tick(CPUState* cpu) {
    const u64 behind = (cpu->timebase - g_tick_next) / g_tick_period;
    if (behind >= TIMERS_TICK_BEHIND_MAX) {
        const u64 skip = behind - (TIMERS_TICK_BEHIND_MAX - 1u);
        g_tick_skipped += skip;
        g_tick_next += skip * g_tick_period;
    }
    g_tick_handled++;
    const u64 period = g_tick_fn(cpu);
    if (!g_tick_running)
        return;
    if (!period) {
        g_tick_running = false;
        return;
    }
    g_tick_period = period;
    g_tick_next += period;
}

void timers_clock_start(CPUState* cpu, u64 period_ticks, TimersTickFn fn) {
    if (g_clock_running || !period_ticks || !fn)
        return;
    g_clock_running = true;
    g_clock_fn = fn;
    g_clock_period = period_ticks;
    g_clock_next = cpu->timebase + period_ticks;
    refresh_due_during_run(cpu);
}

void timers_clock_stop(void) {
    g_clock_running = false;
    refresh_due();
}

/** Handles the one due period of the second clock and counts it; periods more than the bound behind are skipped. */
static void signal_clock(CPUState* cpu) {
    const u64 behind = (cpu->timebase - g_clock_next) / g_clock_period;
    if (behind >= TIMERS_TICK_BEHIND_MAX) {
        const u64 skip = behind - (TIMERS_TICK_BEHIND_MAX - 1u);
        g_clock_next += skip * g_clock_period;
        g_clock_skipped += skip;
    }
    g_clock_handled++;
    const u64 period = g_clock_fn(cpu);
    if (!g_clock_running)
        return;
    if (!period) {
        g_clock_running = false;
        return;
    }
    g_clock_period = period;
    g_clock_next += period;
}

void timers_clock_counts(u64* handled, u64* skipped) {
    *handled = g_clock_handled;
    *skipped = g_clock_skipped;
}

void timers_set_input_observer(void (*observer)(u64 retrace)) {
    g_input_observer = observer;
}

u32 timers_dec_read(CPUState* cpu) {
    return g_dec_value - (u32)(cpu->timebase - g_dec_loaded_at);
}

void timers_dec_write(CPUState* cpu, u32 value) {
    g_dec_value = value;
    g_dec_loaded_at = cpu->timebase;
    g_dec_armed = !(value & DEC_SIGN);
    refresh_due_during_run(cpu);
}

/** Returns true when either OS interrupt mask in low memory masks the video interrupt. */
static bool vi_interrupt_masked(CPUState* cpu) {
    const u32 masked = mem_read32(cpu, LOMEM_PREV_INTERRUPT_MASK) | mem_read32(cpu, LOMEM_CURRENT_INTERRUPT_MASK);
    return (masked & (0x80000000u >> VI_INTERRUPT)) != 0;
}

/**
 * Does what the video library's retrace interrupt does for the threads and callbacks of the game: counts the
 * retrace, runs the pre- and post-retrace callbacks with the new count and wakes the threads waiting for a retrace.
 * With a native source, the native retrace work does all of that instead of the guest's slots.
 */
static void signal_retrace(CPUState* cpu) {
    if (g_native_source) {
        g_native_work(cpu);
    } else {
        const u32 count = mem_read32(cpu, g_retrace_count) + 1u;
        mem_write32(cpu, g_retrace_count, count);
        events_post_timer(mem_read32(cpu, g_pre_callback), &count, 1);
        events_post_timer(mem_read32(cpu, g_post_callback), &count, 1);
        events_post_timer(g_wakeup_thread, &g_retrace_queue, 1);
    }
    g_retraces++;
    if (g_input_observer)
        g_input_observer(g_retraces);
    if (g_retrace_observer)
        g_retrace_observer(g_retraces);
}

/** Moves the next retrace to the first slot after the current timebase; the slots stay on a fixed grid. */
static void schedule_next_retrace(CPUState* cpu) {
    while (g_next_retrace <= cpu->timebase)
        g_next_retrace = retrace_time(++g_next_slot);
}

void timers_poll(CPUState* cpu) {
    if (cpu->timebase < g_timers_due || !(cpu->msr & PPC_MSR_EE))
        return;
    g_retrace_released = false;
    if (g_retrace_state == RETRACE_RUNNING) {
        const bool due = cpu->timebase >= g_next_retrace;
        if (due || g_retrace_held) {
            if (vi_interrupt_masked(cpu)) {
                if (due && !g_retrace_held)
                    g_retraces_held++;
                g_retrace_held = true;
            } else {
                g_retrace_held = false;
                signal_retrace(cpu);
            }
        }
        if (due)
            schedule_next_retrace(cpu);
    }
    if (g_tick_running && cpu->timebase >= g_tick_next)
        signal_tick(cpu);
    if (g_clock_running && cpu->timebase >= g_clock_next)
        signal_clock(cpu);
    if (g_dec_armed && cpu->timebase - g_dec_loaded_at > (u64)g_dec_value) {
        g_dec_armed = false;
        g_dec_exceptions++;
        ppc_take_exception(cpu, DEC_EXCEPTION_FLAG, DEC_VECTOR, cpu->pc, 0);
    }
    refresh_due();
}

u64 timers_dec_exceptions(void) {
    return g_dec_exceptions;
}

void timers_set_retrace_observer(void (*observer)(u64 retrace)) {
    g_retrace_observer = observer;
}

bool timers_retrace_running(void) {
    return g_retrace_state == RETRACE_RUNNING;
}

u64 timers_retraces(void) {
    return g_retraces;
}

void timers_report(CPUState* cpu) {
    printf("decrementer   : %s, loaded %08x at tb %" PRIu64 ", now tb %" PRIu64 ", %" PRIu64 " exceptions\n",
           g_dec_armed ? "armed" : "idle", g_dec_value, g_dec_loaded_at, cpu->timebase, g_dec_exceptions);
    switch (g_retrace_state) {
    case RETRACE_UNMAPPED:
        printf("retraces      : off (retrace state or VIInit not in the map)\n");
        break;
    case RETRACE_UNHOOKED:
        printf("retraces      : off (VIInit could not be hooked)\n");
        break;
    case RETRACE_WAITING:
        if (g_native_source)
            printf("retraces      : off (VIInit has not been called)\n");
        else
            printf("retraces      : off (VIInit has not returned)\n");
        break;
    case RETRACE_UNWATCHED:
        printf("retraces      : off (the VIInit return could not be watched)\n");
        break;
    case RETRACE_RUNNING:
        printf("retraces      : %" PRIu64 " signalled, %" PRIu64 " held while masked%s (%s count %u)\n", g_retraces,
               g_retraces_held, g_retrace_held ? ", one pending" : "", g_native_source ? "native" : "guest",
               g_native_source ? g_native_count() : mem_read32(cpu, g_retrace_count));
        break;
    }
}

void timers_state(StateIo* io) {
    state_begin(io, "timers", 1);
    STATE_VALUE(io, g_dec_value);
    STATE_VALUE(io, g_dec_loaded_at);
    STATE_VALUE(io, g_dec_armed);
    STATE_VALUE(io, g_dec_exceptions);
    u32 retrace_state = g_retrace_state;
    STATE_VALUE(io, retrace_state);
    if (state_loading(io) && (retrace_state != RETRACE_RUNNING || g_retrace_state != RETRACE_RUNNING))
        state_fail(io);
    STATE_VALUE(io, g_retrace_start);
    STATE_VALUE(io, g_next_slot);
    STATE_VALUE(io, g_next_retrace);
    STATE_VALUE(io, g_retraces);
    STATE_VALUE(io, g_retraces_held);
    STATE_VALUE(io, g_retrace_held);
    STATE_VALUE(io, g_retrace_released);
    STATE_VALUE(io, g_tick_running);
    STATE_VALUE(io, g_tick_next);
    STATE_VALUE(io, g_tick_period);
    STATE_VALUE(io, g_tick_handled);
    STATE_VALUE(io, g_tick_skipped);
    STATE_VALUE(io, g_clock_running);
    STATE_VALUE(io, g_clock_next);
    STATE_VALUE(io, g_clock_period);
    STATE_VALUE(io, g_clock_handled);
    STATE_VALUE(io, g_clock_skipped);
    if (state_loading(io) &&
        ((g_tick_running && (!g_tick_fn || !g_tick_period)) || (g_clock_running && (!g_clock_fn || !g_clock_period))))
        state_fail(io);
    state_end(io);
    if (state_loading(io))
        refresh_due();
}
