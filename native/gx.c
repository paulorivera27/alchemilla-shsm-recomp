// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx.h"

#include "events.h"
#include "hooks.h"

#include <stdio.h>
#include <string.h>

#define BREAK_PENDING_MAX 4u

static u32 g_break_callback_slot;
static u32 g_break_pending[BREAK_PENDING_MAX];
static u32 g_break_pending_count;
static u16 g_draw_sync_token;
static u32 g_draw_done_flag;
static u32 g_draw_done_callback_slot;
static u32 g_gx_data_pointer;

#define GX_DATA_BP_SENT_NOT 0x16u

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

/** GXEnableBreakPt: runs as is, then the command processor is taken to have reached the break point at once. */
static bool enable_break_point(CPUState* cpu) {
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

static void (*g_draw_sync_check)(CPUState* cpu);

/** GXSetDrawSync: runs the registered check, records the token, then runs as is. */
static void set_draw_sync(CPUState* cpu) {
    if (g_draw_sync_check)
        g_draw_sync_check(cpu);
    g_draw_sync_token = (u16)hook_arg(cpu, 0);
}

void gx_set_draw_sync_check(void (*check)(CPUState* cpu)) {
    g_draw_sync_check = check;
}

/** GXReadDrawSync: returns the token most recently set, which the command processor has always reached. */
static void read_draw_sync(CPUState* cpu) {
    hook_return(cpu, g_draw_sync_token);
}

/**
 * GXDrawDone: marks the draw done at once and queues the draw-done callback when one is set. The callback runs after
 * GXDrawDone returns, not before as it would on the console. Called before the graphics state exists, it leaves the
 * state alone.
 */
static void draw_done(CPUState* cpu) {
    const u32 gx_data = mem_read32(cpu, g_gx_data_pointer);
    if (gx_data)
        mem_write16(cpu, gx_data + GX_DATA_BP_SENT_NOT, 0);
    mem_write8(cpu, g_draw_done_flag, 1);
    events_post(mem_read32(cpu, g_draw_done_callback_slot), NULL, 0);
    hook_return(cpu, 0);
}

void gx_hooks_init(const SymMap* map) {
    g_break_pending_count = 0;
    g_draw_sync_token = 0;
    g_draw_done_flag = sym_map_address_of(map, "gx_draw_done_flag");
    g_draw_done_callback_slot = sym_map_address_of(map, "gx_draw_done_callback");
    g_gx_data_pointer = sym_map_address_of(map, "gx_data_pointer");
    if (g_draw_done_flag && g_draw_done_callback_slot && g_gx_data_pointer) {
        if (!hooks_register(map, "GXDrawDone", draw_done))
            fprintf(stderr, "[gx] GXDrawDone not found in the map, not hooked\n");
    } else {
        fprintf(stderr, "[gx] draw-done state symbols missing from the map, GXDrawDone not hooked\n");
    }
    if (hooks_observe(map, "GXSetDrawSync", set_draw_sync)) {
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
