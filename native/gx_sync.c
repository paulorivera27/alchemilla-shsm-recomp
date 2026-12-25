// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_sync.h"

#include "events.h"
#include "gxfifo.h"
#include "state_io.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define BREAK_PENDING_MAX 4u
#define FIFO_OBJECT_MAX 64u
#define BURST 32u

enum {
    CALL_SET_CPU_FIFO,
    CALL_SET_GP_FIFO,
    CALL_SAVE_CPU_FIFO,
    CALL_GET_GP_STATUS,
    CALL_ENABLE_BREAK,
    CALL_DISABLE_BREAK,
    CALL_SET_DRAW_SYNC,
    CALL_READ_DRAW_SYNC,
    CALL_DRAW_DONE,
    CALL_ABORT_FRAME,
    CALL_KINDS
};

static GxSyncFifoLayout g_fifo;
static u32 g_break_slot;
static u32 g_sync_slot;
static u32 g_done_slot;
static u32 g_break_pending[BREAK_PENDING_MAX];
static u32 g_break_pending_count;
static u16 g_token;
static bool g_cpu_attached;
static u8 g_cpu_fifo[FIFO_OBJECT_MAX];
static u64 g_bytes_at_attach;
static u64 g_calls[CALL_KINDS];
static void (*g_check)(CPUState* cpu, const char* name);
static GxDecodeOps g_ops;

/** Returns the big-endian word at offset of the recorded CPU FIFO object. */
static u32 fifo_word(u32 offset) {
    const u8* p = g_cpu_fifo + offset;
    return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

/** Stores a big-endian word at offset of the recorded CPU FIFO object. */
static void set_fifo_word(u32 offset, u32 value) {
    u8* p = g_cpu_fifo + offset;
    p[0] = (u8)(value >> 24);
    p[1] = (u8)(value >> 16);
    p[2] = (u8)(value >> 8);
    p[3] = (u8)value;
}

/** Runs the check set with gx_sync_set_check, if any. */
static void run_check(CPUState* cpu, const char* name) {
    if (g_check)
        g_check(cpu, name);
}

/** Returns to the caller of a replaced function without touching the return register. */
static bool done(CPUState* cpu) {
    cpu->pc = cpu->lr;
    return true;
}

/** Drops every queued break point callback that has not run. */
static void drop_break_points(void) {
    for (u32 i = 0; i < g_break_pending_count; i++)
        events_cancel(g_break_pending[i]);
    g_break_pending_count = 0;
}

/** GXSetCPUFifo: records a copy of the FIFO object and the pipe byte count, or detaches for a null object. */
static bool set_cpu_fifo(CPUState* cpu) {
    g_calls[CALL_SET_CPU_FIFO]++;
    const u32 object = hook_arg(cpu, 0);
    g_cpu_attached = object != 0;
    if (g_cpu_attached) {
        for (u32 i = 0; i < g_fifo.object_size; i++)
            g_cpu_fifo[i] = mem_read8(cpu, object + i);
        g_bytes_at_attach = gxfifo_bytes();
    }
    return done(cpu);
}

/** GXSetGPFifo: nothing to set up; the bytes are consumed as they are written. */
static bool set_gp_fifo(CPUState* cpu) {
    g_calls[CALL_SET_GP_FIFO]++;
    return done(cpu);
}

/** GXSaveCPUFifo: writes the recorded object back as an empty FIFO at the current write position; 0 when detached. */
static bool save_cpu_fifo(CPUState* cpu) {
    g_calls[CALL_SAVE_CPU_FIFO]++;
    if (!g_cpu_attached) {
        hook_return(cpu, 0);
        return true;
    }
    const u32 object = hook_arg(cpu, 0);
    for (u32 i = 0; i < g_fifo.object_size; i++)
        mem_write8(cpu, object + i, g_cpu_fifo[i]);
    const u32 base = fifo_word(g_fifo.base);
    const u32 size = fifo_word(g_fifo.size);
    const u32 start = fifo_word(g_fifo.write);
    u32 position = start;
    if (size) {
        const u64 written = (gxfifo_bytes() - g_bytes_at_attach) / BURST * BURST;
        position = base + (u32)(((u64)(start - base) + written) % size);
    }
    mem_write32(cpu, object + g_fifo.read, position);
    mem_write32(cpu, object + g_fifo.write, position);
    mem_write32(cpu, object + g_fifo.count, 0);
    hook_return(cpu, 1);
    return true;
}

/** GXGetGPStatus: reports an idle, empty FIFO with no break point. */
static bool get_gp_status(CPUState* cpu) {
    g_calls[CALL_GET_GP_STATUS]++;
    const u8 status[5] = {0, 1, 1, 1, 0};
    for (u32 i = 0; i < 5; i++)
        mem_write8(cpu, hook_arg(cpu, i), status[i]);
    return done(cpu);
}

/**
 * GXEnableBreakPt: waits for the decoder when it has its own thread, then queues the registered break point callback
 * and records it for GXDisableBreakPt.
 */
static bool enable_break_point(CPUState* cpu) {
    g_calls[CALL_ENABLE_BREAK]++;
    if (g_ops.wait)
        g_ops.wait();
    const u32 callback = mem_read32(cpu, g_break_slot);
    if (callback) {
        bool known = false;
        for (u32 i = 0; i < g_break_pending_count; i++)
            known = known || g_break_pending[i] == callback;
        if (!known) {
            if (g_break_pending_count == BREAK_PENDING_MAX) {
                fprintf(stderr, "[gx] more than %u break point callbacks in use, the oldest is no longer cancelled\n",
                        BREAK_PENDING_MAX);
                memmove(g_break_pending, g_break_pending + 1, (BREAK_PENDING_MAX - 1u) * sizeof(u32));
                g_break_pending_count--;
            }
            g_break_pending[g_break_pending_count++] = callback;
        }
        events_post(callback, NULL, 0);
    }
    return done(cpu);
}

/** GXDisableBreakPt: drops the queued break point callbacks that have not run. */
static bool disable_break_point(CPUState* cpu) {
    g_calls[CALL_DISABLE_BREAK]++;
    drop_break_points();
    return done(cpu);
}

/**
 * GXSetDrawSync: runs the check, records the token, sends it to the decoder when it has its own thread and queues the
 * draw-sync callback with it.
 */
static bool set_draw_sync(CPUState* cpu) {
    g_calls[CALL_SET_DRAW_SYNC]++;
    run_check(cpu, "GXSetDrawSync");
    g_token = (u16)hook_arg(cpu, 0);
    if (g_ops.send_token)
        g_ops.send_token(g_token);
    const u32 argument = g_token;
    events_post(mem_read32(cpu, g_sync_slot), &argument, 1);
    return done(cpu);
}

/**
 * GXReadDrawSync: returns the last token, which is always reached when the commands are decoded at the present; with
 * the decoder on its own thread, the token the decoder has reached.
 */
static bool read_draw_sync(CPUState* cpu) {
    g_calls[CALL_READ_DRAW_SYNC]++;
    hook_return(cpu, g_ops.token ? g_ops.token(g_token) : g_token);
    return true;
}

/**
 * GXDrawDone: runs the check, waits for the decoder when it has its own thread, queues the draw-done callback when one
 * is set and returns.
 */
static bool draw_done(CPUState* cpu) {
    g_calls[CALL_DRAW_DONE]++;
    run_check(cpu, "GXDrawDone");
    if (g_ops.wait)
        g_ops.wait();
    events_post(mem_read32(cpu, g_done_slot), NULL, 0);
    return done(cpu);
}

/** GXAbortFrame: drops the queued break point callbacks and empties the CPU FIFO back to its base. */
static bool abort_frame(CPUState* cpu) {
    g_calls[CALL_ABORT_FRAME]++;
    run_check(cpu, "GXAbortFrame");
    drop_break_points();
    if (g_cpu_attached) {
        set_fifo_word(g_fifo.write, fifo_word(g_fifo.base));
        g_bytes_at_attach = gxfifo_bytes();
    }
    return done(cpu);
}

static const GxSyncHook kHooks[CALL_KINDS] = {
    [CALL_SET_CPU_FIFO] = {"GXSetCPUFifo", set_cpu_fifo},
    [CALL_SET_GP_FIFO] = {"GXSetGPFifo", set_gp_fifo},
    [CALL_SAVE_CPU_FIFO] = {"GXSaveCPUFifo", save_cpu_fifo},
    [CALL_GET_GP_STATUS] = {"GXGetGPStatus", get_gp_status},
    [CALL_ENABLE_BREAK] = {"GXEnableBreakPt", enable_break_point},
    [CALL_DISABLE_BREAK] = {"GXDisableBreakPt", disable_break_point},
    [CALL_SET_DRAW_SYNC] = {"GXSetDrawSync", set_draw_sync},
    [CALL_READ_DRAW_SYNC] = {"GXReadDrawSync", read_draw_sync},
    [CALL_DRAW_DONE] = {"GXDrawDone", draw_done},
    [CALL_ABORT_FRAME] = {"GXAbortFrame", abort_frame},
};

bool gx_sync_init(const SymMap* map, const GxSyncFifoLayout* fifo) {
    memset(g_calls, 0, sizeof g_calls);
    g_break_pending_count = 0;
    g_token = 0;
    g_cpu_attached = false;
    g_check = NULL;
    if (!fifo || fifo->object_size < 4u || fifo->object_size > FIFO_OBJECT_MAX || fifo->object_size % 4u ||
        fifo->base + 4u > fifo->object_size || fifo->size + 4u > fifo->object_size ||
        fifo->read + 4u > fifo->object_size || fifo->write + 4u > fifo->object_size ||
        fifo->count + 4u > fifo->object_size) {
        fprintf(stderr,
                "[gx] the FIFO object layout is missing or does not fit; native GX synchronisation not set up\n");
        return false;
    }
    g_fifo = *fifo;
    struct {
        const char* name;
        u32* address;
    } slots[] = {{"gx_break_callback", &g_break_slot},
                 {"gx_draw_sync_callback", &g_sync_slot},
                 {"gx_draw_done_callback", &g_done_slot}};
    bool ok = true;
    for (u32 i = 0; i < sizeof slots / sizeof slots[0]; i++) {
        *slots[i].address = sym_map_address_of(map, slots[i].name);
        if (!*slots[i].address) {
            fprintf(stderr, "[gx] %s is not in the map; native GX synchronisation not set up\n", slots[i].name);
            ok = false;
        }
    }
    return ok;
}

const GxSyncHook* gx_sync_hooks(u32* count) {
    *count = CALL_KINDS;
    return kHooks;
}

void gx_sync_set_check(void (*check)(CPUState* cpu, const char* name)) {
    g_check = check;
}

void gx_sync_set_decode(const GxDecodeOps* ops) {
    g_ops = *ops;
}

void gx_sync_flush(void) {
    if (g_ops.flush)
        g_ops.flush();
}

void gx_sync_report(void) {
    printf("GX sync       :");
    for (u32 i = 0; i < CALL_KINDS; i++)
        printf(" %s=%" PRIu64, kHooks[i].name, g_calls[i]);
    printf("\n");
}

void gx_sync_state(StateIo* io) {
    state_begin(io, "gx-sync", 1);
    STATE_VALUE(io, g_break_pending);
    STATE_VALUE(io, g_break_pending_count);
    if (g_break_pending_count > BREAK_PENDING_MAX)
        state_fail(io);
    STATE_VALUE(io, g_token);
    STATE_VALUE(io, g_cpu_attached);
    STATE_VALUE(io, g_cpu_fifo);
    STATE_VALUE(io, g_bytes_at_attach);
    state_end(io);
}
