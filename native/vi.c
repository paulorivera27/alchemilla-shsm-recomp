// SPDX-License-Identifier: GPL-3.0-or-later
#include "vi.h"

#include "timers.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define SCAN_MASK 3u
#define SCAN_INTERLACED 0u
#define SCAN_PROGRESSIVE 2u
#define VIDEO_LINES 525u
#define EFB_WIDTH_MAX 640u
#define EFB_HEIGHT_MAX 528u

enum { CALL_CONFIGURE, CALL_NEXT_FIELD, CALL_CURRENT_LINE, CALL_SCAN_MODE, CALL_KINDS };

static ViRenderModeLayout g_layout;
static ViConfigureFn g_configure;
static u32 g_scan;
static u32 g_width;
static u32 g_height;
static u64 g_refused;
static u64 g_calls[CALL_KINDS];

void vi_native_init(const ViRenderModeLayout* layout, ViConfigureFn configure) {
    g_layout = *layout;
    g_configure = configure;
    g_scan = SCAN_INTERLACED;
    g_width = 0;
    g_height = 0;
    g_refused = 0;
    memset(g_calls, 0, sizeof(g_calls));
}

/** VIConfigure: notes the scan mode, passes the mode on, and lets the game's function run. */
static bool configure(CPUState* cpu) {
    g_calls[CALL_CONFIGURE]++;
    const u32 object = hook_arg(cpu, 0);
    if (!get_ram_ptr(cpu, object + g_layout.tv_mode, 4, NULL) ||
        !get_ram_ptr(cpu, object + g_layout.fb_width, 2, NULL) ||
        !get_ram_ptr(cpu, object + g_layout.efb_height, 2, NULL)) {
        g_refused++;
        return false;
    }
    const u32 tv_mode = mem_read32(cpu, object + g_layout.tv_mode);
    const u32 width = mem_read16(cpu, object + g_layout.fb_width);
    const u32 height = mem_read16(cpu, object + g_layout.efb_height);
    if ((tv_mode & SCAN_MASK) > SCAN_PROGRESSIVE || !width || width > EFB_WIDTH_MAX || !height ||
        height > EFB_HEIGHT_MAX) {
        g_refused++;
        return false;
    }
    g_scan = tv_mode & SCAN_MASK;
    g_width = width;
    g_height = height;
    if (g_configure)
        g_configure(tv_mode, width, height);
    return false;
}

/** VIGetNextField: the parity of the next retrace period. */
static bool next_field(CPUState* cpu) {
    g_calls[CALL_NEXT_FIELD]++;
    u64 periods = 0;
    u64 into = 0;
    u64 length = 0;
    timers_retrace_phase(cpu->timebase, &periods, &into, &length);
    hook_return(cpu, (u32)((periods + 1u) & 1u));
    return true;
}

/** VIGetCurrentLine: the share of the current retrace period gone by, in lines of the configured scan mode. */
static bool current_line(CPUState* cpu) {
    g_calls[CALL_CURRENT_LINE]++;
    u64 periods = 0;
    u64 into = 0;
    u64 length = 0;
    u32 line = 0;
    if (timers_retrace_phase(cpu->timebase, &periods, &into, &length)) {
        line = (u32)(into * VIDEO_LINES / length);
        if (g_scan != SCAN_PROGRESSIVE)
            line /= 2u;
    }
    hook_return(cpu, line);
    return true;
}

/** VIGetScanMode: the scan mode of the last configured render mode. */
static bool scan_mode(CPUState* cpu) {
    g_calls[CALL_SCAN_MODE]++;
    hook_return(cpu, g_scan);
    return true;
}

static const ViHook kHooks[CALL_KINDS] = {
    [CALL_CONFIGURE] = {"VIConfigure", configure},
    [CALL_NEXT_FIELD] = {"VIGetNextField", next_field},
    [CALL_CURRENT_LINE] = {"VIGetCurrentLine", current_line},
    [CALL_SCAN_MODE] = {"VIGetScanMode", scan_mode},
};

const ViHook* vi_native_hooks(u32* count) {
    *count = CALL_KINDS;
    return kHooks;
}

void vi_native_report(void) {
    printf("VI (native)   :");
    for (u32 i = 0; i < CALL_KINDS; i++)
        printf(" %s=%" PRIu64, kHooks[i].name, g_calls[i]);
    printf("; last mode %ux%u scan %u, %" PRIu64 " render modes refused\n", g_width, g_height, g_scan, g_refused);
}
