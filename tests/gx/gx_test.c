// SPDX-License-Identifier: GPL-3.0-or-later
#include "events.h"
#include "gx.h"
#include "hooks.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>

#define FAKE_ENABLE 0x80100000u
#define FAKE_DISABLE 0x80100100u
#define FAKE_CALLBACK 0x80100200u
#define FAKE_OTHER 0x80100300u
#define FAKE_SET_SYNC 0x80100500u
#define FAKE_READ_SYNC 0x80100600u
#define FAKE_DRAW_DONE 0x80100700u
#define FAKE_DONE_FLAG 0x80200010u
#define FAKE_DONE_CALLBACK 0x80200014u
#define FAKE_GX_DATA_POINTER 0x80200018u
#define FAKE_GX_DATA 0x80200100u
#define FAKE_BP_SENT_NOT 0x16u
#define FAKE_DONE_HANDLER 0x80100800u
#define FAKE_SLOT 0x80200000u
#define FAKE_CALLER 0x80100400u
#define FAKE_STACK 0x80300000u
#define CALLS_MAX 8u
#define WRAP_BATCH 341u

static u32 g_calls[CALLS_MAX];
static u32 g_first_arg[CALLS_MAX];
static u32 g_call_count;
static u32 g_external_writes;

/** Counts writes that fall outside RAM. */
static void count_external_write(CPUState* cpu, u32 ea, u64 value, u8 size) {
    (void)cpu;
    (void)ea;
    (void)value;
    (void)size;
    g_external_writes++;
}

/** Records each delivered callback instead of running guest code. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    if (g_call_count < CALLS_MAX) {
        g_calls[g_call_count] = fn;
        g_first_arg[g_call_count] = argc ? args[0] : 0;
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

/** Calls the filtered function at address, lets the original run and returns from it. */
static void run_hooked(CPUState* cpu, u32 address, const char* what) {
    cpu->lr = FAKE_CALLER;
    cpu->gpr[1] = FAKE_STACK;
    check(!hooks_dispatch(cpu, address), what);
    if (cpu->lr == HOOKS_RETURN_TRAP) {
        cpu->pc = cpu->lr;
        check(hooks_return(cpu), what);
    }
    check(cpu->pc == FAKE_CALLER, what);
}

static int g_sync_calls;
static int g_sync_returns;

/** Counts the return of a hooked draw sync call. */
static void count_draw_sync_return(CPUState* cpu, void* user) {
    (void)cpu;
    (void)user;
    g_sync_returns++;
}

/** Counts a draw sync call and asks for its return. */
static void count_draw_sync(CPUState* cpu) {
    g_sync_calls++;
    check(hooks_after(cpu, count_draw_sync_return, NULL), "the return of GXSetDrawSync can be trapped");
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    SymMap map = {0};
    map.capacity = 16;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    test_sym_add(&map, FAKE_ENABLE, 4, "GXEnableBreakPt");
    test_sym_add(&map, FAKE_DISABLE, 4, "GXDisableBreakPt");
    test_sym_add(&map, FAKE_SLOT, 4, "gx_break_callback");
    test_sym_add(&map, FAKE_SET_SYNC, 4, "GXSetDrawSync");
    test_sym_add(&map, FAKE_READ_SYNC, 4, "GXReadDrawSync");
    test_sym_add(&map, FAKE_DRAW_DONE, 4, "GXDrawDone");
    test_sym_add(&map, FAKE_DONE_FLAG, 4, "gx_draw_done_flag");
    test_sym_add(&map, FAKE_DONE_CALLBACK, 4, "gx_draw_done_callback");
    test_sym_add(&map, FAKE_GX_DATA_POINTER, 4, "gx_data_pointer");
    hooks_init(&map);
    gx_hooks_init(&map, FAKE_BP_SENT_NOT);
    events_set_runner(record_call);

    mem_write32(&cpu, FAKE_SLOT, 0);
    run_hooked(&cpu, FAKE_ENABLE, "enable with an empty slot runs unqueued");
    check(!events_pending() && deliver(&cpu) == 0, "an empty callback slot queues nothing");

    mem_write32(&cpu, FAKE_SLOT, FAKE_CALLBACK);
    run_hooked(&cpu, FAKE_ENABLE, "enable runs");
    check(events_pending(), "enable queues the callback when it returns");
    check(deliver(&cpu) == 1 && g_calls[0] == FAKE_CALLBACK, "exactly one callback is delivered");
    check(deliver(&cpu) == 0, "the callback is not delivered twice");

    run_hooked(&cpu, FAKE_ENABLE, "enable runs again");
    run_hooked(&cpu, FAKE_DISABLE, "disable runs");
    check(!events_pending() && deliver(&cpu) == 0, "disable drops the queued callback");

    run_hooked(&cpu, FAKE_ENABLE, "enable runs before a foreign callback");
    events_post(FAKE_OTHER, NULL, 0);
    run_hooked(&cpu, FAKE_DISABLE, "disable runs with a foreign callback queued");
    check(deliver(&cpu) == 1 && g_calls[0] == FAKE_OTHER, "disable leaves other callbacks queued");

    mem_write32(&cpu, FAKE_SLOT, 0);
    run_hooked(&cpu, FAKE_ENABLE, "enable runs while the slot is cleared");
    check(deliver(&cpu) == 0, "a callback cleared before delivery time is not queued");

    mem_write32(&cpu, FAKE_SLOT, FAKE_CALLBACK);
    run_hooked(&cpu, FAKE_ENABLE, "first enable");
    mem_write32(&cpu, FAKE_SLOT, FAKE_OTHER);
    run_hooked(&cpu, FAKE_ENABLE, "second enable with another callback");
    run_hooked(&cpu, FAKE_DISABLE, "disable after two enables");
    check(!events_pending() && deliver(&cpu) == 0, "disable drops the callbacks of both enables");
    mem_write32(&cpu, FAKE_SLOT, 0);

    cpu.lr = FAKE_CALLER;
    cpu.gpr[1] = FAKE_STACK;
    check(hooks_dispatch(&cpu, FAKE_READ_SYNC) && cpu.pc == FAKE_CALLER && cpu.gpr[3] == 0,
          "GXReadDrawSync returns 0 before any token is set");
    cpu.gpr[3] = 5;
    check(!hooks_dispatch(&cpu, FAKE_SET_SYNC), "GXSetDrawSync with no function given still runs");
    cpu.lr = FAKE_CALLER;
    check(hooks_dispatch(&cpu, FAKE_READ_SYNC) && cpu.gpr[3] == 5, "GXReadDrawSync returns the token just set");
    cpu.gpr[3] = 0x10007u;
    hooks_dispatch(&cpu, FAKE_SET_SYNC);
    cpu.lr = FAKE_CALLER;
    check(hooks_dispatch(&cpu, FAKE_READ_SYNC) && cpu.gpr[3] == 7, "the latest token wins and is 16 bits wide");

    gx_hooks_on_draw_sync(count_draw_sync);
    cpu.gpr[3] = 9;
    run_hooked(&cpu, FAKE_SET_SYNC, "GXSetDrawSync runs with a function given and its return is trapped");
    check(g_sync_calls == 1 && g_sync_returns == 1,
          "the function given runs once per GXSetDrawSync, as does its return");
    gx_hooks_on_draw_sync(NULL);
    cpu.gpr[3] = 9;
    run_hooked(&cpu, FAKE_SET_SYNC, "GXSetDrawSync runs after the function is taken away");
    check(g_sync_calls == 1 && g_sync_returns == 1, "a function taken away is not called");

    mem_write32(&cpu, FAKE_GX_DATA_POINTER, FAKE_GX_DATA);
    mem_write16(&cpu, FAKE_GX_DATA + FAKE_BP_SENT_NOT, 1);
    mem_write8(&cpu, FAKE_DONE_FLAG, 0);
    mem_write32(&cpu, FAKE_DONE_CALLBACK, 0);
    cpu.lr = FAKE_CALLER;
    check(hooks_dispatch(&cpu, FAKE_DRAW_DONE) && cpu.pc == FAKE_CALLER, "GXDrawDone is replaced");
    check(mem_read8(&cpu, FAKE_DONE_FLAG) == 1, "GXDrawDone marks the draw done");
    check(mem_read16(&cpu, FAKE_GX_DATA + FAKE_BP_SENT_NOT) == 0, "GXDrawDone clears the pending-register flag");
    check(!events_pending(), "GXDrawDone queues nothing without a draw-done callback");
    mem_write32(&cpu, FAKE_DONE_CALLBACK, FAKE_DONE_HANDLER);
    cpu.lr = FAKE_CALLER;
    hooks_dispatch(&cpu, FAKE_DRAW_DONE);
    check(deliver(&cpu) == 1 && g_calls[0] == FAKE_DONE_HANDLER, "GXDrawDone queues the draw-done callback once");

    mem_write32(&cpu, FAKE_GX_DATA_POINTER, 0);
    mem_write8(&cpu, FAKE_DONE_FLAG, 0);
    cpu.external_write = count_external_write;
    g_external_writes = 0;
    cpu.lr = FAKE_CALLER;
    check(hooks_dispatch(&cpu, FAKE_DRAW_DONE) && mem_read8(&cpu, FAKE_DONE_FLAG) == 1,
          "GXDrawDone before the graphics state exists still marks the draw done");
    check(g_external_writes == 0, "GXDrawDone with no graphics state writes nothing outside RAM");
    cpu.external_write = NULL;
    deliver(&cpu);

    hooks_init(&map);
    gx_hooks_init(&map, -1);
    mem_write32(&cpu, FAKE_GX_DATA_POINTER, FAKE_GX_DATA);
    mem_write16(&cpu, FAKE_GX_DATA + FAKE_BP_SENT_NOT, 1);
    mem_write16(&cpu, FAKE_GX_DATA, 1);
    cpu.lr = FAKE_CALLER;
    check(hooks_dispatch(&cpu, FAKE_DRAW_DONE) && mem_read16(&cpu, FAKE_GX_DATA + FAKE_BP_SENT_NOT) == 1 &&
              mem_read16(&cpu, FAKE_GX_DATA) == 1,
          "GXDrawDone without the flag offset leaves the graphics state alone");
    deliver(&cpu);

    for (u32 batch = 0; batch < 3u; batch++) {
        for (u32 i = 0; i < WRAP_BATCH; i++)
            events_post(FAKE_OTHER, NULL, 0);
        check(deliver(&cpu) == WRAP_BATCH, "a batch of callbacks is delivered");
    }
    events_post(FAKE_CALLBACK, NULL, 0);
    events_post(FAKE_OTHER, NULL, 0);
    events_post(FAKE_CALLBACK, NULL, 0);
    events_post(FAKE_DONE_HANDLER, NULL, 0);
    check(events_cancel(FAKE_CALLBACK) == 2, "events_cancel reports how many it removed, across the wrap of the queue");
    check(deliver(&cpu) == 2 && g_calls[0] == FAKE_OTHER && g_calls[1] == FAKE_DONE_HANDLER,
          "events_cancel keeps the rest in order across the wrap of the queue");
    check(events_cancel(FAKE_CALLBACK) == 0, "events_cancel on an empty queue removes nothing");

    SymMap partial = {0};
    partial.capacity = 4;
    partial.entries = (SymMapEntry*)calloc(partial.capacity, sizeof(SymMapEntry));
    test_sym_add(&partial, FAKE_READ_SYNC, 4, "GXReadDrawSync");
    test_sym_add(&partial, FAKE_ENABLE, 4, "GXEnableBreakPt");
    test_sym_add(&partial, FAKE_SLOT, 4, "gx_break_callback");
    hooks_init(&partial);
    gx_hooks_init(&partial, FAKE_BP_SENT_NOT);
    cpu.lr = FAKE_CALLER;
    check(!hooks_dispatch(&cpu, FAKE_READ_SYNC), "GXReadDrawSync is not replaced when GXSetDrawSync is missing");
    cpu.lr = FAKE_CALLER;
    check(!hooks_dispatch(&cpu, FAKE_ENABLE) && cpu.lr == FAKE_CALLER,
          "GXEnableBreakPt is not hooked when GXDisableBreakPt is missing");

    SymMap bare = {0};
    bare.capacity = 4;
    bare.entries = (SymMapEntry*)calloc(bare.capacity, sizeof(SymMapEntry));
    test_sym_add(&bare, FAKE_ENABLE, 4, "GXEnableBreakPt");
    hooks_init(&bare);
    gx_hooks_init(&bare, FAKE_BP_SENT_NOT);
    cpu.lr = FAKE_CALLER;
    check(!hooks_dispatch(&cpu, FAKE_ENABLE), "nothing is hooked when the slot name is missing from the map");
    check(cpu.lr == FAKE_CALLER, "an unhooked function is not intercepted");

    free(map.entries);
    free(partial.entries);
    free(bare.entries);
    cpu_free(&cpu);
    return test_finish("gx test: all checks passed");
}
