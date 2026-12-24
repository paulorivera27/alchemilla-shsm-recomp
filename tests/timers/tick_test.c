// SPDX-License-Identifier: GPL-3.0-or-later
#include "events.h"
#include "hooks.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"
#include "timers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_WAKEUP 0x80100000u
#define FAKE_VI_INIT 0x80100100u
#define FAKE_PRE 0x80100200u
#define FAKE_POST 0x80100300u
#define FAKE_OTHER 0x80100500u
#define FAKE_UNMASK 0x80100600u
#define FAKE_COUNT 0x80200000u
#define FAKE_QUEUE 0x80200010u
#define FAKE_PRE_SLOT 0x80200020u
#define FAKE_POST_SLOT 0x80200024u
#define FAKE_CALLER 0x80100400u
#define FAKE_STACK 0x80300000u
#define PREV_INTERRUPT_MASK 0x800000C4u
#define CURRENT_INTERRUPT_MASK 0x800000C8u
#define VI_MASK_BIT 0x00000080u
#define START_TB 1000ull
#define CALLS_MAX 8u

typedef struct Call {
    u32 fn;
    u32 arg;
} Call;

static Call g_calls[CALLS_MAX];
static u32 g_call_count;
static u64 g_observed;
static u32 g_observations;

/** Records the retrace number the observer is given. */
static void observe(u64 retrace) {
    g_observed = retrace;
    g_observations++;
}

/** Records each delivered callback and its first argument instead of running guest code. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    if (g_call_count < CALLS_MAX) {
        g_calls[g_call_count].fn = fn;
        g_calls[g_call_count].arg = argc ? args[0] : 0;
    }
    g_call_count++;
    return true;
}

/** Delivers the queued callbacks and returns how many ran. */
static u32 deliver(CPUState* cpu) {
    g_call_count = 0;
    cpu->msr |= PPC_MSR_EE;
    cpu->gpr[1] = FAKE_STACK;
    events_deliver(cpu);
    return g_call_count;
}

static bool call_is(u32 i, u32 fn, u32 arg) {
    return i < g_call_count && i < CALLS_MAX && g_calls[i].fn == fn && g_calls[i].arg == arg;
}

static u64 g_tick_period;

/** Native tick function: queues FAKE_OTHER and keeps the period. */
static u64 queue_other(CPUState* cpu) {
    (void)cpu;
    events_post_timer(FAKE_OTHER, NULL, 0);
    return g_tick_period;
}

/** Returns the timebase n retrace periods after START_TB. */
static u64 retrace_at(u64 n) {
    return START_TB + n * TIMERS_TIMEBASE_HZ * 1001ull / 60000ull;
}

/** Calls the hooked function at address at tb and returns from it; watched tells whether its return is watched. */
static void run_hooked(CPUState* cpu, u32 address, u64 tb, bool watched, const char* what) {
    cpu->timebase = tb;
    cpu->lr = FAKE_CALLER;
    cpu->gpr[1] = FAKE_STACK;
    check(!hooks_dispatch(cpu, address), what);
    check((cpu->lr == HOOKS_RETURN_TRAP) == watched, what);
    cpu->pc = cpu->lr;
    if (watched)
        check(hooks_return(cpu), what);
    check(cpu->pc == FAKE_CALLER, what);
}

/** Polls the timers at tb with external interrupts on or off. */
static void poll_at(CPUState* cpu, u64 tb, bool enabled) {
    cpu->timebase = tb;
    cpu->msr = enabled ? (cpu->msr | PPC_MSR_EE) : (cpu->msr & ~PPC_MSR_EE);
    if (cpu->timebase >= g_timers_due)
        timers_poll(cpu);
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    SymMap map = {0};
    map.capacity = 16;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    test_sym_add(&map, FAKE_WAKEUP, 4, "OSWakeupThread");
    test_sym_add(&map, FAKE_VI_INIT, 4, "VIInit");
    test_sym_add(&map, FAKE_UNMASK, 4, "__OSUnmaskInterrupts");
    test_sym_add(&map, FAKE_COUNT, 4, "vi_retrace_count");
    test_sym_add(&map, FAKE_QUEUE, 4, "vi_retrace_queue");
    test_sym_add(&map, FAKE_PRE_SLOT, 4, "vi_pre_retrace_callback");
    test_sym_add(&map, FAKE_POST_SLOT, 4, "vi_post_retrace_callback");
    hooks_init(&map);
    timers_hooks_init(&map);
    check(timers_watch_vi_init(&map), "VIInit is watched");
    events_set_runner(record_call);
    timers_set_retrace_observer(observe);
    mem_write32(&cpu, FAKE_COUNT, 0);
    mem_write32(&cpu, FAKE_PRE_SLOT, FAKE_PRE);
    mem_write32(&cpu, FAKE_POST_SLOT, FAKE_POST);
    mem_write32(&cpu, PREV_INTERRUPT_MASK, 0);
    mem_write32(&cpu, CURRENT_INTERRUPT_MASK, 0);

    poll_at(&cpu, retrace_at(5), true);
    check(timers_retraces() == 0, "no retrace before VIInit returns");
    check(g_timers_due == TIMERS_NO_DEADLINE, "nothing is due before VIInit returns");
    check(timers_cycles_left(&cpu, 0) > 0, "without a deadline the cycles left are positive");

    run_hooked(&cpu, FAKE_UNMASK, START_TB, false, "__OSUnmaskInterrupts runs unwatched before the tick");
    run_hooked(&cpu, FAKE_VI_INIT, START_TB, true, "the first VIInit runs and its return is watched");
    check(g_timers_due == retrace_at(1), "the first retrace is one period after VIInit returns");
    timers_dec_write(&cpu, (u32)(retrace_at(3) - START_TB));
    check(g_timers_due == retrace_at(1), "a later decrementer leaves the retrace deadline first");

    poll_at(&cpu, retrace_at(1), true);
    check(timers_retraces() == 1, "the first retrace is signalled");
    check(mem_read32(&cpu, FAKE_COUNT) == 1, "the guest retrace count is incremented");
    check(timers_dec_exceptions() == 0, "a retrace deadline does not fire the decrementer");
    check(g_timers_due == retrace_at(2), "the next deadline is the second retrace");
    check(deliver(&cpu) == 3, "a retrace queues three callbacks");
    check(call_is(0, FAKE_PRE, 1), "the pre-retrace callback runs first, with the new count");
    check(call_is(1, FAKE_POST, 1), "the post-retrace callback runs second, with the new count");
    check(call_is(2, FAKE_WAKEUP, FAKE_QUEUE), "the retrace queue is woken last");
    check(events_delivered() == 3 && events_timer_delivered() == 3, "retrace callbacks count as timer callbacks");

    events_post(FAKE_OTHER, NULL, 0);
    check(deliver(&cpu) == 1, "a callback that is not a timer's is delivered");
    check(events_delivered() == 4 && events_timer_delivered() == 3,
          "a callback that is not a timer's is counted apart");

    mem_write32(&cpu, FAKE_PRE_SLOT, 0);
    poll_at(&cpu, retrace_at(2), true);
    check(deliver(&cpu) == 2, "an empty callback slot is skipped");
    check(call_is(0, FAKE_POST, 2) && call_is(1, FAKE_WAKEUP, FAKE_QUEUE), "the rest run in order with count 2");

    poll_at(&cpu, retrace_at(3), false);
    check(timers_retraces() == 2, "no retrace is signalled with interrupts disabled");

    poll_at(&cpu, retrace_at(10) + 5u, true);
    check(timers_retraces() == 3, "missed retraces are merged into one");
    check(mem_read32(&cpu, FAKE_COUNT) == 3, "the guest count rises by one for the merged retraces");
    check(timers_dec_exceptions() == 1, "the expired decrementer fires once");
    check(g_timers_due == retrace_at(11), "the retrace grid is kept after a merge");
    deliver(&cpu);

    mem_write32(&cpu, PREV_INTERRUPT_MASK, VI_MASK_BIT);
    poll_at(&cpu, retrace_at(11), true);
    check(timers_retraces() == 3 && mem_read32(&cpu, FAKE_COUNT) == 3,
          "no retrace while the video interrupt is masked");
    check(!events_pending(), "nothing is queued while the video interrupt is masked");
    check(g_timers_due == retrace_at(12), "the next slot is scheduled while a retrace is held");
    poll_at(&cpu, retrace_at(12), true);
    check(timers_retraces() == 3, "a second masked slot merges into the held retrace");
    mem_write32(&cpu, PREV_INTERRUPT_MASK, 0);
    run_hooked(&cpu, FAKE_UNMASK, retrace_at(12) + 100u, true, "__OSUnmaskInterrupts runs and its return is watched");
    check(g_timers_due <= retrace_at(12) + 100u, "the held retrace is due when __OSUnmaskInterrupts returns");
    poll_at(&cpu, retrace_at(12) + 100u, false);
    check(timers_retraces() == 3, "a released retrace waits for external interrupts");
    timers_dec_write(&cpu, (u32)(retrace_at(20) - retrace_at(12)));
    check(g_timers_due <= retrace_at(12) + 100u, "a decrementer write keeps the released retrace due");
    poll_at(&cpu, retrace_at(12) + 100u, true);
    check(timers_retraces() == 4 && mem_read32(&cpu, FAKE_COUNT) == 4, "the held retrace is signalled once on unmask");
    check(g_timers_due == retrace_at(13), "the grid is kept after a held retrace");
    deliver(&cpu);

    mem_write32(&cpu, CURRENT_INTERRUPT_MASK, VI_MASK_BIT);
    poll_at(&cpu, retrace_at(13), true);
    check(timers_retraces() == 4, "the current interrupt mask also masks the video interrupt");
    mem_write32(&cpu, CURRENT_INTERRUPT_MASK, 0);
    poll_at(&cpu, retrace_at(14), true);
    check(timers_retraces() == 5 && mem_read32(&cpu, FAKE_COUNT) == 5,
          "a held retrace and a due one are signalled once when the mask clears without __OSUnmaskInterrupts");
    deliver(&cpu);

    run_hooked(&cpu, FAKE_VI_INIT, retrace_at(14) + 1u, false, "a second VIInit runs unwatched");
    check(g_timers_due == retrace_at(15), "a second VIInit does not restart the tick");

    {
        const u64 quarter = (retrace_at(1) - retrace_at(0)) / 4u;
        g_tick_period = quarter;
        const u64 exceptions = timers_dec_exceptions();
        const u64 retraces = timers_retraces();
        cpu.timebase = retrace_at(14) + 1u;
        timers_dec_write(&cpu, (u32)(retrace_at(30) - cpu.timebase));
        timers_tick_start(&cpu, quarter, queue_other);
        const u64 first = retrace_at(14) + 1u + quarter;
        check(g_timers_due == first, "a native tick between retrace slots is the next deadline");
        poll_at(&cpu, first, true);
        check(timers_retraces() == retraces && timers_dec_exceptions() == exceptions,
              "a native tick fires neither a retrace nor the decrementer");
        check(deliver(&cpu) == 1 && call_is(0, FAKE_OTHER, 0), "only the tick's callback runs on a native tick");
        check(g_timers_due == first + quarter, "the next native tick follows one period later");
        check(timers_dec_read(&cpu) > 0 && timers_dec_read(&cpu) < (u32)(retrace_at(30) - retrace_at(14)),
              "the decrementer is armed and has not expired during the native ticks");
        poll_at(&cpu, retrace_at(15), true);
        check(timers_retraces() == retraces + 1u,
              "a retrace slot still signals its retrace with the native tick running");
        check(deliver(&cpu) == 3u && call_is(2, FAKE_OTHER, 0),
              "the retrace callbacks and one period of the late native tick run");
        check(g_timers_due == first + 2u * quarter, "the late native tick handles one period per poll");
        timers_tick_stop();
        check(g_timers_due == retrace_at(16), "stopping the native tick leaves only the retrace deadline");
    }

    {
        const u64 due = g_timers_due;
        const u64 now = cpu.timebase;
        cpu.timebase = due - 2u;
        check(timers_cycles_left(&cpu, 0) == (s64)(2u * TIMERS_CYCLES_PER_TICK), "the cycles left reach the deadline");
        check(timers_cycles_left(&cpu, 5u) == (s64)(2u * TIMERS_CYCLES_PER_TICK - 5u),
              "cycles already run in the tick are taken off");
        cpu.timebase = due;
        check(timers_cycles_left(&cpu, 0) == 0, "no cycles are left at the deadline");
        cpu.timebase = now;
        cpu.cycle_budget = 100;
        timers_dec_write(&cpu, (u32)(due - cpu.timebase) + 100u);
        check(g_timers_due == due && cpu.cycle_budget == 100, "a later deadline keeps the module's cycle budget");
        timers_dec_write(&cpu, 1u);
        check(g_timers_due < due && cpu.cycle_budget == 0, "an earlier deadline ends the module's cycle budget");
        cpu.cycle_budget = 100;
        timers_tick_start(&cpu, 1u, queue_other);
        check(cpu.cycle_budget == 0, "an earlier native tick ends the module's cycle budget");
        timers_tick_stop();
        events_init(&cpu);
        cpu.cycle_budget = 100;
        check(!events_post_owned(0, NULL, 0, 1u) && cpu.cycle_budget == 100,
              "a callback that is not queued keeps the module's cycle budget");
        events_post(FAKE_OTHER, NULL, 0);
        check(cpu.cycle_budget == 0, "a queued callback ends the module's cycle budget");
        check(events_cancel(FAKE_OTHER) == 1u, "the queued callback is removed again");
    }

    check(g_observations == timers_retraces() && g_observed == timers_retraces(),
          "the observer is called once per retrace with that retrace's number");

    free(map.entries);
    cpu_free(&cpu);
    return test_finish("timers tick test: all checks passed");
}
