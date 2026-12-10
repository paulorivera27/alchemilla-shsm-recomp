// SPDX-License-Identifier: GPL-3.0-or-later
#include "ai.h"
#include "audio.h"
#include "events.h"
#include "hooks.h"
#include "sym_map.h"
#include "timers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FN_INIT 0x80100000u
#define FN_CHECK 0x80100010u
#define FN_REGISTER 0x80100020u
#define FN_INIT_DMA 0x80100030u
#define FN_START 0x80100040u
#define FN_STOP 0x80100050u
#define FN_START_ADDR 0x80100060u
#define FN_LENGTH 0x80100070u
#define FN_LEFT 0x80100080u
#define FN_CALLBACK_A 0x80100400u
#define FN_CALLBACK_B 0x80100500u
#define CALLER 0x80100800u
#define STACK 0x80300000u
#define START_TB 5000ull
#define PERIOD_384 182250ull
#define PERIOD_768 364500ull
#define CALLS_MAX 64u

static int g_failures;
static u32 g_calls[CALLS_MAX];
static u32 g_call_count;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

static void add(SymMap* map, u32 address, const char* name) {
    SymMapEntry* e = &map->entries[map->count++];
    e->address = address;
    e->size = 0x10;
    snprintf(e->name, sizeof(e->name), "%s", name);
}

/** Records each delivered callback instead of running guest code. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    (void)args;
    (void)argc;
    if (g_call_count < CALLS_MAX)
        g_calls[g_call_count] = fn;
    g_call_count++;
    return true;
}

/** The made-up map with the nine public AI names; skip names the one at that index (or -1 for none). */
static SymMap make_map(int skip) {
    SymMap map = {0};
    map.capacity = 16;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    const struct {
        u32 address;
        const char* name;
    } entries[] = {{FN_INIT, "AIInit"},
                   {FN_CHECK, "AICheckInit"},
                   {FN_REGISTER, "AIRegisterDMACallback"},
                   {FN_INIT_DMA, "AIInitDMA"},
                   {FN_START, "AIStartDMA"},
                   {FN_STOP, "AIStopDMA"},
                   {FN_START_ADDR, "AIGetDMAStartAddr"},
                   {FN_LENGTH, "AIGetDMALength"},
                   {FN_LEFT, "AIGetDMABytesLeft"}};
    for (int i = 0; i < (int)(sizeof(entries) / sizeof(entries[0])); i++)
        if (i != skip)
            add(&map, entries[i].address, entries[i].name);
    return map;
}

/** Calls a function as guest code would with r3 and r4 set; returns r3 after it, 0xDEADBEEF if nothing replaced it. */
static u32 call(CPUState* cpu, u32 address, u32 r3, u32 r4) {
    cpu->lr = CALLER;
    cpu->pc = address;
    cpu->gpr[1] = STACK;
    cpu->gpr[3] = r3;
    cpu->gpr[4] = r4;
    if (!hooks_dispatch(cpu, address) || cpu->pc != CALLER)
        return 0xDEADBEEFu;
    return cpu->gpr[3];
}

/** Polls the timers at tb with external interrupts on, delivers what was queued and returns how many callbacks ran. */
static u32 poll_at(CPUState* cpu, u64 tb) {
    cpu->timebase = tb;
    cpu->msr |= PPC_MSR_EE;
    cpu->gpr[1] = STACK;
    g_call_count = 0;
    if (tb >= g_timers_due)
        timers_poll(cpu);
    events_deliver(cpu);
    return g_call_count;
}

/** Sets up hooks, timers and the library on map; returns whether the library came on. */
static bool start(SymMap* map) {
    hooks_init(map);
    timers_hooks_init(map);
    return ai_hooks_init(map);
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    events_set_runner(record_call);

    for (int skip = 0; skip < 9; skip++) {
        SymMap partial = make_map(skip);
        const bool on = start(&partial);
        bool none_hooked = true;
        for (u32 i = 0; i < partial.count; i++)
            none_hooked = none_hooked && !hooks_has_handler(partial.entries[i].address);
        check(!on && none_hooked, "A1 a missing name keeps the library off with nothing hooked");
        free(partial.entries);
    }
    {
        SymMap taken = make_map(-1);
        hooks_init(&taken);
        timers_hooks_init(&taken);
        hooks_filter_at(FN_LEFT, "someone else", NULL);
        check(!ai_hooks_init(&taken) && !hooks_has_handler(FN_INIT), "A2 a name with a handler keeps it off");
        free(taken.entries);
    }

    SymMap map = make_map(-1);
    check(start(&map), "A3 on with every name in the map");
    check(call(&cpu, FN_CHECK, 0, 0) == 0, "A4 AICheckInit is 0 before AIInit");
    check(call(&cpu, FN_INIT, 0, 0) == 0 && call(&cpu, FN_CHECK, 0, 0) == 1, "A5 AIInit makes AICheckInit 1");
    check(call(&cpu, FN_REGISTER, FN_CALLBACK_A, 0) == 0, "A6 the first registration returns no previous callback");
    check(call(&cpu, FN_REGISTER, FN_CALLBACK_B, 0) == FN_CALLBACK_A, "A7 a registration returns the previous one");
    call(&cpu, FN_INIT, STACK, 0);
    check(call(&cpu, FN_REGISTER, FN_CALLBACK_A, 0) == FN_CALLBACK_B, "A8 a second AIInit keeps the callback");

    call(&cpu, FN_INIT_DMA, 0x80412345u, 0x180);
    check(call(&cpu, FN_START_ADDR, 0, 0) == 0x00412340u, "A9 the start address is physical, in whole 32-byte blocks");
    check(call(&cpu, FN_LENGTH, 0, 0) == 0x180u, "A10 the length reads back");
    call(&cpu, FN_INIT_DMA, 0xC0412340u, 0x19F);
    check(call(&cpu, FN_START_ADDR, 0, 0) == 0x00412340u && call(&cpu, FN_LENGTH, 0, 0) == 0x180u,
          "A11 an uncached address and a ragged length are rounded to whole blocks");
    check(call(&cpu, FN_LEFT, 0, 0) == 0, "A12 nothing is left to play while stopped");
    check(g_timers_due == TIMERS_NO_DEADLINE, "A13 no period runs before the DMA starts");

    call(&cpu, FN_INIT_DMA, 0x80412340u, 0x180);
    cpu.timebase = START_TB;
    call(&cpu, FN_START, 0, 0);
    check(g_timers_due == START_TB + PERIOD_384, "A14 the first period ends one buffer length after the start");
    cpu.timebase = START_TB + PERIOD_384 / 2u;
    check(call(&cpu, FN_LEFT, 0, 0) == 0xC0u, "A15 half way through a period half the buffer is left");
    cpu.timebase = START_TB + 7u;
    call(&cpu, FN_START, 0, 0);
    check(g_timers_due == START_TB + PERIOD_384, "A16 a second start keeps the deadline");

    check(poll_at(&cpu, START_TB + PERIOD_384 - 1u) == 0, "A17 nothing before the deadline");
    check(poll_at(&cpu, START_TB + PERIOD_384) == 1 && g_calls[0] == FN_CALLBACK_A,
          "A18 the registered callback is queued at the deadline");
    call(&cpu, FN_INIT_DMA, 0x80412340u, 0x300);
    check(g_timers_due == START_TB + 2u * PERIOD_384, "A19 a buffer programmed during a period does not move its end");
    check(poll_at(&cpu, START_TB + 2u * PERIOD_384) == 1, "A20 the next period begins on time");
    check(g_timers_due == START_TB + 2u * PERIOD_384 + PERIOD_768,
          "A21 and lasts the length of the buffer programmed during the previous one");

    const u64 late = START_TB + 2u * PERIOD_384 + PERIOD_768 * 3u;
    check(poll_at(&cpu, late) == 1, "A22 a late poll handles one period");
    check(g_timers_due <= late, "A23 the next overdue period is due at once");
    check(poll_at(&cpu, late) == 1 && poll_at(&cpu, late) == 1 && poll_at(&cpu, late) == 0,
          "A24 each overdue period is handled by a poll of its own, until none is overdue");
    u64 handled = 0;
    u64 skipped = 0;
    timers_tick_counts(&handled, &skipped);
    check(handled == 5u && skipped == 0, "A25 periods behind the bound are not skipped");
    const u64 far = g_timers_due + PERIOD_768 * 20u;
    poll_at(&cpu, far);
    timers_tick_counts(&handled, &skipped);
    check(skipped == 21u - TIMERS_TICK_BEHIND_MAX, "A26 more periods behind than the bound are skipped and counted");
    u32 caught_up = 0;
    while (g_timers_due <= far && caught_up < 32u)
        caught_up += poll_at(&cpu, far);
    check(caught_up == TIMERS_TICK_BEHIND_MAX - 1u, "A27 the periods within the bound still run one by one");

    events_post_timer(FN_CALLBACK_A, NULL, 0);
    cpu.timebase = g_timers_due;
    cpu.msr |= PPC_MSR_EE;
    timers_poll(&cpu);
    call(&cpu, FN_STOP, 0, 0);
    g_call_count = 0;
    events_deliver(&cpu);
    check(
        g_call_count == 1 && g_calls[0] == FN_CALLBACK_A,
        "A28 a stop drops the callbacks the library queued and keeps one another timer queued with the same function");
    check(g_timers_due == TIMERS_NO_DEADLINE && call(&cpu, FN_LEFT, 0, 0) == 0, "A29 a stop ends the periods");

    call(&cpu, FN_INIT_DMA, 0x80412340u, 0);
    cpu.timebase = START_TB;
    call(&cpu, FN_START, 0, 0);
    check(g_timers_due == TIMERS_NO_DEADLINE, "A30 a start with a zero length runs no period");
    call(&cpu, FN_INIT_DMA, 0x80412340u, 0x180);
    call(&cpu, FN_START, 0, 0);
    check(g_timers_due == START_TB + PERIOD_384,
          "A30b a start with a length after that begins the periods, no stop needed");
    call(&cpu, FN_INIT_DMA, 0x80412340u, 0);
    check(poll_at(&cpu, START_TB + PERIOD_384) == 1 && g_timers_due == TIMERS_NO_DEADLINE,
          "A31 a period whose next buffer has a zero length is the last");
    call(&cpu, FN_INIT_DMA, 0x80412340u, 0x180);
    cpu.timebase = START_TB;
    call(&cpu, FN_START, 0, 0);
    check(g_timers_due == START_TB + PERIOD_384, "A31b and a start after it begins them again, no stop needed");
    call(&cpu, FN_STOP, 0, 0);
    call(&cpu, FN_REGISTER, 0, 0);
    call(&cpu, FN_INIT_DMA, 0x80412340u, 0x180);
    call(&cpu, FN_START, 0, 0);
    check(poll_at(&cpu, g_timers_due) == 0, "A32 with no callback registered a period queues nothing");

    {
        SymMap fresh = make_map(-1);
        check(start(&fresh), "A33 on again with a fresh state");
        call(&cpu, FN_INIT_DMA, 0x80412340u, 0x180);
        cpu.timebase = START_TB;
        call(&cpu, FN_START, 0, 0);
        call(&cpu, FN_INIT, 0, 0);
        check(g_timers_due == TIMERS_NO_DEADLINE && call(&cpu, FN_LEFT, 0, 0) == 0,
              "A34 the first AIInit stops a DMA started before it");
        free(fresh.entries);
    }

    free(map.entries);
    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("ai test: all checks passed\n");
    return 0;
}
