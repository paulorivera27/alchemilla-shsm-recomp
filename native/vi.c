// SPDX-License-Identifier: GPL-3.0-or-later
#include "vi.h"

#include "boot.h"
#include "events.h"
#include "sc.h"
#include "timers.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOMEM_TV_FORMAT 0x800000CCu
#define VIDEO_INTERRUPT_MASK 0x80u
#define TV_FORMAT_MAX 8u
#define SCAN_MASK 3u
#define SCAN_INTERLACED 0u
#define SCAN_PROGRESSIVE 2u
#define VIDEO_LINES 525u
#define EFB_WIDTH_MAX 640u
#define EFB_HEIGHT_MAX 528u
#define GAMMA_MIN 1u
#define GAMMA_MAX 30u
#define QUEUE_BYTES 8u
#define LINES_MAX 16u
#define FRAME_LOGS_MAX 16u
#define PAN_MASK 0xFFFFu

typedef enum ViFn {
    VI_FN_INIT,
    VI_FN_WAIT,
    VI_FN_SET_PRE,
    VI_FN_SET_POST,
    VI_FN_RETRACE_COUNT,
    VI_FN_NEXT_FIELD,
    VI_FN_CURRENT_LINE,
    VI_FN_TV_FORMAT,
    VI_FN_SCAN_MODE,
    VI_FN_CONFIGURE,
    VI_FN_PAN,
    VI_FN_FLUSH,
    VI_FN_NEXT_FB,
    VI_FN_BLACK,
    VI_FN_RESET_DIMMING,
    VI_FN_RESET_IDLE,
    VI_FN_RGB_MODE,
    VI_FN_GAMMA,
    VI_FN_INTERNAL_FIRST,
    VI_FN_RETRACE_HANDLER = VI_FN_INTERNAL_FIRST,
    VI_FN_GET_TIMING,
    VI_FN_INIT_INTERNAL,
    VI_FN_SET_FBB_REGS,
    VI_FN_SET_HORIZONTAL_REGS,
    VI_FN_SET_VERTICAL_REGS,
    VI_FN_GET_DTV_STATUS,
    VI_FN_SET_TIME_TO_DIMMING,
    VI_FN_COUNT
} ViFn;

typedef struct Settings {
    u32 tv_format;
    u32 scan;
    u32 width;
    u32 height;
    u32 frame_buffer;
    u32 pan_x;
    u32 pan_y;
    u32 pan_width;
    u32 pan_height;
    bool black;
} Settings;

typedef enum WaitLine { WAIT_LINE_BEFORE_INIT, WAIT_LINE_UNGUARDED, WAIT_LINE_KINDS } WaitLine;

typedef enum Unguarded { UNGUARDED_TRAP, UNGUARDED_FULL, UNGUARDED_KINDS } Unguarded;

static const char* const g_names[VI_FN_COUNT] = {
    [VI_FN_INIT] = "VIInit",
    [VI_FN_WAIT] = "VIWaitForRetrace",
    [VI_FN_SET_PRE] = "VISetPreRetraceCallback",
    [VI_FN_SET_POST] = "VISetPostRetraceCallback",
    [VI_FN_RETRACE_COUNT] = "VIGetRetraceCount",
    [VI_FN_NEXT_FIELD] = "VIGetNextField",
    [VI_FN_CURRENT_LINE] = "VIGetCurrentLine",
    [VI_FN_TV_FORMAT] = "VIGetTvFormat",
    [VI_FN_SCAN_MODE] = "VIGetScanMode",
    [VI_FN_CONFIGURE] = "VIConfigure",
    [VI_FN_PAN] = "VIConfigurePan",
    [VI_FN_FLUSH] = "VIFlush",
    [VI_FN_NEXT_FB] = "VISetNextFrameBuffer",
    [VI_FN_BLACK] = "VISetBlack",
    [VI_FN_RESET_DIMMING] = "VIResetDimmingCount",
    [VI_FN_RESET_IDLE] = "__VIResetRFIdle",
    [VI_FN_RGB_MODE] = "__VISetRGBModeImm",
    [VI_FN_GAMMA] = "vi_set_gamma",
    [VI_FN_RETRACE_HANDLER] = "__VIRetraceHandler",
    [VI_FN_GET_TIMING] = "getTiming",
    [VI_FN_INIT_INTERNAL] = "__VIInit",
    [VI_FN_SET_FBB_REGS] = "setFbbRegs",
    [VI_FN_SET_HORIZONTAL_REGS] = "setHorizontalRegs",
    [VI_FN_SET_VERTICAL_REGS] = "setVerticalRegs",
    [VI_FN_GET_DTV_STATUS] = "VIGetDTVStatus",
    [VI_FN_SET_TIME_TO_DIMMING] = "VISetTimeToDimming",
};

static const char g_ee_on;
static const char g_ee_off;

static ViRenderModeLayout g_layout;
static ViConfigureFn g_configure;
static bool g_registered;
static bool g_initialised;
static bool g_log;
static bool g_flush_pending;
static u32 g_queue;
static u32 g_sleep_thread;
static u32 g_wakeup_thread;
static u32 g_unmask;
static u32 g_retrace_count;
static u32 g_pre_callback;
static u32 g_post_callback;
static u32 g_gamma;
static s32 g_display_offset;
static u32 g_screen_saver;
static Settings g_current;
static Settings g_pending;
static u64 g_calls[VI_FN_COUNT];
static u32 g_lines[VI_FN_COUNT];
static u32 g_frame_logs[VI_FN_COUNT];
static u64 g_refused;
static u64 g_frame_buffer_changes;
static u64 g_waits;
static u64 g_waits_before_init;
static u64 g_unguarded[UNGUARDED_KINDS];
static u32 g_peak_pending;
static bool g_callback_reported[2];
static bool g_gamma_reported;
static u32 g_wait_lines[WAIT_LINE_KINDS];

/** Prints one line per call, with the call's name and the text given, when THAWMERE_VI_LOG=1. */
static void log_call(ViFn fn, const char* format, ...) __attribute__((format(printf, 2, 3)));
static void log_call(ViFn fn, const char* format, ...) {
    if (!g_log)
        return;
    if ((fn == VI_FN_TV_FORMAT || fn == VI_FN_RETRACE_COUNT || fn == VI_FN_WAIT) &&
        g_frame_logs[fn]++ >= FRAME_LOGS_MAX)
        return;
    char text[160];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    fprintf(stderr, "[vi] %s%s\n", g_names[fn], text);
}

/** Returns true while fewer than LINES_MAX report lines have been printed for fn, and counts this one. */
static bool line_allowed(ViFn fn) {
    return g_lines[fn]++ < LINES_MAX;
}

/** Returns true while fewer than LINES_MAX report lines have been printed for this kind of wait report, and counts it.
 */
static bool wait_line_allowed(WaitLine kind) {
    return g_wait_lines[kind]++ < LINES_MAX;
}

/** Reads THAWMERE_VI_LOG: 1 logs every call, unset or 0 does not; any other value is reported and ignored. */
static void read_log_setting(void) {
    const char* text = getenv("THAWMERE_VI_LOG");
    g_log = text && strcmp(text, "1") == 0;
    if (text && *text && strcmp(text, "0") != 0 && strcmp(text, "1") != 0)
        fprintf(stderr, "[vi] THAWMERE_VI_LOG \"%s\" is not 0 or 1; logging off\n", text);
}

/** Returns the TV format held in low memory, or 0 when it is above the largest format; sets bad when it was. */
static u32 lomem_tv_format(CPUState* cpu, bool* bad) {
    const u32 word = mem_read32(cpu, LOMEM_TV_FORMAT);
    *bad = word > TV_FORMAT_MAX;
    return *bad ? 0u : word;
}

/** Forgets every state of an earlier registration and sets the state a console has before its first VIInit. */
static void reset_state(CPUState* cpu) {
    memset(g_calls, 0, sizeof(g_calls));
    memset(g_lines, 0, sizeof(g_lines));
    memset(g_frame_logs, 0, sizeof(g_frame_logs));
    memset(g_unguarded, 0, sizeof(g_unguarded));
    memset(g_wait_lines, 0, sizeof(g_wait_lines));
    memset(g_callback_reported, 0, sizeof(g_callback_reported));
    memset(&g_current, 0, sizeof(g_current));
    g_registered = false;
    g_initialised = false;
    g_flush_pending = false;
    g_retrace_count = 0;
    g_pre_callback = 0;
    g_post_callback = 0;
    g_gamma = 0;
    g_gamma_reported = false;
    g_display_offset = 0;
    g_screen_saver = 0;
    g_refused = 0;
    g_frame_buffer_changes = 0;
    g_waits = 0;
    g_waits_before_init = 0;
    g_peak_pending = 0;
    bool bad = false;
    g_current.tv_format = lomem_tv_format(cpu, &bad);
    g_current.scan = SCAN_INTERLACED;
    g_current.black = true;
    g_pending = g_current;
}

/** Returns the count of retraces the native source has signalled, for the timers report. */
static u32 retrace_count_value(void) {
    return g_retrace_count;
}

/**
 * Does the work of one signalled retrace: counts it, makes the pending display settings current when a flush is
 * pending, and queues the pre-retrace callback, the post-retrace callback and the wake-up of the waiting threads.
 */
static void retrace_work(CPUState* cpu) {
    (void)cpu;
    const u32 count = ++g_retrace_count;
    if (g_flush_pending) {
        g_current = g_pending;
        g_flush_pending = false;
    }
    if (g_pre_callback)
        events_post_timer(g_pre_callback, &count, 1);
    if (g_post_callback)
        events_post_timer(g_post_callback, &count, 1);
    events_post_timer(g_wakeup_thread, &g_queue, 1);
}

/** Continues the call at the function at target with r3 set, keeping the caller's return address (a tail call). */
static void continue_at(CPUState* cpu, u32 target, u32 r3) {
    cpu->gpr[3] = r3;
    cpu->pc = target;
}

/** Returns to the caller of a function that has no result, leaving r3 as it was. */
static void return_void(CPUState* cpu) {
    cpu->pc = cpu->lr;
}

/** Counts a call of fn. */
static void count_call(ViFn fn) {
    g_calls[fn]++;
}

/** Counts a call of a getter, logs it and returns value to the caller. */
static void answer(CPUState* cpu, ViFn fn, u32 value) {
    count_call(fn);
    log_call(fn, "() = %u", value);
    hook_return(cpu, value);
}

/**
 * VIInit: on the first call, takes the TV format from low memory, asks native SC for the display offset and screen
 * saver mode, starts the retrace tick and continues at __OSUnmaskInterrupts to make the OS deliver the video
 * interrupt. Later calls only count.
 */
static void handle_init(CPUState* cpu) {
    count_call(VI_FN_INIT);
    if (g_initialised) {
        log_call(VI_FN_INIT, "() again, nothing done");
        return_void(cpu);
        return;
    }
    g_initialised = true;
    bool bad = false;
    g_current.tv_format = lomem_tv_format(cpu, &bad);
    g_pending.tv_format = g_current.tv_format;
    if (bad)
        fprintf(stderr, "[vi] VIInit: the TV format in low memory is above %u; NTSC taken\n", TV_FORMAT_MAX);
    g_display_offset = sc_display_offset_h();
    g_screen_saver = sc_screen_saver_mode();
    timers_native_start(cpu);
    log_call(VI_FN_INIT, "() format %u, display offset %d, screen saver %u", g_current.tv_format, g_display_offset,
             g_screen_saver);
    continue_at(cpu, g_unmask, VIDEO_INTERRUPT_MASK);
}

/** Restores the external interrupt enable bit the waiting caller had; the context says whether it was set. */
static void wait_done(CPUState* cpu, void* context) {
    cpu->msr &= ~PPC_MSR_EE;
    if (context == &g_ee_on)
        cpu->msr |= PPC_MSR_EE;
}

/**
 * VIWaitForRetrace: puts the calling thread to sleep on the wait queue until the next signalled retrace. External
 * interrupts are held off from here until the thread sleeps, so that no retrace slips in between; the caller's enable
 * bit comes back when the sleep returns. When no return trap is free the wait goes unguarded and is counted.
 */
static void handle_wait(CPUState* cpu) {
    count_call(VI_FN_WAIT);
    g_waits++;
    if (!g_initialised) {
        g_waits_before_init++;
        if (wait_line_allowed(WAIT_LINE_BEFORE_INIT))
            fprintf(stderr, "[vi] VIWaitForRetrace before VIInit: waits for the first retrace after the tick starts\n");
    }
    const bool trapped = cpu->lr == HOOKS_RETURN_TRAP;
    const bool enabled = (cpu->msr & PPC_MSR_EE) != 0;
    const bool guarded = hooks_after(cpu, wait_done, enabled ? (void*)&g_ee_on : (void*)&g_ee_off);
    if (guarded) {
        cpu->msr &= ~PPC_MSR_EE;
    } else {
        const Unguarded kind = trapped ? UNGUARDED_TRAP : UNGUARDED_FULL;
        g_unguarded[kind]++;
        if (wait_line_allowed(WAIT_LINE_UNGUARDED))
            fprintf(stderr, "[vi] VIWaitForRetrace without guard: %s\n",
                    trapped ? "the return address is already a return trap" : "no return trap is free");
    }
    const u32 pending = hooks_returns_mark();
    if (pending > g_peak_pending)
        g_peak_pending = pending;
    log_call(VI_FN_WAIT, "() %s",
             guarded   ? "guarded"
             : trapped ? "unguarded (link register already the trap)"
                       : "unguarded (no free trap)");
    continue_at(cpu, g_sleep_thread, g_queue);
}

/** Stores a retrace callback in slot, returns the previous one and reports once a value that is not a guest address. */
static void set_callback(CPUState* cpu, ViFn fn, u32* slot) {
    count_call(fn);
    const u32 callback = hook_arg(cpu, 0);
    const u32 previous = *slot;
    *slot = callback;
    const u32 kind = fn == VI_FN_SET_POST ? 1u : 0u;
    if (callback && !guest_range(cpu, callback, 0) && !g_callback_reported[kind]) {
        g_callback_reported[kind] = true;
        fprintf(stderr, "[vi] %s: %08x is not a mapped guest address; stored anyway\n", g_names[fn], callback);
    }
    log_call(fn, "(%08x) = %08x", callback, previous);
    hook_return(cpu, previous);
}

static void handle_set_pre(CPUState* cpu) {
    set_callback(cpu, VI_FN_SET_PRE, &g_pre_callback);
}

static void handle_set_post(CPUState* cpu) {
    set_callback(cpu, VI_FN_SET_POST, &g_post_callback);
}

static void handle_retrace_count(CPUState* cpu) {
    answer(cpu, VI_FN_RETRACE_COUNT, g_retrace_count);
}

/** VIGetNextField: the parity of the next retrace period; 1 before the tick starts. */
static void handle_next_field(CPUState* cpu) {
    u64 periods = 0;
    u64 into = 0;
    u64 length = 0;
    timers_retrace_phase(cpu->timebase, &periods, &into, &length);
    answer(cpu, VI_FN_NEXT_FIELD, (u32)((periods + 1u) & 1u));
}

/** VIGetCurrentLine: the share of the current retrace period gone by, in lines of the current scan mode. */
static void handle_current_line(CPUState* cpu) {
    u64 periods = 0;
    u64 into = 0;
    u64 length = 0;
    u32 line = 0;
    if (timers_retrace_phase(cpu->timebase, &periods, &into, &length)) {
        line = (u32)(into * VIDEO_LINES / length);
        if (g_current.scan != SCAN_PROGRESSIVE)
            line /= 2u;
    }
    answer(cpu, VI_FN_CURRENT_LINE, line);
}

static void handle_tv_format(CPUState* cpu) {
    answer(cpu, VI_FN_TV_FORMAT, g_current.tv_format);
}

static void handle_scan_mode(CPUState* cpu) {
    answer(cpu, VI_FN_SCAN_MODE, g_current.scan);
}

/** Counts and reports a render mode the game configured that is refused, with the reason. */
static void refuse_mode(u32 object, const char* reason) {
    g_refused++;
    if (line_allowed(VI_FN_CONFIGURE))
        fprintf(stderr, "[vi] VIConfigure: the render mode at %08x is refused (%s)\n", object, reason);
    log_call(VI_FN_CONFIGURE, "(%08x) refused", object);
}

/**
 * VIConfigure: reads the TV mode and the frame buffer and embedded frame buffer sizes of the render mode; a known scan
 * mode and sizes from 1x1 to 640x528 become the current settings at once and are passed to the configure function.
 */
static void handle_configure(CPUState* cpu) {
    count_call(VI_FN_CONFIGURE);
    const u32 object = hook_arg(cpu, 0);
    return_void(cpu);
    if (!guest_range(cpu, object + g_layout.tv_mode, 4) || !guest_range(cpu, object + g_layout.fb_width, 2) ||
        !guest_range(cpu, object + g_layout.efb_height, 2)) {
        refuse_mode(object, "unreadable");
        return;
    }
    const u32 tv_mode = mem_read32(cpu, object + g_layout.tv_mode);
    const u32 width = mem_read16(cpu, object + g_layout.fb_width);
    const u32 height = mem_read16(cpu, object + g_layout.efb_height);
    if ((tv_mode & SCAN_MASK) > SCAN_PROGRESSIVE) {
        refuse_mode(object, "unknown scan mode");
        return;
    }
    if (!width || width > EFB_WIDTH_MAX || !height || height > EFB_HEIGHT_MAX) {
        refuse_mode(object, "size out of range");
        return;
    }
    g_current.scan = tv_mode & SCAN_MASK;
    g_current.tv_format = tv_mode >> 2;
    g_current.width = width;
    g_current.height = height;
    g_pending.scan = g_current.scan;
    g_pending.tv_format = g_current.tv_format;
    g_pending.width = width;
    g_pending.height = height;
    if (g_configure)
        g_configure(tv_mode, width, height);
    log_call(VI_FN_CONFIGURE, "(%08x) mode %u, %ux%u", object, tv_mode, width, height);
}

/** VIConfigurePan: the rectangle becomes the pending pan, current after the next flush retrace. */
static void handle_pan(CPUState* cpu) {
    count_call(VI_FN_PAN);
    g_pending.pan_x = hook_arg(cpu, 0) & PAN_MASK;
    g_pending.pan_y = hook_arg(cpu, 1) & PAN_MASK;
    g_pending.pan_width = hook_arg(cpu, 2) & PAN_MASK;
    g_pending.pan_height = hook_arg(cpu, 3) & PAN_MASK;
    log_call(VI_FN_PAN, "(%u, %u, %u, %u)", g_pending.pan_x, g_pending.pan_y, g_pending.pan_width,
             g_pending.pan_height);
    return_void(cpu);
}

/** VIFlush: marks the pending settings to become current at the next retrace. */
static void handle_flush(CPUState* cpu) {
    count_call(VI_FN_FLUSH);
    g_flush_pending = true;
    log_call(VI_FN_FLUSH, "()");
    return_void(cpu);
}

/** VISetNextFrameBuffer: the address becomes the pending frame buffer, current after the next flush retrace. */
static void handle_next_frame_buffer(CPUState* cpu) {
    count_call(VI_FN_NEXT_FB);
    const u32 frame_buffer = hook_arg(cpu, 0);
    if (frame_buffer != g_pending.frame_buffer)
        g_frame_buffer_changes++;
    g_pending.frame_buffer = frame_buffer;
    log_call(VI_FN_NEXT_FB, "(%08x)", frame_buffer);
    return_void(cpu);
}

/** VISetBlack: any non-zero argument becomes the pending black state, current after the next flush retrace. */
static void handle_black(CPUState* cpu) {
    count_call(VI_FN_BLACK);
    g_pending.black = hook_arg(cpu, 0) != 0;
    log_call(VI_FN_BLACK, "(%u)", g_pending.black ? 1u : 0u);
    return_void(cpu);
}

/** Answers TRUE for a function whose state is not modelled. */
static void answer_true(CPUState* cpu, ViFn fn) {
    answer(cpu, fn, 1u);
}

static void handle_reset_dimming(CPUState* cpu) {
    answer_true(cpu, VI_FN_RESET_DIMMING);
}

static void handle_reset_idle(CPUState* cpu) {
    answer_true(cpu, VI_FN_RESET_IDLE);
}

/** __VISetRGBModeImm: an encoder setter; nothing to do. */
static void handle_rgb_mode(CPUState* cpu) {
    count_call(VI_FN_RGB_MODE);
    log_call(VI_FN_RGB_MODE, "()");
    return_void(cpu);
}

/** vi_set_gamma: stores the value for the report; a value outside 1 to 30 is stored and reported once. */
static void handle_gamma(CPUState* cpu) {
    count_call(VI_FN_GAMMA);
    g_gamma = hook_arg(cpu, 0);
    if ((g_gamma < GAMMA_MIN || g_gamma > GAMMA_MAX) && !g_gamma_reported) {
        g_gamma_reported = true;
        fprintf(stderr, "[vi] vi_set_gamma: %u is outside %u to %u; stored anyway\n", g_gamma, GAMMA_MIN, GAMMA_MAX);
    }
    log_call(VI_FN_GAMMA, "(%u)", g_gamma);
    return_void(cpu);
}

/** An internal function of the replaced library was entered: counts it, reports it (16 lines per name) and returns 0.
 */
static void unexpected(CPUState* cpu, ViFn fn) {
    count_call(fn);
    if (line_allowed(fn))
        fprintf(stderr, "[vi] %s was entered although the video library is replaced; returning 0\n", g_names[fn]);
    log_call(fn, "() = 0");
    hook_return(cpu, 0);
}

static void handle_retrace_handler(CPUState* cpu) {
    unexpected(cpu, VI_FN_RETRACE_HANDLER);
}

static void handle_get_timing(CPUState* cpu) {
    unexpected(cpu, VI_FN_GET_TIMING);
}

static void handle_init_internal(CPUState* cpu) {
    unexpected(cpu, VI_FN_INIT_INTERNAL);
}

static void handle_set_fbb_regs(CPUState* cpu) {
    unexpected(cpu, VI_FN_SET_FBB_REGS);
}

static void handle_set_horizontal_regs(CPUState* cpu) {
    unexpected(cpu, VI_FN_SET_HORIZONTAL_REGS);
}

static void handle_set_vertical_regs(CPUState* cpu) {
    unexpected(cpu, VI_FN_SET_VERTICAL_REGS);
}

static void handle_get_dtv_status(CPUState* cpu) {
    unexpected(cpu, VI_FN_GET_DTV_STATUS);
}

static void handle_set_time_to_dimming(CPUState* cpu) {
    unexpected(cpu, VI_FN_SET_TIME_TO_DIMMING);
}

static const HookFn g_handlers[VI_FN_COUNT] = {
    [VI_FN_INIT] = handle_init,
    [VI_FN_WAIT] = handle_wait,
    [VI_FN_SET_PRE] = handle_set_pre,
    [VI_FN_SET_POST] = handle_set_post,
    [VI_FN_RETRACE_COUNT] = handle_retrace_count,
    [VI_FN_NEXT_FIELD] = handle_next_field,
    [VI_FN_CURRENT_LINE] = handle_current_line,
    [VI_FN_TV_FORMAT] = handle_tv_format,
    [VI_FN_SCAN_MODE] = handle_scan_mode,
    [VI_FN_CONFIGURE] = handle_configure,
    [VI_FN_PAN] = handle_pan,
    [VI_FN_FLUSH] = handle_flush,
    [VI_FN_NEXT_FB] = handle_next_frame_buffer,
    [VI_FN_BLACK] = handle_black,
    [VI_FN_RESET_DIMMING] = handle_reset_dimming,
    [VI_FN_RESET_IDLE] = handle_reset_idle,
    [VI_FN_RGB_MODE] = handle_rgb_mode,
    [VI_FN_GAMMA] = handle_gamma,
    [VI_FN_RETRACE_HANDLER] = handle_retrace_handler,
    [VI_FN_GET_TIMING] = handle_get_timing,
    [VI_FN_INIT_INTERNAL] = handle_init_internal,
    [VI_FN_SET_FBB_REGS] = handle_set_fbb_regs,
    [VI_FN_SET_HORIZONTAL_REGS] = handle_set_horizontal_regs,
    [VI_FN_SET_VERTICAL_REGS] = handle_set_vertical_regs,
    [VI_FN_GET_DTV_STATUS] = handle_get_dtv_status,
    [VI_FN_SET_TIME_TO_DIMMING] = handle_set_time_to_dimming,
};

/** Returns why name cannot be replaced (not in the symbol map, not in the verified map at its address, or already
 * handled), or NULL. */
static const char* unusable_reason(const SymMap* map, const SymMap* verified, const char* name) {
    const u32 address = sym_map_address_of(map, name);
    if (!address)
        return "is not in the symbol map";
    if (!verified || sym_map_address_of(verified, name) != address)
        return "is not in the verified map at the address of the symbol map";
    if (hooks_has_handler(address))
        return "already has a handler";
    return NULL;
}

/** Looks up an OS function the native library continues at; reports and returns 0 when the map lacks it. */
static u32 os_function(const SymMap* map, const char* name) {
    const u32 address = sym_map_address_of(map, name);
    if (!address)
        fprintf(stderr, "[vi] %s is not in the symbol map; native video needs it\n", name);
    return address;
}

/** Checks everything registration needs before anything is hooked; returns false after one line per reason. */
static bool registration_ready(const SymMap* map, const SymMap* verified, const ViRenderModeLayout* layout) {
    bool ready = true;
    if (!layout) {
        fprintf(stderr, "[vi] the layout has no render mode keys; native video needs them\n");
        ready = false;
    }
    for (u32 fn = 0; fn < VI_FN_INTERNAL_FIRST; fn++) {
        const char* reason = unusable_reason(map, verified, g_names[fn]);
        if (reason) {
            fprintf(stderr, "[vi] %s %s; native video needs it\n", g_names[fn], reason);
            ready = false;
        }
    }
    g_sleep_thread = os_function(map, "OSSleepThread");
    g_wakeup_thread = os_function(map, "OSWakeupThread");
    g_unmask = os_function(map, "__OSUnmaskInterrupts");
    ready = ready && g_sleep_thread && g_wakeup_thread && g_unmask;
    if (g_unmask && hooks_has_handler(g_unmask)) {
        fprintf(stderr, "[vi] __OSUnmaskInterrupts already has a handler; native video needs it\n");
        ready = false;
    }
    return ready;
}

bool vi_native_register(CPUState* cpu, const SymMap* map, const SymMap* verified, const ViRenderModeLayout* layout,
                        ViConfigureFn configure, u32 queue_address) {
    reset_state(cpu);
    read_log_setting();
    if (!registration_ready(map, verified, layout))
        return false;
    g_queue = queue_address ? queue_address : boot_reserve(cpu, QUEUE_BYTES);
    if (!g_queue || !guest_range(cpu, g_queue, QUEUE_BYTES)) {
        fprintf(stderr, "[vi] no guest memory for the retrace wait queue; native video needs it\n");
        return false;
    }
    mem_write32(cpu, g_queue, 0);
    mem_write32(cpu, g_queue + 4u, 0);
    g_layout = *layout;
    g_configure = configure;
    if (!timers_native_setup(map, retrace_work, retrace_count_value)) {
        fprintf(stderr, "[vi] the native retrace source cannot be set up; native video needs it\n");
        return false;
    }
    bool hooked = true;
    for (u32 fn = 0; fn < VI_FN_COUNT; fn++) {
        if (fn >= VI_FN_INTERNAL_FIRST) {
            const char* reason = unusable_reason(map, verified, g_names[fn]);
            if (reason) {
                fprintf(stderr, "[vi] %s %s; not replaced\n", g_names[fn], reason);
                continue;
            }
        }
        if (!hooks_register(map, g_names[fn], g_handlers[fn])) {
            fprintf(stderr, "[vi] %s could not be hooked\n", g_names[fn]);
            hooked = false;
        }
    }
    g_registered = hooked;
    return hooked;
}

bool vi_native_black(void) {
    return g_current.black;
}

/** Returns true when the render mode of settings is one VIConfigure accepts, or none was configured. */
static bool settings_valid(const Settings* s) {
    return s->scan <= SCAN_PROGRESSIVE && s->width <= EFB_WIDTH_MAX && s->height <= EFB_HEIGHT_MAX &&
           !s->width == !s->height;
}

void vi_state(StateIo* io) {
    bool initialised = g_initialised;
    u32 queue = g_queue;
    state_begin(io, "vi", 1);
    STATE_VALUE(io, initialised);
    STATE_VALUE(io, queue);
    STATE_VALUE(io, g_flush_pending);
    STATE_VALUE(io, g_retrace_count);
    STATE_VALUE(io, g_pre_callback);
    STATE_VALUE(io, g_post_callback);
    STATE_VALUE(io, g_gamma);
    STATE_VALUE(io, g_current);
    STATE_VALUE(io, g_pending);
    STATE_VALUE(io, g_calls);
    STATE_VALUE(io, g_refused);
    STATE_VALUE(io, g_frame_buffer_changes);
    STATE_VALUE(io, g_waits);
    STATE_VALUE(io, g_waits_before_init);
    STATE_VALUE(io, g_unguarded);
    STATE_VALUE(io, g_peak_pending);
    state_end(io);
    if (initialised != g_initialised || queue != g_queue || !settings_valid(&g_current) || !settings_valid(&g_pending))
        state_fail(io);
    if (state_loading(io) && state_ok(io) && g_configure && g_current.width)
        g_configure(g_current.tv_format << 2 | g_current.scan, g_current.width, g_current.height);
}

/** Prints the calls of the names from first up to (not including) end on one line, or nothing when there are none. */
static bool print_calls(const char* label, ViFn first, ViFn end) {
    bool any = false;
    for (u32 fn = first; fn < end; fn++) {
        if (!g_calls[fn])
            continue;
        printf("%s%s %" PRIu64, any ? ", " : label, g_names[fn], g_calls[fn]);
        any = true;
    }
    if (any)
        printf("\n");
    return any;
}

void vi_native_report(void) {
    if (!g_registered)
        return;
    if (!print_calls("VI calls      : ", 0, VI_FN_INTERNAL_FIRST))
        printf("VI calls      : none\n");
    printf("VI settings   : TV format %u, scan %u, %ux%u, black %u, pan %u,%u %ux%u, %" PRIu64
           " frame buffer changes, gamma %u, %" PRIu64 " render modes refused\n",
           g_current.tv_format, g_current.scan, g_current.width, g_current.height, g_current.black ? 1u : 0u,
           g_current.pan_x, g_current.pan_y, g_current.pan_width, g_current.pan_height, g_frame_buffer_changes, g_gamma,
           g_refused);
    if (g_initialised)
        printf("VI state      : SC display offset %d, screen saver %u; ", g_display_offset, g_screen_saver);
    else
        printf("VI state      : VIInit not called; ");
    printf("native count %u, %" PRIu64 " waits, %" PRIu64 " without guard (%" PRIu64 " return trap, %" PRIu64
           " no free trap), %" PRIu64 " before VIInit, peak pending %u, %s flush pending\n",
           g_retrace_count, g_waits, g_unguarded[UNGUARDED_TRAP] + g_unguarded[UNGUARDED_FULL],
           g_unguarded[UNGUARDED_TRAP], g_unguarded[UNGUARDED_FULL], g_waits_before_init, g_peak_pending,
           g_flush_pending ? "a" : "no");
    print_calls("VI unexpected : ", VI_FN_INTERNAL_FIRST, VI_FN_COUNT);
}
