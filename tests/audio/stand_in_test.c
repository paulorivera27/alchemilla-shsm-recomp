// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"
#include "events.h"
#include "hooks.h"
#include "sym_map.h"
#include "timers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_INIT_DSP 0x80100000u
#define FAKE_QUIT 0x80100100u
#define FAKE_FRAME_SLOT 0x80200100u
#define FAKE_POST_SLOT 0x80200104u
#define FAKE_DMA_SLOT 0x80200108u
#define FAKE_BEFORE 0x802000FCu
#define FAKE_AFTER 0x8020010Cu
#define FAKE_CALLER 0x80100400u
#define FAKE_STACK 0x80300000u
#define SENTINEL 0x12345678u
#define FAKE_INIT_DMA 0x80100200u
#define FAKE_START_DMA 0x80100300u
#define FAKE_STOP_DMA 0x80100500u
#define FAKE_RESUME 0x80100600u
#define FAKE_DMA_CALLBACK 0x80100700u
#define START_TB 5000ull
#define PERIOD_384 182250ull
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
    e->size = 4;
    snprintf(e->name, sizeof(e->name), "%s", name);
}

static bool g_reenter;
static u64 g_reenter_tb;

/**
 * Records each delivered callback instead of running guest code. When g_reenter is set, the DMA callback re-arms the
 * DMA with a buffer of 0x180 bytes, as the game's callback does.
 */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)args;
    (void)argc;
    if (g_call_count < CALLS_MAX)
        g_calls[g_call_count] = fn;
    g_call_count++;
    if (g_reenter && fn == FAKE_DMA_CALLBACK) {
        cpu->gpr[3] = 0x90000000u;
        cpu->gpr[4] = 0x180;
        cpu->lr = FAKE_CALLER;
        cpu->timebase = g_reenter_tb;
        hooks_dispatch(cpu, FAKE_INIT_DMA);
    }
    return true;
}

/** Polls the timers at tb with external interrupts on, delivers what was queued and returns how many callbacks ran. */
static u32 tick_at(CPUState* cpu, u64 tb) {
    cpu->timebase = tb;
    cpu->msr |= PPC_MSR_EE;
    cpu->gpr[1] = FAKE_STACK;
    g_call_count = 0;
    if (tb >= g_timers_due)
        timers_poll(cpu);
    g_reenter_tb = tb;
    events_deliver(cpu);
    return g_call_count;
}

/** Polls the timers at tb whether or not they claim to be due, delivers and returns how many callbacks ran. */
static u32 forced_tick_at(CPUState* cpu, u64 tb) {
    cpu->timebase = tb;
    cpu->msr |= PPC_MSR_EE;
    cpu->gpr[1] = FAKE_STACK;
    g_call_count = 0;
    timers_poll(cpu);
    events_deliver(cpu);
    return g_call_count;
}

/** Calls an AI function at tb with r3 and r4 set; none is replaced, so the original runs. */
static void call_ai(CPUState* cpu, u32 address, u64 tb, u32 r3, u32 r4, const char* what) {
    cpu->timebase = tb;
    cpu->lr = FAKE_CALLER;
    cpu->gpr[1] = FAKE_STACK;
    cpu->gpr[3] = r3;
    cpu->gpr[4] = r4;
    const bool replaced = hooks_dispatch(cpu, address);
    if (what)
        check(!replaced, what);
}

/** Builds a map with the AI DMA functions, the resume callback and the AX slots; skip names the one at that index. */
static SymMap clock_map(int skip) {
    SymMap map = {0};
    map.capacity = 16;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    const struct {
        u32 address;
        const char* name;
    } entries[] = {{FAKE_INIT_DMA, "AIInitDMA"},           {FAKE_START_DMA, "AIStartDMA"},
                   {FAKE_STOP_DMA, "AIStopDMA"},           {FAKE_RESUME, "__AXDSPResumeCallback"},
                   {FAKE_FRAME_SLOT, "ax_frame_callback"}, {FAKE_POST_SLOT, "ax_post_frame_slot"},
                   {FAKE_DMA_SLOT, "ax_dma_callback"},     {FAKE_QUIT, "__AXOutQuit"}};
    for (int i = 0; i < (int)(sizeof(entries) / sizeof(entries[0])); i++)
        if (i != skip)
            add(&map, entries[i].address, entries[i].name);
    return map;
}

/** Calls the function at address with r3 set to a sentinel, returns whether a replacement handled the call. */
static bool call(CPUState* cpu, u32 address) {
    cpu->lr = FAKE_CALLER;
    cpu->gpr[1] = FAKE_STACK;
    cpu->gpr[3] = SENTINEL;
    return hooks_dispatch(cpu, address);
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    SymMap map = {0};
    map.capacity = 8;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    add(&map, FAKE_INIT_DSP, "__AXOutInitDSP");
    add(&map, FAKE_QUIT, "__AXOutQuit");
    add(&map, FAKE_FRAME_SLOT, "ax_frame_callback");
    add(&map, FAKE_POST_SLOT, "ax_post_frame_slot");
    add(&map, FAKE_DMA_SLOT, "ax_dma_callback");
    hooks_init(&map);
    audio_hooks_init(&map);
    mem_write32(&cpu, FAKE_FRAME_SLOT, SENTINEL);
    mem_write32(&cpu, FAKE_POST_SLOT, SENTINEL);
    mem_write32(&cpu, FAKE_DMA_SLOT, SENTINEL);
    mem_write32(&cpu, FAKE_BEFORE, SENTINEL);
    mem_write32(&cpu, FAKE_AFTER, SENTINEL);

    check(call(&cpu, FAKE_INIT_DSP), "__AXOutInitDSP is replaced");
    check(cpu.pc == FAKE_CALLER && cpu.gpr[3] == 0, "__AXOutInitDSP returns 0 to the caller");
    check(mem_read32(&cpu, FAKE_FRAME_SLOT) == SENTINEL && mem_read32(&cpu, FAKE_POST_SLOT) == SENTINEL &&
              mem_read32(&cpu, FAKE_DMA_SLOT) == SENTINEL,
          "__AXOutInitDSP leaves the callback slots alone");

    check(call(&cpu, FAKE_QUIT), "__AXOutQuit is replaced");
    check(cpu.pc == FAKE_CALLER && cpu.gpr[3] == 0, "__AXOutQuit returns 0 to the caller");
    check(mem_read32(&cpu, FAKE_FRAME_SLOT) == 0, "__AXOutQuit clears the frame callback slot");
    check(mem_read32(&cpu, FAKE_POST_SLOT) == 0, "__AXOutQuit clears the second slot");
    check(mem_read32(&cpu, FAKE_DMA_SLOT) == 0, "__AXOutQuit clears the AI DMA callback slot");
    check(mem_read32(&cpu, FAKE_BEFORE) == SENTINEL && mem_read32(&cpu, FAKE_AFTER) == SENTINEL,
          "__AXOutQuit touches no neighbouring word");

    static const char* const slot_names[] = {"ax_frame_callback", "ax_post_frame_slot", "ax_dma_callback"};
    static const u32 slot_addresses[] = {FAKE_FRAME_SLOT, FAKE_POST_SLOT, FAKE_DMA_SLOT};
    for (u32 missing = 0; missing < 3u; missing++) {
        SymMap bare = {0};
        bare.capacity = 8;
        bare.entries = (SymMapEntry*)calloc(bare.capacity, sizeof(SymMapEntry));
        add(&bare, FAKE_QUIT, "__AXOutQuit");
        add(&bare, FAKE_INIT_DSP, "__AXOutInitDSP");
        for (u32 i = 0; i < 3u; i++)
            if (i != missing)
                add(&bare, slot_addresses[i], slot_names[i]);
        hooks_init(&bare);
        audio_hooks_init(&bare);
        check(call(&cpu, FAKE_INIT_DSP), "__AXOutInitDSP is replaced even when a slot name is missing");
        check(!call(&cpu, FAKE_QUIT), "__AXOutQuit is not replaced when any one slot name is missing from the map");
        free(bare.entries);
    }

    free(map.entries);

    SymMap clock = clock_map(-1);
    hooks_init(&clock);
    timers_hooks_init(&clock);
    audio_hooks_init(&clock);
    events_set_runner(record_call);
    mem_write32(&cpu, FAKE_DMA_SLOT, FAKE_DMA_CALLBACK);

    call_ai(&cpu, FAKE_START_DMA, START_TB, 0, 0, "AIStartDMA is not replaced");
    check(g_timers_due == TIMERS_NO_DEADLINE, "no clock runs while the buffer length is unknown");
    call_ai(&cpu, FAKE_INIT_DMA, START_TB, 0x90000000u, 0x180, "AIInitDMA is not replaced");
    check(g_timers_due == START_TB + PERIOD_384,
          "a started DMA of 0x180 bytes ticks every 3 ms (182250 timebase ticks)");
    check(tick_at(&cpu, START_TB + PERIOD_384 - 1u) == 0, "nothing runs before the period has passed");
    check(tick_at(&cpu, START_TB + PERIOD_384) == 2 && g_calls[0] == FAKE_RESUME && g_calls[1] == FAKE_DMA_CALLBACK,
          "a tick runs the resume callback and then the registered DMA callback");
    check(g_timers_due == START_TB + 2u * PERIOD_384, "the next tick is one period later");

    call_ai(&cpu, FAKE_START_DMA, START_TB + PERIOD_384 + 10u, 0, 0, "a second AIStartDMA");
    check(g_timers_due == START_TB + 2u * PERIOD_384, "a second AIStartDMA keeps the deadline");

    mem_write32(&cpu, FAKE_DMA_SLOT, 0);
    check(tick_at(&cpu, START_TB + 2u * PERIOD_384) == 1 && g_calls[0] == FAKE_RESUME,
          "an empty DMA callback slot is skipped");
    mem_write32(&cpu, FAKE_DMA_SLOT, FAKE_DMA_CALLBACK);

    call_ai(&cpu, FAKE_INIT_DMA, START_TB + 2u * PERIOD_384, 0x90000000u, 0x300, "AIInitDMA with a longer buffer");
    check(g_timers_due == START_TB + 3u * PERIOD_384, "a longer buffer keeps the next deadline");
    check(tick_at(&cpu, START_TB + 3u * PERIOD_384) == 2 && g_timers_due == START_TB + 5u * PERIOD_384,
          "the tick after it uses the new period");
    call_ai(&cpu, FAKE_INIT_DMA, START_TB + 3u * PERIOD_384, 0x90000000u, 0x180, "AIInitDMA with a shorter buffer");
    check(g_timers_due == START_TB + 5u * PERIOD_384, "a shorter buffer also keeps the next deadline");
    check(tick_at(&cpu, START_TB + 5u * PERIOD_384) == 2 && g_timers_due == START_TB + 6u * PERIOD_384,
          "the tick after it uses the shorter period");

    g_reenter = true;
    check(tick_at(&cpu, START_TB + 6u * PERIOD_384) == 2 && g_timers_due == START_TB + 7u * PERIOD_384,
          "a DMA callback that re-arms the same length does not move the deadline");
    g_reenter = false;

    call_ai(&cpu, FAKE_STOP_DMA, START_TB + 6u * PERIOD_384, 0, 0, "AIStopDMA is not replaced");
    check(g_timers_due == TIMERS_NO_DEADLINE, "AIStopDMA stops the clock");
    check(forced_tick_at(&cpu, START_TB + 20u * PERIOD_384) == 0, "a stopped clock queues nothing");
    call_ai(&cpu, FAKE_INIT_DMA, START_TB + 20u * PERIOD_384, 0x90000000u, 0x180, "AIInitDMA while stopped");
    check(g_timers_due == TIMERS_NO_DEADLINE, "AIInitDMA does not start a stopped DMA");
    call_ai(&cpu, FAKE_START_DMA, START_TB + 20u * PERIOD_384, 0, 0, "AIStartDMA restarts");
    check(g_timers_due == START_TB + 21u * PERIOD_384, "the clock restarts one period after AIStartDMA");
    call_ai(&cpu, FAKE_INIT_DMA, START_TB + 20u * PERIOD_384, 0x90000000u, 0, "AIInitDMA with length 0");
    check(g_timers_due == TIMERS_NO_DEADLINE, "a length of 0 stops the clock");
    call_ai(&cpu, FAKE_INIT_DMA, START_TB + 20u * PERIOD_384, 0x90000000u, 0x180, "AIInitDMA with a length again");
    check(g_timers_due == START_TB + 21u * PERIOD_384, "a started DMA with a length ticks again");

    u64 queued_before = 0;
    u64 dropped_before = 0;
    timers_audio_counts(&queued_before, &dropped_before);
    const u64 late = START_TB + 21u * PERIOD_384 + 20u * PERIOD_384;
    check(tick_at(&cpu, late) == 16, "a burst of overdue ticks is cut to 8 pairs");
    u64 queued = 0;
    u64 dropped = 0;
    timers_audio_counts(&queued, &dropped);
    check(queued - queued_before == 8u, "8 ticks are counted as queued");
    check(dropped - dropped_before == 13u, "the ticks beyond the burst limit are counted as dropped");
    check(g_timers_due == START_TB + 21u * PERIOD_384 + 21u * PERIOD_384, "the next tick lies after the late poll");

    cpu.timebase = late + 5u * PERIOD_384;
    cpu.msr |= PPC_MSR_EE;
    timers_poll(&cpu);
    check(events_pending(), "an overdue poll queues callbacks");
    call_ai(&cpu, FAKE_STOP_DMA, late + 5u * PERIOD_384, 0, 0, "AIStopDMA with callbacks queued");
    check(!events_pending() && tick_at(&cpu, late + 6u * PERIOD_384) == 0,
          "stopping the clock drops the tick callbacks that are still queued");

    call_ai(&cpu, FAKE_START_DMA, late + 6u * PERIOD_384, 0, 0, "AIStartDMA for the slot change");
    cpu.msr |= PPC_MSR_EE;
    cpu.timebase = late + 7u * PERIOD_384;
    timers_poll(&cpu);
    mem_write32(&cpu, FAKE_DMA_SLOT, FAKE_RESUME + 4u);
    cpu.timebase = late + 8u * PERIOD_384;
    timers_poll(&cpu);
    mem_write32(&cpu, FAKE_DMA_SLOT, FAKE_RESUME + 8u);
    check(events_pending(), "ticks under two earlier slot values are queued");
    call_ai(&cpu, FAKE_STOP_DMA, late + 8u * PERIOD_384, 0, 0, "AIStopDMA after the slot changed twice");
    check(!events_pending(), "a stop drops callbacks queued under earlier slot values");
    mem_write32(&cpu, FAKE_DMA_SLOT, FAKE_DMA_CALLBACK);

    call_ai(&cpu, FAKE_START_DMA, late + 9u * PERIOD_384, 0, 0, "AIStartDMA before quit");
    cpu.timebase = late + 20u * PERIOD_384;
    timers_poll(&cpu);
    check(events_pending(), "an overdue poll queues callbacks before the quit");
    check(call(&cpu, FAKE_QUIT), "__AXOutQuit is replaced with the clock present");
    check(g_timers_due == TIMERS_NO_DEADLINE && !events_pending(),
          "__AXOutQuit stops the clock and drops its queued callbacks");

    free(clock.entries);
    static const int distinguishable[] = {2, 3, 4, 5, 6};
    for (u32 i = 0; i < sizeof(distinguishable) / sizeof(distinguishable[0]); i++) {
        SymMap partial = clock_map(distinguishable[i]);
        hooks_init(&partial);
        timers_hooks_init(&partial);
        audio_hooks_init(&partial);
        mem_write32(&cpu, FAKE_DMA_SLOT, FAKE_DMA_CALLBACK);
        call_ai(&cpu, FAKE_INIT_DMA, START_TB, 0, 0x180, NULL);
        call_ai(&cpu, FAKE_START_DMA, START_TB, 0, 0, NULL);
        check(g_timers_due == TIMERS_NO_DEADLINE,
              "no clock when AIStopDMA, the resume callback, the quit slots or the DMA slot is missing from the map");
        free(partial.entries);
    }

    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("audio stand-in test: all checks passed\n");
    return 0;
}
