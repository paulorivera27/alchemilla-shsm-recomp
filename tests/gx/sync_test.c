// SPDX-License-Identifier: GPL-3.0-or-later
#include "events.h"
#include "gx_sync.h"
#include "gxfifo.h"
#include "hooks.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_BREAK_SLOT 0x80200000u
#define FAKE_SYNC_SLOT 0x80200004u
#define FAKE_DONE_SLOT 0x8020000cu
#define FAKE_BREAK_CB 0x80100000u
#define FAKE_SYNC_CB 0x80100100u
#define FAKE_DONE_CB 0x80100200u
#define FAKE_OTHER 0x80100300u
#define FAKE_CALLER 0x80100400u
#define FAKE_STACK 0x80300000u
#define FAKE_FIFO 0x80210000u
#define FAKE_SAVED 0x80210100u
#define FAKE_STATUS 0x80210200u
#define FAKE_FIFO_RAM 0x80400000u
#define FIFO_SIZE 0x100u
#define WGPIPE 0xCC008000u
#define PI_FIFO_BASE 0xCC00300Cu
#define CALLS_MAX 8u

static u32 g_calls[CALLS_MAX];
static u32 g_first_arg[CALLS_MAX];
static u32 g_argc[CALLS_MAX];
static u32 g_call_count;
static u32 g_checks;
static const char* g_check_name;
static u64 g_sink_bytes;
static u32 g_waits;
static u32 g_flushes;
static u32 g_token_asked;
static u32 g_token_sent;
static u32 g_tokens_sent;

/** Records each delivered callback instead of running guest code. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    if (g_call_count < CALLS_MAX) {
        g_calls[g_call_count] = fn;
        g_first_arg[g_call_count] = argc ? args[0] : 0;
        g_argc[g_call_count] = argc;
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

/** Counts the check calls and keeps the last name. */
static void count_check(CPUState* cpu, const char* name) {
    (void)cpu;
    g_checks++;
    g_check_name = name;
}

/** Counts a decoder wait. */
static void count_wait(void) {
    g_waits++;
}

/** Counts a hand-over to the decoder. */
static void count_flush(void) {
    g_flushes++;
}

/** Answers a token read as a decoder two tokens behind would, recording the token the game set. */
static u32 trailing_token(u32 last_set) {
    g_token_asked = last_set;
    return last_set - 2u;
}

/** Records a token sent to the decoder. */
static void record_token(u32 token) {
    g_token_sent = token;
    g_tokens_sent++;
}

/** Counts the bytes the pipe sink receives. */
static void count_sink(void* user, const u8* data, u32 size) {
    (void)user;
    (void)data;
    g_sink_bytes += size;
}

/** Returns the handler for name. */
static HookFilterFn find(const char* name) {
    u32 count = 0;
    const GxSyncHook* hooks = gx_sync_hooks(&count);
    for (u32 i = 0; i < count; i++)
        if (strcmp(hooks[i].name, name) == 0)
            return hooks[i].fn;
    return NULL;
}

/** Calls the named replacement with up to five arguments; checks that it returned to the caller. */
static u32 call(CPUState* cpu, const char* name, u32 a0, u32 a1, u32 a2, u32 a3, u32 a4) {
    HookFilterFn fn = find(name);
    check(fn != NULL, name);
    if (!fn)
        return 0;
    cpu->gpr[3] = a0;
    cpu->gpr[4] = a1;
    cpu->gpr[5] = a2;
    cpu->gpr[6] = a3;
    cpu->gpr[7] = a4;
    cpu->lr = FAKE_CALLER;
    cpu->pc = 0;
    check(fn(cpu), "a replacement never lets the original run");
    check(cpu->pc == FAKE_CALLER, "a replacement returns to the caller");
    return cpu->gpr[3];
}

/** Stores n words to the write-gather pipe. */
static void pipe_words(CPUState* cpu, u32 n) {
    for (u32 i = 0; i < n; i++)
        check(gxfifo_write(cpu, WGPIPE, 0, 4), "the pipe takes a store in sink-only mode");
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    SymMap map = {0};
    map.capacity = 8;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    test_sym_add(&map, FAKE_BREAK_SLOT, 4, "gx_break_callback");
    test_sym_add(&map, FAKE_SYNC_SLOT, 4, "gx_draw_sync_callback");
    test_sym_add(&map, FAKE_DONE_SLOT, 4, "gx_draw_done_callback");
    events_set_runner(record_call);
    const GxSyncFifoLayout layout = {0x30, 0x04, 0x0c, 0x20, 0x24, 0x28};

    GxSyncFifoLayout bad = layout;
    bad.count = 0x2e;
    check(!gx_sync_init(&map, &bad), "a FIFO word past the object is refused");
    bad = layout;
    bad.object_size = 0x44;
    check(!gx_sync_init(&map, &bad), "an object above 64 bytes is refused");
    check(!gx_sync_init(&map, NULL), "no layout is refused");
    SymMap partial = {0};
    partial.capacity = 4;
    partial.entries = (SymMapEntry*)calloc(partial.capacity, sizeof(SymMapEntry));
    test_sym_add(&partial, FAKE_BREAK_SLOT, 4, "gx_break_callback");
    check(!gx_sync_init(&partial, &layout), "a missing slot name is refused");
    check(gx_sync_init(&map, &layout), "a complete map and layout are accepted");
    u32 count = 0;
    gx_sync_hooks(&count);
    check(count == 10, "ten functions are replaced");

    mem_write32(&cpu, FAKE_BREAK_SLOT, 0);
    call(&cpu, "GXEnableBreakPt", 0, 0, 0, 0, 0);
    check(!events_pending(), "an empty break point slot queues nothing");
    mem_write32(&cpu, FAKE_BREAK_SLOT, FAKE_BREAK_CB);
    call(&cpu, "GXEnableBreakPt", 0, 0, 0, 0, 0);
    check(deliver(&cpu) == 1 && g_calls[0] == FAKE_BREAK_CB, "enable queues the break point callback once");
    call(&cpu, "GXEnableBreakPt", 0, 0, 0, 0, 0);
    events_post(FAKE_OTHER, NULL, 0);
    call(&cpu, "GXDisableBreakPt", 0, 0, 0, 0, 0);
    check(deliver(&cpu) == 1 && g_calls[0] == FAKE_OTHER, "disable drops only the break point callback");
    call(&cpu, "GXEnableBreakPt", 0, 0, 0, 0, 0);
    call(&cpu, "GXAbortFrame", 0, 0, 0, 0, 0);
    check(deliver(&cpu) == 0, "abort drops the queued break point callback");
    for (u32 i = 0; i < 5; i++) {
        mem_write32(&cpu, FAKE_BREAK_SLOT, FAKE_BREAK_CB + 0x10u * i);
        call(&cpu, "GXEnableBreakPt", 0, 0, 0, 0, 0);
    }
    check(deliver(&cpu) == 5, "five distinct break point callbacks are each queued");
    for (u32 i = 0; i < 5; i++) {
        mem_write32(&cpu, FAKE_BREAK_SLOT, FAKE_BREAK_CB + 0x10u * i);
        call(&cpu, "GXEnableBreakPt", 0, 0, 0, 0, 0);
    }
    call(&cpu, "GXDisableBreakPt", 0, 0, 0, 0, 0);
    check(deliver(&cpu) == 1 && g_calls[0] == FAKE_BREAK_CB,
          "past four callbacks the oldest is no longer cancelled, the newer ones are");

    check(call(&cpu, "GXReadDrawSync", 0, 0, 0, 0, 0) == 0, "the token is 0 before any is set");
    mem_write32(&cpu, FAKE_SYNC_SLOT, 0);
    call(&cpu, "GXSetDrawSync", 3, 0, 0, 0, 0);
    check(call(&cpu, "GXReadDrawSync", 0, 0, 0, 0, 0) == 3, "a draw sync without a check still records the token");
    gx_sync_set_check(count_check);
    call(&cpu, "GXSetDrawSync", 0x10007u, 0, 0, 0, 0);
    check(g_checks == 1 && strcmp(g_check_name, "GXSetDrawSync") == 0, "GXSetDrawSync runs the check");
    check(!events_pending(), "no draw-sync callback is queued without one");
    check(call(&cpu, "GXReadDrawSync", 0, 0, 0, 0, 0) == 7, "the token is read back, 16 bits wide");
    mem_write32(&cpu, FAKE_SYNC_SLOT, FAKE_SYNC_CB);
    call(&cpu, "GXSetDrawSync", 9, 0, 0, 0, 0);
    check(deliver(&cpu) == 1 && g_calls[0] == FAKE_SYNC_CB && g_argc[0] == 1 && g_first_arg[0] == 9,
          "the draw-sync callback is queued with the token");

    u8* before = (u8*)malloc(cpu.ram_size);
    if (!before)
        return 2;
    memset(cpu.ram, 0x5A, cpu.ram_size);
    mem_write32(&cpu, FAKE_DONE_SLOT, 0);
    memcpy(before, cpu.ram, cpu.ram_size);
    call(&cpu, "GXDrawDone", 0, 0, 0, 0, 0);
    check(!events_pending(), "draw done without a callback queues nothing");
    check(memcmp(before, cpu.ram, cpu.ram_size) == 0, "draw done without a callback writes nothing to guest memory");
    check(strcmp(g_check_name, "GXDrawDone") == 0, "GXDrawDone runs the check");
    mem_write32(&cpu, FAKE_DONE_SLOT, FAKE_DONE_CB);
    memcpy(before, cpu.ram, cpu.ram_size);
    call(&cpu, "GXDrawDone", 0, 0, 0, 0, 0);
    check(memcmp(before, cpu.ram, cpu.ram_size) == 0, "draw done with a callback writes nothing to guest memory");
    free(before);
    memset(cpu.ram, 0, cpu.ram_size);
    check(deliver(&cpu) == 1 && g_calls[0] == FAKE_DONE_CB, "draw done queues the draw-done callback");

    for (u32 i = 0; i < 5; i++)
        mem_write8(&cpu, FAKE_STATUS + i, 0xAA);
    call(&cpu, "GXGetGPStatus", FAKE_STATUS, FAKE_STATUS + 1, FAKE_STATUS + 2, FAKE_STATUS + 3, FAKE_STATUS + 4);
    check(mem_read8(&cpu, FAKE_STATUS) == 0 && mem_read8(&cpu, FAKE_STATUS + 1) == 1 &&
              mem_read8(&cpu, FAKE_STATUS + 2) == 1 && mem_read8(&cpu, FAKE_STATUS + 3) == 1 &&
              mem_read8(&cpu, FAKE_STATUS + 4) == 0,
          "the status is idle and empty with no break point");

    gxfifo_enable(count_sink, NULL);
    gxfifo_sink_only();
    check(!gxfifo_write(&cpu, PI_FIFO_BASE, FAKE_FIFO_RAM, 4), "sink-only leaves the PI FIFO registers alone");
    u64 unused = 0;
    check(!gxfifo_read(PI_FIFO_BASE, 4, &unused), "sink-only reads no PI FIFO register");

    check(call(&cpu, "GXSaveCPUFifo", FAKE_SAVED, 0, 0, 0, 0) == 0, "save returns 0 with no CPU FIFO attached");
    for (u32 i = 0; i < 0x30; i += 4)
        mem_write32(&cpu, FAKE_FIFO + i, 0x11110000u + i);
    mem_write32(&cpu, FAKE_FIFO + 0x04, FAKE_FIFO_RAM);
    mem_write32(&cpu, FAKE_FIFO + 0x0c, FIFO_SIZE);
    mem_write32(&cpu, FAKE_FIFO + 0x24, FAKE_FIFO_RAM + 0x40);
    call(&cpu, "GXSetGPFifo", FAKE_FIFO, 0, 0, 0, 0);
    call(&cpu, "GXSetCPUFifo", FAKE_FIFO, 0, 0, 0, 0);
    mem_write32(&cpu, FAKE_FIFO + 0x10, 0xDEADBEEFu);
    pipe_words(&cpu, 7);
    check(g_sink_bytes == 28, "sink-only still passes every pipe store to the sink");
    check(call(&cpu, "GXSaveCPUFifo", FAKE_SAVED, 0, 0, 0, 0) == 1, "save returns 1 with a CPU FIFO attached");
    check(mem_read32(&cpu, FAKE_SAVED + 0x10) == 0x11110010u, "save writes the copy recorded when it was attached");
    check(mem_read32(&cpu, FAKE_SAVED + 0x2c) == 0x1111002cu, "save writes the whole object");
    check(mem_read32(&cpu, FAKE_SAVED + 0x24) == FAKE_FIFO_RAM + 0x40, "a part burst does not move the write pointer");
    check(mem_read32(&cpu, FAKE_SAVED + 0x20) == mem_read32(&cpu, FAKE_SAVED + 0x24), "the read pointer equals it");
    check(mem_read32(&cpu, FAKE_SAVED + 0x28) == 0, "the count is 0");
    pipe_words(&cpu, 1);
    call(&cpu, "GXSaveCPUFifo", FAKE_SAVED, 0, 0, 0, 0);
    check(mem_read32(&cpu, FAKE_SAVED + 0x24) == FAKE_FIFO_RAM + 0x60, "a full burst moves the write pointer");
    pipe_words(&cpu, 8 * 6);
    call(&cpu, "GXSaveCPUFifo", FAKE_SAVED, 0, 0, 0, 0);
    check(mem_read32(&cpu, FAKE_SAVED + 0x24) == FAKE_FIFO_RAM + 0x20, "the write pointer wraps at the FIFO size");
    check(mem_read32(&cpu, FAKE_FIFO_RAM) == 0 && mem_read32(&cpu, FAKE_FIFO_RAM + 0x40) == 0,
          "sink-only writes no burst to memory");
    call(&cpu, "GXAbortFrame", 0, 0, 0, 0, 0);
    check(strcmp(g_check_name, "GXAbortFrame") == 0, "GXAbortFrame runs the check");
    call(&cpu, "GXSaveCPUFifo", FAKE_SAVED, 0, 0, 0, 0);
    check(mem_read32(&cpu, FAKE_SAVED + 0x24) == FAKE_FIFO_RAM, "abort puts the write position back at the base");
    pipe_words(&cpu, 8);
    call(&cpu, "GXSaveCPUFifo", FAKE_SAVED, 0, 0, 0, 0);
    check(mem_read32(&cpu, FAKE_SAVED + 0x24) == FAKE_FIFO_RAM + 0x20, "bytes after an abort count from the base");
    mem_write32(&cpu, FAKE_FIFO + 0x0c, 0);
    call(&cpu, "GXSetCPUFifo", FAKE_FIFO, 0, 0, 0, 0);
    pipe_words(&cpu, 16);
    call(&cpu, "GXSaveCPUFifo", FAKE_SAVED, 0, 0, 0, 0);
    check(mem_read32(&cpu, FAKE_SAVED + 0x24) == FAKE_FIFO_RAM + 0x40, "a FIFO of size 0 keeps its write pointer");
    call(&cpu, "GXSetCPUFifo", 0, 0, 0, 0, 0);
    check(call(&cpu, "GXSaveCPUFifo", FAKE_SAVED, 0, 0, 0, 0) == 0, "a null object detaches the CPU FIFO");

    gx_sync_flush();
    check(g_flushes == 0, "with no decoder operations a flush does nothing");
    check(g_tokens_sent == 0, "with no decoder operations no token is sent");
    const GxDecodeOps ops = {NULL, count_flush, count_wait, trailing_token, record_token};
    gx_sync_set_decode(&ops);
    mem_write32(&cpu, FAKE_SYNC_SLOT, 0);
    call(&cpu, "GXSetDrawSync", 20, 0, 0, 0, 0);
    check(g_tokens_sent == 1 && g_token_sent == 20, "with a decode thread the token set is sent to the decoder");
    check(call(&cpu, "GXReadDrawSync", 0, 0, 0, 0, 0) == 18 && g_token_asked == 20,
          "with a decode thread the token read is the one the decoder reached, asked with the token set");
    g_waits = 0;
    mem_write32(&cpu, FAKE_DONE_SLOT, 0);
    call(&cpu, "GXDrawDone", 0, 0, 0, 0, 0);
    check(g_waits == 1, "draw done waits for the decoder");
    mem_write32(&cpu, FAKE_BREAK_SLOT, 0);
    call(&cpu, "GXEnableBreakPt", 0, 0, 0, 0, 0);
    check(g_waits == 2, "a break point waits for the decoder");
    gx_sync_flush();
    check(g_flushes == 1, "a flush hands the commands to the decoder");
    const GxDecodeOps none = {NULL, NULL, NULL, NULL, NULL};
    gx_sync_set_decode(&none);
    check(call(&cpu, "GXReadDrawSync", 0, 0, 0, 0, 0) == 20, "without a decode thread the token set is read back");

    free(map.entries);
    free(partial.entries);
    cpu_free(&cpu);
    return test_finish("gx sync test: all checks passed");
}
