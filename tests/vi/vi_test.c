// SPDX-License-Identifier: GPL-3.0-or-later
#include "hooks.h"
#include "sym_map.h"
#include "timers.h"
#include "vi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_WAKEUP 0x80100000u
#define FAKE_VI_INIT 0x80100100u
#define FAKE_UNMASK 0x80100600u
#define FAKE_COUNT 0x80200000u
#define FAKE_QUEUE 0x80200010u
#define FAKE_PRE_SLOT 0x80200020u
#define FAKE_POST_SLOT 0x80200024u
#define FAKE_CALLER 0x80100400u
#define FAKE_STACK 0x80300000u
#define FAKE_MODE 0x80210000u
#define FAKE_UNMAPPED 0x70000000u
#define AT_TV_MODE 0x10u
#define AT_FB_WIDTH 0x22u
#define AT_EFB_HEIGHT 0x30u
#define START_TB 1000ull

enum { CONFIGURE, NEXT_FIELD, CURRENT_LINE, SCAN_MODE };

static int g_failures;
static u32 g_configured;
static u32 g_tv_mode;
static u32 g_width;
static u32 g_height;
static const ViHook* g_hooks;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

/** Records the mode the native video functions pass on. */
static void configured(u32 tv_mode, u32 fb_width, u32 efb_height) {
    g_configured++;
    g_tv_mode = tv_mode;
    g_width = fb_width;
    g_height = efb_height;
}

static void add(SymMap* map, u32 address, const char* name) {
    SymMapEntry* e = &map->entries[map->count++];
    e->address = address;
    e->size = 4;
    snprintf(e->name, sizeof(e->name), "%s", name);
}

/** Returns the timebase n retrace periods after START_TB. */
static u64 retrace_at(u64 n) {
    return START_TB + n * TIMERS_TIMEBASE_HZ * 1001ull / 60000ull;
}

/** Calls one hook at tb with r3 = argument; returns r3 and sets handled to whether the game's function is skipped. */
static u32 call(CPUState* cpu, u32 which, u64 tb, u32 argument, bool* handled) {
    cpu->timebase = tb;
    cpu->lr = FAKE_CALLER;
    cpu->pc = 0;
    cpu->gpr[3] = argument;
    *handled = g_hooks[which].fn(cpu);
    if (*handled)
        check(cpu->pc == FAKE_CALLER, "a replaced function returns to its caller");
    return cpu->gpr[3];
}

/** Writes a render mode object at the made-up offsets. */
static void write_mode(CPUState* cpu, u32 tv_mode, u16 width, u16 height) {
    mem_write32(cpu, FAKE_MODE + AT_TV_MODE, tv_mode);
    mem_write16(cpu, FAKE_MODE + AT_FB_WIDTH, width);
    mem_write16(cpu, FAKE_MODE + AT_EFB_HEIGHT, height);
}

/** Configures one render mode and checks that the game's function still runs. */
static void configure(CPUState* cpu, u32 tv_mode, u16 width, u16 height) {
    bool handled = true;
    write_mode(cpu, tv_mode, width, height);
    const u32 r3 = call(cpu, CONFIGURE, START_TB, FAKE_MODE, &handled);
    check(!handled && r3 == FAKE_MODE, "VIConfigure lets the game's function run with its argument");
}

static u32 ask(CPUState* cpu, u32 which, u64 tb) {
    bool handled = false;
    const u32 value = call(cpu, which, tb, 0, &handled);
    check(handled, "a getter replaces the game's function");
    return value;
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    SymMap map = {0};
    map.capacity = 16;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    add(&map, FAKE_WAKEUP, "OSWakeupThread");
    add(&map, FAKE_VI_INIT, "VIInit");
    add(&map, FAKE_UNMASK, "__OSUnmaskInterrupts");
    add(&map, FAKE_COUNT, "vi_retrace_count");
    add(&map, FAKE_QUEUE, "vi_retrace_queue");
    add(&map, FAKE_PRE_SLOT, "vi_pre_retrace_callback");
    add(&map, FAKE_POST_SLOT, "vi_post_retrace_callback");
    hooks_init(&map);
    timers_hooks_init(&map);
    check(timers_watch_vi_init(&map), "VIInit is watched");

    const ViRenderModeLayout layout = {AT_TV_MODE, AT_FB_WIDTH, AT_EFB_HEIGHT};
    vi_native_init(&layout, configured);
    u32 count = 0;
    g_hooks = vi_native_hooks(&count);
    check(count == 4 && strcmp(g_hooks[CONFIGURE].name, "VIConfigure") == 0 &&
              strcmp(g_hooks[NEXT_FIELD].name, "VIGetNextField") == 0 &&
              strcmp(g_hooks[CURRENT_LINE].name, "VIGetCurrentLine") == 0 &&
              strcmp(g_hooks[SCAN_MODE].name, "VIGetScanMode") == 0,
          "the four video functions are listed");

    u64 periods = 7;
    u64 into = 7;
    u64 length = 7;
    check(!timers_retrace_phase(START_TB, &periods, &into, &length) && periods == 7 && into == 7 && length == 7,
          "there is no phase before the tick starts");
    check(ask(&cpu, NEXT_FIELD, START_TB) == 1, "the next field is 1 before the tick starts");
    check(ask(&cpu, CURRENT_LINE, START_TB + 5000u) == 0, "the line is 0 before the tick starts");
    check(ask(&cpu, SCAN_MODE, START_TB) == 0, "the scan mode is interlaced before any configure");

    cpu.timebase = START_TB;
    cpu.lr = FAKE_CALLER;
    cpu.gpr[1] = FAKE_STACK;
    check(!hooks_dispatch(&cpu, FAKE_VI_INIT), "VIInit runs");
    cpu.pc = cpu.lr;
    check(hooks_return(&cpu), "the VIInit return is watched");

    for (u64 n = 1; n <= 5; n++) {
        check(timers_retrace_phase(retrace_at(n), &periods, &into, &length) && periods == n && into == 0 &&
                  length == retrace_at(n + 1) - retrace_at(n),
              "a retrace slot starts a period");
        check(timers_retrace_phase(retrace_at(n) - 1u, &periods, &into, &length) && periods == n - 1 &&
                  into == length - 1u,
              "the tick before a slot ends the period before");
    }

    check(ask(&cpu, NEXT_FIELD, retrace_at(0)) == 1, "the next field in period 0 is 1");
    check(ask(&cpu, NEXT_FIELD, retrace_at(1) - 1u) == 1, "the field holds to the end of the period");
    check(ask(&cpu, NEXT_FIELD, retrace_at(1)) == 0, "the field alternates with each period");
    check(ask(&cpu, NEXT_FIELD, retrace_at(2)) == 1, "the field alternates back");

    const u64 half = retrace_at(2) + (retrace_at(3) - retrace_at(2)) / 2u + 1u;
    check(ask(&cpu, CURRENT_LINE, retrace_at(2)) == 0, "a period starts at line 0");
    check(ask(&cpu, CURRENT_LINE, half) == 131, "half a field is line 131");
    check(ask(&cpu, CURRENT_LINE, retrace_at(3) - 1u) == 262, "a field ends at line 262");

    configure(&cpu, 6, 608, 448);
    check(g_configured == 1 && g_tv_mode == 6 && g_width == 608 && g_height == 448, "the mode is passed on");
    check(ask(&cpu, SCAN_MODE, START_TB) == 2, "the scan mode follows the configured mode");
    check(ask(&cpu, CURRENT_LINE, half) == 262, "half a progressive frame is line 262");
    check(ask(&cpu, CURRENT_LINE, retrace_at(3) - 1u) == 524, "a progressive frame ends at line 524");

    configure(&cpu, 1, 640, 528);
    check(g_configured == 2 && ask(&cpu, SCAN_MODE, START_TB) == 1, "the largest frame buffer is passed on");

    configure(&cpu, 3, 640, 480);
    configure(&cpu, 0, 0, 480);
    configure(&cpu, 0, 641, 480);
    configure(&cpu, 0, 640, 0);
    configure(&cpu, 0, 640, 529);
    bool handled = true;
    call(&cpu, CONFIGURE, START_TB, FAKE_UNMAPPED, &handled);
    check(!handled, "an unreadable mode still reaches the game's function");
    check(g_configured == 2 && ask(&cpu, SCAN_MODE, START_TB) == 1, "unusable modes change nothing");

    vi_native_init(&layout, NULL);
    configure(&cpu, 2, 640, 480);
    check(g_configured == 2 && ask(&cpu, SCAN_MODE, START_TB) == 2, "a mode is noted with no receiver");
    vi_native_report();

    free(map.entries);
    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "%d failures\n", g_failures);
        return 1;
    }
    printf("vi tests passed\n");
    return 0;
}
