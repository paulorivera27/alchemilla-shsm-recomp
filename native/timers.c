// SPDX-License-Identifier: GPL-3.0-or-later
#include "timers.h"

#include "events.h"
#include "hooks.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define DEC_SIGN 0x80000000u
#define DEC_EXCEPTION_FLAG 0x00000040u
#define DEC_VECTOR 0x00900u

#define RETRACE_NUMERATOR 1001ull
#define RETRACE_DENOMINATOR 60000ull
#define RETRACE_TICKS_PER_TWO (TIMERS_TIMEBASE_HZ * 2ull * RETRACE_NUMERATOR / RETRACE_DENOMINATOR)

#define LOMEM_PREV_INTERRUPT_MASK 0x800000C4u
#define LOMEM_CURRENT_INTERRUPT_MASK 0x800000C8u
#define VI_INTERRUPT 24u

#define AUDIO_BURST_MAX 8u
#define AUDIO_POSTED_MAX 4u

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

static bool g_audio_running;
static u64 g_audio_period;
static u64 g_audio_next;
static u32 g_audio_first;
static u32 g_audio_slot;
static u32 g_audio_posted[AUDIO_POSTED_MAX];
static u32 g_audio_posted_count;
static u64 g_audio_queued;
static u64 g_audio_dropped;

static bool g_tick_running;
static u64 g_tick_next;
static u64 g_tick_period;
static TimersTickFn g_tick_fn;
static u64 g_tick_handled;
static u64 g_tick_skipped;

u64 g_timers_due = TIMERS_NO_DEADLINE;

/** Sets g_timers_due to the earliest of the next retrace, the decrementer expiry and the audio tick, or to 0 after a
 * release. */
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
    if (g_audio_running && g_audio_next < next)
        next = g_audio_next;
    if (g_tick_running && g_tick_next < next)
        next = g_tick_next;
    g_timers_due = next;
}

/** Returns the timebase of retrace slot n, counted in whole retrace periods from the start of the tick. */
static u64 retrace_time(u64 n) {
    return g_retrace_start + n * RETRACE_TICKS_PER_TWO / 2u;
}

/** Starts the retrace tick once VIInit has returned. */
static void vi_init_done(CPUState* cpu, void* context) {
    (void)context;
    if (g_retrace_state == RETRACE_RUNNING)
        return;
    g_retrace_state = RETRACE_RUNNING;
    g_retrace_start = cpu->timebase;
    g_next_slot = 1;
    g_next_retrace = retrace_time(1);
    refresh_due();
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
    (void)cpu;
    (void)context;
    if (!g_retrace_held)
        return;
    g_retrace_released = true;
    refresh_due();
}

/** Lets __OSUnmaskInterrupts run and watches its return while a retrace is held. */
static bool unmask_interrupts(CPUState* cpu) {
    if (g_retrace_held && !hooks_return_pending(&g_retrace_held))
        hooks_after(cpu, unmask_done, &g_retrace_held);
    return false;
}

void timers_hooks_init(const SymMap* map) {
    g_audio_running = false;
    g_audio_first = 0;
    g_audio_slot = 0;
    g_audio_posted_count = 0;
    g_audio_queued = 0;
    g_audio_dropped = 0;
    g_tick_running = false;
    g_tick_fn = NULL;
    g_tick_handled = 0;
    g_tick_skipped = 0;
    g_wakeup_thread = sym_map_address_of(map, "OSWakeupThread");
    g_retrace_count = sym_map_address_of(map, "vi_retrace_count");
    g_retrace_queue = sym_map_address_of(map, "vi_retrace_queue");
    g_pre_callback = sym_map_address_of(map, "vi_pre_retrace_callback");
    g_post_callback = sym_map_address_of(map, "vi_post_retrace_callback");
    g_retrace_state = RETRACE_UNMAPPED;
    refresh_due();
    g_retrace_mapped = g_wakeup_thread && g_retrace_count && g_retrace_queue && g_pre_callback && g_post_callback;
    if (!g_retrace_mapped)
        fprintf(stderr, "[timers] retrace state not in the map; no retrace tick\n");
}

bool timers_watch_vi_init(const SymMap* map) {
    if (!g_retrace_mapped || !sym_map_address_of(map, "VIInit"))
        return false;
    g_retrace_state = hooks_filter(map, "VIInit", vi_init) ? RETRACE_WAITING : RETRACE_UNHOOKED;
    if (!hooks_filter(map, "__OSUnmaskInterrupts", unmask_interrupts))
        fprintf(stderr, "[timers] __OSUnmaskInterrupts not hooked; a held retrace waits for the next timer poll\n");
    return g_retrace_state == RETRACE_WAITING;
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

void timers_audio_set(CPUState* cpu, u64 period_ticks, u32 first, u32 slot) {
    if (!period_ticks) {
        timers_audio_stop(cpu);
        return;
    }
    if (!g_audio_running)
        g_audio_next = cpu->timebase + period_ticks;
    g_audio_running = true;
    g_audio_period = period_ticks;
    g_audio_first = first;
    g_audio_slot = slot;
    refresh_due();
}

void timers_audio_stop(CPUState* cpu) {
    if (g_audio_running) {
        events_cancel(g_audio_first);
        for (u32 i = 0; i < g_audio_posted_count; i++)
            events_cancel(g_audio_posted[i]);
        if (g_audio_slot)
            events_cancel(mem_read32(cpu, g_audio_slot));
    }
    g_audio_posted_count = 0;
    g_audio_running = false;
    refresh_due();
}

void timers_audio_counts(u64* queued, u64* dropped) {
    *queued = g_audio_queued;
    *dropped = g_audio_dropped;
}

void timers_tick_start(CPUState* cpu, u64 period_ticks, TimersTickFn fn) {
    if (g_tick_running || !period_ticks || !fn)
        return;
    g_tick_running = true;
    g_tick_fn = fn;
    g_tick_period = period_ticks;
    g_tick_next = cpu->timebase + period_ticks;
    refresh_due();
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

u32 timers_dec_read(CPUState* cpu) {
    return g_dec_value - (u32)(cpu->timebase - g_dec_loaded_at);
}

void timers_dec_write(CPUState* cpu, u32 value) {
    g_dec_value = value;
    g_dec_loaded_at = cpu->timebase;
    g_dec_armed = !(value & DEC_SIGN);
    refresh_due();
}

/** Returns true when either OS interrupt mask in low memory masks the video interrupt. */
static bool vi_interrupt_masked(CPUState* cpu) {
    const u32 masked = mem_read32(cpu, LOMEM_PREV_INTERRUPT_MASK) | mem_read32(cpu, LOMEM_CURRENT_INTERRUPT_MASK);
    return (masked & (0x80000000u >> VI_INTERRUPT)) != 0;
}

/**
 * Does what the video library's retrace interrupt does for the threads and callbacks of the game: counts the
 * retrace, runs the pre- and post-retrace callbacks with the new count and wakes the threads waiting for a retrace.
 */
static void signal_retrace(CPUState* cpu) {
    const u32 count = mem_read32(cpu, g_retrace_count) + 1u;
    mem_write32(cpu, g_retrace_count, count);
    events_post_timer(mem_read32(cpu, g_pre_callback), &count, 1);
    events_post_timer(mem_read32(cpu, g_post_callback), &count, 1);
    events_post_timer(g_wakeup_thread, &g_retrace_queue, 1);
    g_retraces++;
    if (g_retrace_observer)
        g_retrace_observer(g_retraces);
}

/** Remembers a slot callback queued by the clock, so a stop can drop it even if the slot changes later. */
static void remember_posted(u32 callback) {
    if (!callback)
        return;
    for (u32 i = 0; i < g_audio_posted_count; i++)
        if (g_audio_posted[i] == callback)
            return;
    if (g_audio_posted_count == AUDIO_POSTED_MAX) {
        memmove(g_audio_posted, g_audio_posted + 1, (AUDIO_POSTED_MAX - 1u) * sizeof(u32));
        g_audio_posted_count--;
    }
    g_audio_posted[g_audio_posted_count++] = callback;
}

/** Queues the callbacks of every audio tick that is due, up to the burst limit, and moves the next tick past now. */
static void signal_audio(CPUState* cpu) {
    const u64 due = (cpu->timebase - g_audio_next) / g_audio_period + 1u;
    const u64 queued = due < AUDIO_BURST_MAX ? due : AUDIO_BURST_MAX;
    for (u64 i = 0; i < queued; i++) {
        events_post_timer(g_audio_first, NULL, 0);
        if (g_audio_slot) {
            const u32 callback = mem_read32(cpu, g_audio_slot);
            remember_posted(callback);
            events_post_timer(callback, NULL, 0);
        }
    }
    g_audio_queued += queued;
    g_audio_dropped += due - queued;
    g_audio_next += due * g_audio_period;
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
    if (g_audio_running && cpu->timebase >= g_audio_next)
        signal_audio(cpu);
    if (g_tick_running && cpu->timebase >= g_tick_next)
        signal_tick(cpu);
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

u64 timers_retraces(void) {
    return g_retraces;
}

void timers_report(CPUState* cpu) {
    printf("decrementer   : %s, loaded %08x at tb %" PRIu64 ", now tb %" PRIu64 ", %" PRIu64 " exceptions\n",
           g_dec_armed ? "armed" : "idle", g_dec_value, g_dec_loaded_at, cpu->timebase, g_dec_exceptions);
    printf("audio clock   : %s, %" PRIu64 " ticks queued, %" PRIu64 " dropped\n", g_audio_running ? "running" : "off",
           g_audio_queued, g_audio_dropped);
    switch (g_retrace_state) {
    case RETRACE_UNMAPPED:
        printf("retraces      : off (retrace state or VIInit not in the map)\n");
        break;
    case RETRACE_UNHOOKED:
        printf("retraces      : off (VIInit could not be hooked)\n");
        break;
    case RETRACE_WAITING:
        printf("retraces      : off (VIInit has not returned)\n");
        break;
    case RETRACE_UNWATCHED:
        printf("retraces      : off (the VIInit return could not be watched)\n");
        break;
    case RETRACE_RUNNING:
        printf("retraces      : %" PRIu64 " signalled, %" PRIu64 " held while masked%s (guest count %u)\n", g_retraces,
               g_retraces_held, g_retrace_held ? ", one pending" : "", mem_read32(cpu, g_retrace_count));
        break;
    }
}
