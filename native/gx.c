// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx.h"

#include "events.h"
#include "hooks.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define BREAK_PENDING_MAX 4u

typedef enum SyncKind {
    SYNC_FLUSH,
    SYNC_DRAW_DONE,
    SYNC_SET_DRAW_SYNC,
    SYNC_READ_DRAW_SYNC,
    SYNC_BREAK_POINT,
    SYNC_GP_STATUS,
    SYNC_KINDS
} SyncKind;

/** How often the game uses one synchronisation call and where in the frame's command bytes it falls. */
typedef struct SyncStat {
    u64 calls;
    u64 frames_with;
    u32 frame_calls;
    u32 max_per_frame;
    u64 frame_offset_sum;
    double fraction_sum;
} SyncStat;

static u32 g_break_callback_slot;
static u32 g_break_pending[BREAK_PENDING_MAX];
static u32 g_break_pending_count;
static u16 g_draw_sync_token;
static HookFn g_on_draw_sync;
static u32 g_draw_done_flag;
static u32 g_draw_done_callback_slot;
static u32 g_gx_data_pointer;
static s32 g_bp_sent_not;
static SyncStat g_sync[SYNC_KINDS];
static u64 g_sync_frames;
static u64 g_frame_bytes_total;
static u64 g_blocking_tail_bytes;
static u32 g_last_blocking_offset;
static GxDecodeOps g_ops;

/** Counts one call of a synchronisation kind at the current offset in the frame's command bytes. */
static void count_sync(SyncKind kind) {
    SyncStat* stat = &g_sync[kind];
    const u32 offset = g_ops.frame_bytes ? g_ops.frame_bytes() : 0u;
    stat->calls++;
    stat->frame_calls++;
    stat->frame_offset_sum += offset;
    if (kind == SYNC_DRAW_DONE || kind == SYNC_SET_DRAW_SYNC) {
        g_last_blocking_offset = offset;
    }
}

/** Observes GXFlush: counts it and lets the decoder take the commands written so far. */
static void flush_observed(CPUState* cpu) {
    (void)cpu;
    count_sync(SYNC_FLUSH);
    if (g_ops.flush)
        g_ops.flush();
}

/** Observes GXGetGPStatus: counts it; the game's own function still reads the status. */
static void gp_status_observed(CPUState* cpu) {
    (void)cpu;
    count_sync(SYNC_GP_STATUS);
}

/** Queues the registered break point callback and records it for GXDisableBreakPt; runs after GXEnableBreakPt. */
static void break_point_reached(CPUState* cpu, void* context) {
    (void)context;
    const u32 callback = mem_read32(cpu, g_break_callback_slot);
    if (!callback)
        return;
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

/**
 * GXEnableBreakPt: first waits for the decoder when it has its own thread, then runs as is; the command processor is
 * taken to have reached the break point at once.
 */
static bool enable_break_point(CPUState* cpu) {
    count_sync(SYNC_BREAK_POINT);
    if (g_ops.wait)
        g_ops.wait();
    if (!hooks_after(cpu, break_point_reached, NULL))
        fprintf(stderr, "[gx] too many pending returns, break point callback not queued\n");
    return false;
}

/** GXDisableBreakPt: drops every break point callback queued by GXEnableBreakPt that has not run, then runs as is. */
static bool disable_break_point(CPUState* cpu) {
    (void)cpu;
    for (u32 i = 0; i < g_break_pending_count; i++)
        events_cancel(g_break_pending[i]);
    g_break_pending_count = 0;
    return false;
}

/** GXSetDrawSync: records the token, then runs as is, after the function gx_hooks_on_draw_sync gave. */
static bool set_draw_sync(CPUState* cpu) {
    count_sync(SYNC_SET_DRAW_SYNC);
    g_draw_sync_token = (u16)hook_arg(cpu, 0);
    if (g_on_draw_sync)
        g_on_draw_sync(cpu);
    return false;
}

/**
 * GXReadDrawSync: returns the token most recently set, which the command processor has always reached when it decodes
 * inline; with the decoder on its own thread, the token the decoder has reached.
 */
static void read_draw_sync(CPUState* cpu) {
    count_sync(SYNC_READ_DRAW_SYNC);
    hook_return(cpu, g_ops.token ? g_ops.token(g_draw_sync_token) : g_draw_sync_token);
}

/**
 * GXDrawDone: waits for the decoder when it has its own thread, marks the draw done and queues the draw-done callback
 * when one is set. The callback runs after GXDrawDone returns, not before as it would on the console. Called before the
 * graphics state exists, it leaves the state alone.
 */
static void draw_done(CPUState* cpu) {
    count_sync(SYNC_DRAW_DONE);
    if (g_ops.wait)
        g_ops.wait();
    const u32 gx_data = mem_read32(cpu, g_gx_data_pointer);
    if (gx_data && g_bp_sent_not >= 0)
        mem_write16(cpu, gx_data + (u32)g_bp_sent_not, 0);
    mem_write8(cpu, g_draw_done_flag, 1);
    events_post(mem_read32(cpu, g_draw_done_callback_slot), NULL, 0);
    hook_return(cpu, 0);
}

void gx_hooks_on_draw_sync(HookFn fn) {
    g_on_draw_sync = fn;
}

void gx_hooks_set_decode(const GxDecodeOps* ops) {
    g_ops = *ops;
}

void gx_hooks_count_sync_calls(const SymMap* map) {
    if (!hooks_observe(map, "GXFlush", flush_observed))
        fprintf(stderr, "[gx] GXFlush not found in the map, flushes not counted\n");
    if (!hooks_observe(map, "GXGetGPStatus", gp_status_observed))
        fprintf(stderr, "[gx] GXGetGPStatus not found in the map, its calls not counted\n");
}

void gx_hooks_frame_end(u32 frame_bytes) {
    g_sync_frames++;
    g_frame_bytes_total += frame_bytes;
    g_blocking_tail_bytes +=
        frame_bytes - (g_last_blocking_offset < frame_bytes ? g_last_blocking_offset : frame_bytes);
    for (u32 k = 0; k < SYNC_KINDS; k++) {
        SyncStat* stat = &g_sync[k];
        if (stat->frame_calls) {
            stat->frames_with++;
            if (stat->frame_calls > stat->max_per_frame)
                stat->max_per_frame = stat->frame_calls;
            if (frame_bytes)
                stat->fraction_sum += (double)stat->frame_offset_sum / (double)frame_bytes;
        }
        stat->frame_calls = 0;
        stat->frame_offset_sum = 0;
    }
    g_last_blocking_offset = 0;
}

u16 gx_hooks_last_draw_sync(void) {
    return g_draw_sync_token;
}

void gx_hooks_report(void) {
    if (g_sync_frames == 0 || g_sync[SYNC_FLUSH].calls + g_sync[SYNC_DRAW_DONE].calls +
                                      g_sync[SYNC_SET_DRAW_SYNC].calls + g_sync[SYNC_READ_DRAW_SYNC].calls +
                                      g_sync[SYNC_BREAK_POINT].calls + g_sync[SYNC_GP_STATUS].calls ==
                                  0)
        return;
    static const char* const names[SYNC_KINDS] = {"GXFlush",        "GXDrawDone",      "GXSetDrawSync",
                                                  "GXReadDrawSync", "GXEnableBreakPt", "GXGetGPStatus"};
    printf("GX sync calls : %" PRIu64 " frames, %.0f command bytes a frame\n", g_sync_frames,
           (double)g_frame_bytes_total / (double)g_sync_frames);
    for (u32 k = 0; k < SYNC_KINDS; k++) {
        const SyncStat* stat = &g_sync[k];
        printf("  %-15s %9" PRIu64 " calls, %.2f a frame, in %" PRIu64
               " frames, at most %u in one, mean position %.2f\n",
               names[k], stat->calls, (double)stat->calls / (double)g_sync_frames, stat->frames_with,
               stat->max_per_frame, stat->calls ? stat->fraction_sum / (double)stat->calls : 0.0);
    }
    printf("  bytes after the last draw done or draw sync: %.1f%% of all\n",
           g_frame_bytes_total ? 100.0 * (double)g_blocking_tail_bytes / (double)g_frame_bytes_total : 0.0);
}

void gx_hooks_init(const SymMap* map, s32 bp_sent_not) {
    g_bp_sent_not = bp_sent_not;
    g_break_pending_count = 0;
    g_draw_sync_token = 0;
    g_draw_done_flag = sym_map_address_of(map, "gx_draw_done_flag");
    g_draw_done_callback_slot = sym_map_address_of(map, "gx_draw_done_callback");
    g_gx_data_pointer = sym_map_address_of(map, "gx_data_pointer");
    if (g_draw_done_flag && g_draw_done_callback_slot && g_gx_data_pointer) {
        if (!hooks_register(map, "GXDrawDone", draw_done))
            fprintf(stderr, "[gx] GXDrawDone not found in the map, not hooked\n");
        else if (bp_sent_not < 0)
            fprintf(stderr, "[gx] bp_sent_not unknown, GXDrawDone leaves the pending-register flag\n");
    } else {
        fprintf(stderr, "[gx] draw-done state symbols missing from the map, GXDrawDone not hooked\n");
    }
    if (hooks_filter(map, "GXSetDrawSync", set_draw_sync)) {
        if (!hooks_register(map, "GXReadDrawSync", read_draw_sync))
            fprintf(stderr, "[gx] GXReadDrawSync not found in the map, not hooked\n");
    } else {
        fprintf(stderr, "[gx] GXSetDrawSync not found in the map, GXReadDrawSync not hooked\n");
    }
    g_break_callback_slot = sym_map_address_of(map, "gx_break_callback");
    if (!g_break_callback_slot) {
        fprintf(stderr, "[gx] break point callback slot missing from the map, break points not hooked\n");
        return;
    }
    if (hooks_filter(map, "GXDisableBreakPt", disable_break_point)) {
        if (!hooks_filter(map, "GXEnableBreakPt", enable_break_point))
            fprintf(stderr, "[gx] GXEnableBreakPt not found in the map, not hooked\n");
    } else {
        fprintf(stderr, "[gx] GXDisableBreakPt not found in the map, break points not hooked\n");
    }
}
