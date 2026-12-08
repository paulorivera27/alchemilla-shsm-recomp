// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "audio.h"
#include "events.h"
#include "hooks.h"
#include "rvlax.h"
#include "rvlax_hooks.h"
#include "sym_map.h"
#include "timers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ARRAY_BASE 0x80400000u
#define STRIDE 0x200u
#define OUT_BASE 0x80410000u
#define STACK 0x80480000u
#define CALLER 0x80100400u
#define SLOT 0x80200108u
#define START_TB 5000ull
#define PERIOD 182250ull
#define CALLS_MAX 64u

#define FN_AXINIT 0x80101000u
#define FN_AXQUIT 0x80101010u
#define FN_ACQUIRE 0x80101020u
#define FN_FREE 0x80101030u
#define FN_ISINIT 0x80101040u
#define FN_FRAME 0x80101050u
#define FN_PURE 0x80101060u
#define FN_HELPER 0x80101080u
#define FN_RANGE_LAST 0x80101100u
#define FN_RESUME 0x80101120u
#define FN_OUTSIDE 0x80102000u
#define FN_GET_ADDR 0x80102100u
#define FN_AI_REGISTER 0x80100200u
#define FN_AI_INIT 0x80100210u
#define FN_AI_START 0x80100220u
#define FN_AI_STOP 0x80100230u
#define FN_CALLBACK 0x80300000u

static int g_failures;
static u32 g_called[CALLS_MAX];
static u32 g_called_arg0[CALLS_MAX];
static u32 g_called_arg1[CALLS_MAX];
static u32 g_called_count;
static char g_layout_path[64];

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

static void add(SymMap* map, u32 address, u32 size, const char* name) {
    SymMapEntry* e = &map->entries[map->count++];
    e->address = address;
    e->size = size;
    snprintf(e->name, sizeof(e->name), "%s", name);
}

static int by_address(const void* lhs, const void* rhs) {
    const u32 a = ((const SymMapEntry*)lhs)->address;
    const u32 b = ((const SymMapEntry*)rhs)->address;
    return a < b ? -1 : a > b;
}

/** Builds the made-up map, sorted by address; skip names the entry at that index (or -1 for none). */
static SymMap make_map(int skip) {
    SymMap map = {0};
    map.capacity = 32;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    const struct {
        u32 address;
        const char* name;
    } entries[] = {{FN_AXINIT, "AXInit"},
                   {FN_AXQUIT, "AXQuit"},
                   {FN_ACQUIRE, "AXAcquireVoice"},
                   {FN_FREE, "AXFreeVoice"},
                   {FN_ISINIT, "AXIsInit"},
                   {FN_FRAME, "__AXOutAiCallback"},
                   {FN_PURE, "AXSetVoiceState"},
                   {FN_HELPER, "AXHelper"},
                   {FN_RANGE_LAST, "AXLastFunction"},
                   {FN_OUTSIDE, "OutsideFunction"},
                   {FN_AI_REGISTER, "AIRegisterDMACallback"},
                   {FN_AI_INIT, "AIInitDMA"},
                   {FN_AI_START, "AIStartDMA"},
                   {FN_AI_STOP, "AIStopDMA"},
                   {SLOT, "ax_dma_callback"},
                   {FN_RESUME, "__AXDSPResumeCallback"},
                   {FN_GET_ADDR, "AIGetDMAStartAddr"}};
    for (int i = 0; i < (int)(sizeof(entries) / sizeof(entries[0])); i++)
        if (i != skip)
            add(&map, entries[i].address, 0x10, entries[i].name);
    qsort(map.entries, map.count, sizeof(map.entries[0]), by_address);
    return map;
}

/** Writes the descriptor text to the temporary file and returns its path. */
static const char* write_layout(const char* verified, const char* range_first, const char* extra) {
    FILE* f = fopen(g_layout_path, "w");
    if (!f) {
        fprintf(stderr, "cannot write %s\n", g_layout_path);
        exit(2);
    }
    fprintf(f,
            "voice_array_base = 0x80400000\nvoice_stride = 0x200\nvoice_count = 8\nindex_word = 0x04\n"
            "context_word = 0x08\npriority_word = 0x24\ncallback_word = 0x2C\nflag_word = 0x30\nparam_area = 0x40\n"
            "param_variant = L3\nrange_first = %s\nrange_last = AXLastFunction\nverified_names = %s\n"
            "pure_names = AXSetVoiceState\n%s",
            range_first, verified, extra);
    fclose(f);
    return g_layout_path;
}

static const char* const FULL =
    "AXInit AXQuit AXAcquireVoice AXFreeVoice AXIsInit __AXOutAiCallback __AXDSPResumeCallback";

/** Runs a guest function as the runner would, dispatching it so that observers fire, and records it. */
static bool run_guest(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    if (g_called_count < CALLS_MAX) {
        g_called[g_called_count] = fn;
        g_called_arg0[g_called_count] = argc > 0 ? args[0] : 0;
        g_called_arg1[g_called_count] = argc > 1 ? args[1] : 0;
    }
    g_called_count++;
    for (u32 i = 0; i < argc && i < 4u; i++)
        cpu->gpr[3u + i] = args[i];
    cpu->lr = CALLER;
    hooks_dispatch(cpu, fn);
    return true;
}

/** Calls a hooked function as guest code would and returns whether a replacement handled it. */
static bool call(CPUState* cpu, u32 address, u32 a0, u32 a1, u32 a2) {
    cpu->lr = CALLER;
    cpu->pc = address;
    cpu->gpr[1] = STACK;
    cpu->gpr[3] = a0;
    cpu->gpr[4] = a1;
    cpu->gpr[5] = a2;
    return hooks_dispatch(cpu, address);
}

/** Returns the size of a file in bytes, or -1. */
static long wav_bytes(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fclose(f);
    return n;
}

static u32 count_calls(u32 fn) {
    u32 n = 0;
    for (u32 i = 0; i < g_called_count && i < CALLS_MAX; i++)
        n += g_called[i] == fn;
    return n;
}

/** Tries to start the library with the given map and layout and returns whether it came on. */
static bool start(CPUState* cpu, SymMap* map, const char* layout_path) {
    hooks_init(map);
    timers_hooks_init(map);
    const bool on = rvlax_hooks_init_at(cpu, map, layout_path, OUT_BASE);
    if (on)
        audio_hooks_init_native(map);
    return on;
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    snprintf(g_layout_path, sizeof(g_layout_path), "rvlax_glue_layout.%d.tmp", (int)getpid());
    events_set_runner(run_guest);
    cpu.gpr[1] = STACK;

    SymMap map = make_map(-1);
    unsetenv("THAWMERE_RVLAX");
    check(!start(&cpu, &map, write_layout(FULL, "AXInit", "")), "G1 off unless THAWMERE_RVLAX is 1");
    check(!call(&cpu, FN_AXINIT, 0, 0, 0) && !rvlax_active(), "G2 nothing is hooked when off");
    setenv("THAWMERE_RVLAX", "0", 1);
    check(!start(&cpu, &map, write_layout(FULL, "AXInit", "")), "G3 THAWMERE_RVLAX=0 is off");
    setenv("THAWMERE_RVLAX", "1", 1);

    check(!start(&cpu, &map, "no-such-layout-file"), "G4 a missing descriptor leaves it off");
    check(!start(&cpu, &map, write_layout(FULL, "AXInit", "voice_count = nope\n")),
          "G5 a bad descriptor leaves it off");
    check(!start(&cpu, &map,
                 write_layout("AXInit AXQuit AXAcquireVoice AXFreeVoice __AXOutAiCallback __AXDSPResumeCallback",
                              "AXInit", "")),
          "G6 off when a table name that is in the map is not listed as verified");
    check(!start(&cpu, &map,
                 write_layout("AXInit AXQuit AXAcquireVoice AXIsInit __AXOutAiCallback __AXDSPResumeCallback", "AXInit",
                              "")),
          "G6b off when the minimum set is not listed");
    check(
        !start(
            &cpu, &map,
            write_layout(
                "AXInit AXQuit AXAcquireVoice AXFreeVoice AXIsInit __AXOutAiCallback __AXDSPResumeCallback AXNotInMap",
                "AXInit", "")),
        "G7 off when a verified name is not in the map");
    check(!start(&cpu, &map, write_layout(FULL, "NoSuchName", "")), "G8 off when a range name is not in the map");
    check(!start(&cpu, &map, write_layout(FULL, "AXLastFunction", "range_last = AXInit\n")),
          "G9 off when the range names are in the wrong order");
    {
        SymMap no_free = make_map(3);
        check(!start(&cpu, &no_free,
                     write_layout("AXInit AXQuit AXAcquireVoice AXIsInit __AXOutAiCallback __AXDSPResumeCallback",
                                  "AXInit", "")),
              "G6c off when a function of the minimum set is not in the map");
        free(no_free.entries);
    }
    check(!call(&cpu, FN_AXINIT, 0, 0, 0), "G10 a refused start hooks nothing");
    for (int skipped = 10; skipped < 14; skipped++) {
        SymMap partial = make_map(skipped);
        check(!start(&cpu, &partial, write_layout(FULL, "AXInit", "")),
              "G11 off when an AI DMA function is not in the map");
        free(partial.entries);
    }
    {
        SymMap no_slot = make_map(14);
        check(!start(&cpu, &no_slot, write_layout(FULL, "AXInit", "")),
              "G13 off when the AI DMA callback slot is not in the map");
        check(!call(&cpu, FN_AXINIT, 0, 0, 0), "G14 and nothing is hooked");
        free(no_slot.entries);
    }
    {
        SymMap no_slot_clock = make_map(14);
        hooks_init(&no_slot_clock);
        audio_hooks_init_native(&no_slot_clock);
        cpu.timebase = START_TB;
        call(&cpu, FN_AI_INIT, OUT_BASE, 0x180, 0);
        call(&cpu, FN_AI_START, 0, 0, 0);
        check(g_timers_due == TIMERS_NO_DEADLINE, "G14a without the slot name the native audio clock does not run");
        free(no_slot_clock.entries);
    }
    {
        SymMap taken = make_map(-1);
        hooks_init(&taken);
        hooks_filter_at(FN_AXINIT, "someone else", NULL);
        const bool on = rvlax_hooks_init_at(&cpu, &taken, write_layout(FULL, "AXInit", ""), OUT_BASE);
        check(!on, "G14b off when a name already has a handler");
        free(taken.entries);
    }

    {
        const u32 saved_size = cpu.ram_size;
        static const u32 short_sizes[] = {0u, 0x200u, 0xFFFu, 0x400000u, 0x400800u, 0x401000u - 1u};
        for (size_t i = 0; i < sizeof(short_sizes) / sizeof(short_sizes[0]); i++) {
            cpu.ram_size = short_sizes[i];
            SymMap cut = make_map(-1);
            hooks_init(&cut);
            const bool on = rvlax_hooks_init_at(&cpu, &cut, write_layout(FULL, "AXInit", ""), OUT_BASE);
            check(!on && !hooks_has_handler(FN_AXINIT),
                  "G14e off when the voice array does not lie wholly in one mapping of guest RAM");
            free(cut.entries);
        }
        cpu.ram_size = saved_size;
    }
    {
        static const u32 bad_bases[] = {0x90000000u,
                                        0x90410000u,
                                        0x10000000u,
                                        0x80000000u + 0x01800000u - 0x1000u,
                                        0x80000000u + 0x01800000u,
                                        0xFFFFFFE0u,
                                        0x00400000u,
                                        0x40400000u,
                                        0xD0000000u};
        for (size_t i = 0; i < sizeof(bad_bases) / sizeof(bad_bases[0]); i++) {
            SymMap placed = make_map(-1);
            hooks_init(&placed);
            const bool on = rvlax_hooks_init_at(&cpu, &placed, write_layout(FULL, "AXInit", ""), bad_bases[i]);
            check(!on && !rvlax_active() && !hooks_has_handler(FN_AXINIT),
                  "G14c off, with nothing hooked, when the output buffers are not wholly in MEM1");
            free(placed.entries);
        }
        const u32 limit = 0x80000000u + 0x01800000u - RVLAX_RESERVE_BYTES;
        SymMap placed = make_map(-1);
        hooks_init(&placed);
        check(rvlax_hooks_init_at(&cpu, &placed, write_layout(FULL, "AXInit", ""), limit & ~0x1Fu) && rvlax_active(),
              "G14d the last reservation that fits in MEM1 is accepted");
        free(placed.entries);
        SymMap uncached = make_map(-1);
        hooks_init(&uncached);
        check(rvlax_hooks_init_at(&cpu, &uncached, write_layout(FULL, "AXInit", ""),
                                  0xC0000000u + (limit & ~0x1Fu) - 0x80000000u) &&
                  rvlax_active(),
              "G14f the last reservation that fits in the uncached MEM1 window is accepted");
        free(uncached.entries);
    }

    hooks_init(&map);
    g_called_count = 0;
    check(start(&cpu, &map, write_layout(FULL, "AXInit", "")) && rvlax_active(), "G15 starts with a good descriptor");
    check(call(&cpu, FN_ISINIT, 0, 0, 0), "G16 a verified name in the map is hooked");
    check(!call(&cpu, FN_OUTSIDE, 0, 0, 0), "G17 a function outside the list is not hooked");

    mem_write32(&cpu, SLOT, FN_FRAME);
    char capture[64];
    snprintf(capture, sizeof(capture), "rvlax_glue_capture.%d.tmp.wav", (int)getpid());
    check(audio_sink_to_wav(".", capture), "G17b the capture opens inside the allowed directory");
    check(!audio_sink_to_wav(".", "/tmp/rvlax_glue_capture_outside.wav"), "G17c a capture outside it is refused");
    cpu.timebase = START_TB;
    check(call(&cpu, FN_AXINIT, 0, 0, 0) && cpu.pc == CALLER, "G18 AXInit is replaced and returns to its caller");
    check(g_called[0] == FN_AI_REGISTER && g_called_arg0[0] == FN_FRAME && count_calls(FN_AI_INIT) == 1 &&
              count_calls(FN_AI_START) == 1,
          "G19 init registers the frame function, arms one buffer and starts the DMA through the AI functions");
    check(g_called_arg0[1] == OUT_BASE && g_called_arg1[1] == 0x180u, "G20 the first buffer is the reserved block");
    check(g_timers_due == START_TB + PERIOD, "G21 the AI observers saw the calls: the audio clock runs at 3 ms");

    check(call(&cpu, FN_ACQUIRE, 5, FN_CALLBACK, 0x1234) && cpu.gpr[3] == ARRAY_BASE,
          "G22 AXAcquireVoice returns the first voice");
    check(mem_read32(&cpu, ARRAY_BASE + 0x24) == 5 && mem_read32(&cpu, ARRAY_BASE + 0x2C) == FN_CALLBACK &&
              mem_read32(&cpu, ARRAY_BASE + 0x08) == 0x1234,
          "G23 the arguments reach the voice structure in guest memory");
    check(call(&cpu, FN_FREE, ARRAY_BASE, 0, 0) && cpu.pc == CALLER, "G24 AXFreeVoice is replaced");
    check(call(&cpu, FN_ACQUIRE, 5, 0, 0) && cpu.gpr[3] == ARRAY_BASE, "G25 the freed voice is acquired again");

    g_called_count = 0;
    check(call(&cpu, FN_FRAME, 0, 0, 0) && cpu.pc == CALLER, "G26 the frame function is replaced");
    check(g_called_count == 1 && g_called[0] == FN_AI_INIT && g_called_arg0[0] == OUT_BASE + 0x180u &&
              g_called_arg1[0] == 0x180u,
          "G27 a frame arms the next buffer through AIInitDMA");

    check(call(&cpu, FN_RESUME, 0, 0, 0) && cpu.pc == CALLER,
          "G27b the DSP resume callback is replaced and starts a period");
    check(wav_bytes(capture) == 44 + 384, "G27c the buffer armed last (the frame's, not init's) reaches the sink once");
    call(&cpu, FN_RESUME, 0, 0, 0);
    check(wav_bytes(capture) == 44 + 384, "G27d a period with no new buffer sends nothing");
    call(&cpu, FN_FRAME, 0, 0, 0);
    call(&cpu, FN_RESUME, 0, 0, 0);
    check(wav_bytes(capture) == 44 + 2 * 384, "G27e the next frame's buffer is the next period's");

    call(&cpu, FN_FRAME, 0, 0, 0);
    check(call(&cpu, FN_GET_ADDR, 0, 0, 0) && cpu.gpr[3] == (OUT_BASE & 0x03FFFFE0u),
          "G27f AIGetDMAStartAddr returns the physical address of the buffer armed last, not the one playing");
    call(&cpu, FN_RESUME, 0, 0, 0);
    check(call(&cpu, FN_GET_ADDR, 0, 0, 0) && cpu.gpr[3] == (OUT_BASE & 0x03FFFFE0u),
          "G27g and it stays after a period consumed that buffer");

    const u64 trips = rvlax_hooks_tripwire_count();
    u64 guard_calls = 0;
    u64 guard_violations = 0;
    rvlax_hooks_guard_counts(&guard_calls, &guard_violations);
    call(&cpu, FN_PURE, ARRAY_BASE + 2u * STRIDE, 0, 0);
    mem_write32(&cpu, ARRAY_BASE + 2u * STRIDE + 0x60, 0x11223344u);
    cpu.pc = HOOKS_RETURN_TRAP;
    check(hooks_return(&cpu) && cpu.pc == CALLER, "G28a a pure function runs under a guard that returns to the caller");
    u64 calls_now = 0;
    u64 violations_now = 0;
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    check(rvlax_hooks_tripwire_count() == trips, "G28 a function listed as pure is not a tripwire report");
    check(calls_now == guard_calls + 1u && violations_now == guard_violations,
          "G28b a write inside the voice passed in is no violation and the call is counted");
    call(&cpu, FN_PURE, ARRAY_BASE + 2u * STRIDE, 0, 0);
    mem_write32(&cpu, ARRAY_BASE + 3u * STRIDE + 0x60, 0x55667788u);
    cpu.pc = HOOKS_RETURN_TRAP;
    hooks_return(&cpu);
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    check(violations_now == guard_violations + 1u && rvlax_hooks_guard_last_function() == FN_PURE,
          "G28c a write into another voice is a violation, reported against the pure function");
    call(&cpu, FN_PURE, 0x1234, 0, 0);
    mem_write32(&cpu, ARRAY_BASE + 3u * STRIDE + 0x60, 0x99AABBCCu);
    cpu.pc = HOOKS_RETURN_TRAP;
    hooks_return(&cpu);
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    check(violations_now == guard_violations + 2u,
          "G28d with no voice passed in any write to the array is a violation");
    call(&cpu, FN_PURE, ARRAY_BASE + 2u * STRIDE, 0, 0);
    cpu.pc = HOOKS_RETURN_TRAP;
    hooks_return(&cpu);
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    check(violations_now == guard_violations + 2u, "G28e a pure call that writes nothing is clean");
    for (int leak = 0; leak < 5; leak++)
        call(&cpu, FN_PURE, ARRAY_BASE, 0, 0);
    hooks_drop_returns(0);
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    const u64 before_leak = violations_now;
    call(&cpu, FN_PURE, 0x1234, 0, 0);
    mem_write32(&cpu, ARRAY_BASE + 5u * STRIDE + 0x60, 0x0BADF00Du);
    cpu.pc = HOOKS_RETURN_TRAP;
    hooks_return(&cpu);
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    check(violations_now == before_leak + 1u,
          "G28f returns that were dropped do not leave the guard permanently skipping calls");
    {
        const u32 saved_size = cpu.ram_size;
        rvlax_hooks_guard_counts(&calls_now, &violations_now);
        const u64 violations_base = violations_now;
        u64 skipped = rvlax_hooks_guard_skipped();
        cpu.ram_size = 0x400800u;
        call(&cpu, FN_PURE, ARRAY_BASE, 0, 0);
        cpu.ram_size = saved_size;
        mem_write32(&cpu, ARRAY_BASE + 3u * STRIDE + 0x60, 0x13572468u);
        cpu.pc = HOOKS_RETURN_TRAP;
        hooks_return(&cpu);
        rvlax_hooks_guard_counts(&calls_now, &violations_now);
        check(violations_now == violations_base && rvlax_hooks_guard_skipped() == skipped + 1u,
              "G28g a voice array that is only partly mapped at entry is skipped without a copy");
        skipped = rvlax_hooks_guard_skipped();
        call(&cpu, FN_PURE, ARRAY_BASE, 0, 0);
        mem_write32(&cpu, ARRAY_BASE + 3u * STRIDE + 0x60, 0x24681357u);
        cpu.ram_size = 0x400800u;
        cpu.pc = HOOKS_RETURN_TRAP;
        hooks_return(&cpu);
        cpu.ram_size = saved_size;
        rvlax_hooks_guard_counts(&calls_now, &violations_now);
        check(violations_now == violations_base && cpu.pc == CALLER && rvlax_hooks_guard_skipped() == skipped + 1u,
              "G28h a voice array that is only partly mapped at return is skipped without a comparison");
        skipped = rvlax_hooks_guard_skipped();
        cpu.ram_size = STRIDE;
        call(&cpu, FN_PURE, ARRAY_BASE, 0, 0);
        cpu.ram_size = saved_size;
        check(rvlax_hooks_guard_skipped() == skipped + 1u,
              "G28j a RAM region smaller than the voice array is refused before the mapping lookup");
        call(&cpu, FN_PURE, 0x1234, 0, 0);
        mem_write32(&cpu, ARRAY_BASE + 5u * STRIDE + 0x60, 0x0A0B0C0Du);
        cpu.pc = HOOKS_RETURN_TRAP;
        hooks_return(&cpu);
        rvlax_hooks_guard_counts(&calls_now, &violations_now);
        check(violations_now == violations_base + 1u, "G28i the guard works again once the array is mapped");
    }
    call(&cpu, FN_AXINIT, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips, "G29 a replaced function is not a tripwire report");
    call(&cpu, FN_OUTSIDE, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips, "G30 a call outside the range is not a tripwire report");
    call(&cpu, FN_HELPER, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips + 1u, "G31 an unreplaced, unlisted call inside the range is reported");
    call(&cpu, FN_HELPER, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips + 2u, "G32 every such call is counted (each target is printed once)");
    call(&cpu, FN_RANGE_LAST, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips + 3u, "G33 the last function of the range is inside the range");
    call(&cpu, FN_RANGE_LAST + 0x10, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips + 3u, "G34 the first address after the last function is outside");
    hooks_mark_boundary();
    call(&cpu, FN_HELPER + 4u, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips + 3u, "G35 a resumption in the middle of a function is not a call");

    for (u32 j = 0; j < 96u; j++)
        mem_write16(&cpu, 0x80300000u + 2u * j, (u16)(100u * j));
    const u32 area = ARRAY_BASE + 0x40u;
    mem_write16(&cpu, area + 0x08u, 2);
    mem_write32(&cpu, area + 0x0Cu, 1);
    mem_write16(&cpu, area + 0x10u, 1);
    mem_write16(&cpu, area + 0x14u, 0x4000);
    mem_write16(&cpu, area + 0x6Au, 0x8000);
    mem_write16(&cpu, area + 0x70u, 0x000A);
    mem_write16(&cpu, area + 0x9Eu, 0x0800);
    mem_write32(&cpu, area + 0x76u, 0x180000u + 199u);
    mem_write32(&cpu, area + 0x7Au, 0x180000u);
    mem_write32(&cpu, ARRAY_BASE + 0x30u, 1);
    g_called_count = 0;
    call(&cpu, FN_FRAME, 0, 0, 0);
    const u32 sounded = g_called_count ? g_called_arg0[g_called_count - 1u] : 0;
    bool voiced = g_called_count == 1 && g_called[0] == FN_AI_INIT;
    for (u32 j = 0; j < 96u; j++)
        voiced =
            voiced && mem_read16(&cpu, sounded + 4u * j + 2u) == 50u * j && mem_read16(&cpu, sounded + 4u * j) == 0;
    check(voiced && mem_read32(&cpu, area + 0x7Au) == 0x180000u + 96u && mem_read32(&cpu, ARRAY_BASE + 0x30u) == 0,
          "G35b a frame through the hooks plays an owned voice from guest memory and writes its address back");
    call(&cpu, FN_FRAME, 0, 0, 0);
    check(call(&cpu, FN_AXQUIT, 0, 0, 0), "G36 AXQuit is replaced");
    check(g_timers_due == TIMERS_NO_DEADLINE, "G37 quit stops the DMA through the AI function and the clock stops");
    check(call(&cpu, FN_ACQUIRE, 5, 0, 0) && cpu.gpr[3] == 0, "G38 acquire returns 0 after quit");

    call(&cpu, FN_RESUME, 0, 0, 0);
    audio_sink_finish();
    check(wav_bytes(capture) == 44 + 3 * 384, "G39 after quit nothing more is sent, and the capture is closed");
    unlink(capture);
    free(map.entries);
    unlink(g_layout_path);
    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("rvlax glue test: all checks passed\n");
    return 0;
}
