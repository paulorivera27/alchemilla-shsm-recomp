// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "events.h"
#include "hooks.h"
#include "sc.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"
#include "timers.h"
#include "vi.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NAME_FIRST_INTERNAL 18u
#define NAME_COUNT 26u
#define NAME_STRIDE 0x40u
#define NAME_BASE 0x80101000u
#define OS_SLEEP 0x80102000u
#define OS_WAKEUP 0x80102100u
#define OS_UNMASK 0x80102200u
#define CALLER 0x80100400u
#define STACK 0x80300000u
#define STACK_OTHER 0x80310000u
#define PRE_CALLBACK 0x80100200u
#define POST_CALLBACK 0x80100300u
#define MODE 0x80210000u
#define QUEUE 0x80220000u
#define UNMAPPED 0x70000000u
#define AT_TV_MODE 0x10u
#define AT_FB_WIDTH 0x22u
#define AT_EFB_HEIGHT 0x30u
#define LOMEM_TV_FORMAT 0x800000CCu
#define LOMEM_PREV_MASK 0x800000C4u
#define LOMEM_CURRENT_MASK 0x800000C8u
#define VIDEO_BIT 0x80u
#define START_TB 1000ull
#define TEXT_MAX (1u << 20)
#define CALLS_MAX 8u

enum {
    N_INIT,
    N_WAIT,
    N_SET_PRE,
    N_SET_POST,
    N_RETRACE_COUNT,
    N_NEXT_FIELD,
    N_CURRENT_LINE,
    N_TV_FORMAT,
    N_SCAN_MODE,
    N_CONFIGURE,
    N_PAN,
    N_FLUSH,
    N_NEXT_FB,
    N_BLACK,
    N_RESET_DIMMING,
    N_RESET_IDLE,
    N_RGB_MODE,
    N_GAMMA,
};

static const char* const g_names[NAME_COUNT] = {
    "VIInit",
    "VIWaitForRetrace",
    "VISetPreRetraceCallback",
    "VISetPostRetraceCallback",
    "VIGetRetraceCount",
    "VIGetNextField",
    "VIGetCurrentLine",
    "VIGetTvFormat",
    "VIGetScanMode",
    "VIConfigure",
    "VIConfigurePan",
    "VIFlush",
    "VISetNextFrameBuffer",
    "VISetBlack",
    "VIResetDimmingCount",
    "__VIResetRFIdle",
    "__VISetRGBModeImm",
    "vi_set_gamma",
    "__VIRetraceHandler",
    "getTiming",
    "__VIInit",
    "setFbbRegs",
    "setHorizontalRegs",
    "setVerticalRegs",
    "VIGetDTVStatus",
    "VISetTimeToDimming",
};

typedef struct Call {
    u32 fn;
    u32 arg;
} Call;

typedef struct Maps {
    const char* omit_map;
    const char* omit_verified;
    const char* shift_verified;
} Maps;

static CPUState g_cpu;
static SymMap g_map;
static SymMap g_verified;
static u64 g_tb;
static char g_base[256];
static char g_log_path[300];
static char g_out_path[300];
static Call g_calls[CALLS_MAX];
static u32 g_call_count;
static u32 g_configured;
static u32 g_tv_mode;
static u32 g_width;
static u32 g_height;
static u32 g_sequence;
static u32 g_input_at;
static u32 g_retrace_at;
static bool g_work_before_observers;

/** Records the mode the native video library passes on. */
static void configured(u32 tv_mode, u32 fb_width, u32 efb_height) {
    g_configured++;
    g_tv_mode = tv_mode;
    g_width = fb_width;
    g_height = efb_height;
}

/** Records each delivered callback and its first argument instead of running guest code. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    if (g_call_count < CALLS_MAX) {
        g_calls[g_call_count].fn = fn;
        g_calls[g_call_count].arg = argc ? args[0] : 0;
    }
    g_call_count++;
    return true;
}

/** Records, at the input observer, that the retrace work had already queued its callbacks. */
static void input_observer(u64 retrace) {
    (void)retrace;
    g_work_before_observers = events_pending();
    g_input_at = ++g_sequence;
}

static void retrace_observer(u64 retrace) {
    (void)retrace;
    g_retrace_at = ++g_sequence;
}

/** Delivers the queued callbacks and returns how many ran. */
static u32 deliver(void) {
    g_call_count = 0;
    g_cpu.msr |= PPC_MSR_EE;
    g_cpu.gpr[1] = STACK;
    events_deliver(&g_cpu);
    return g_call_count;
}

static bool call_is(u32 i, u32 fn, u32 arg) {
    return i < g_call_count && i < CALLS_MAX && g_calls[i].fn == fn && g_calls[i].arg == arg;
}

/** Returns the timebase n retrace periods after START_TB. */
static u64 retrace_at(u64 n) {
    return START_TB + n * TIMERS_TIMEBASE_HZ * 1001ull / 60000ull;
}

/** Returns the address the test map gives name. */
static u32 address_of(const char* name) {
    for (u32 i = 0; i < NAME_COUNT; i++)
        if (strcmp(name, g_names[i]) == 0)
            return NAME_BASE + i * NAME_STRIDE;
    if (strcmp(name, "OSSleepThread") == 0)
        return OS_SLEEP;
    if (strcmp(name, "OSWakeupThread") == 0)
        return OS_WAKEUP;
    return OS_UNMASK;
}

/** Fills map with every name of the test, leaving out omit and moving shift by 4 bytes. */
static void fill_map(SymMap* map, const char* omit, const char* shift) {
    free(map->entries);
    memset(map, 0, sizeof(*map));
    map->capacity = 64;
    map->entries = (SymMapEntry*)calloc(map->capacity, sizeof(SymMapEntry));
    const char* const os[] = {"OSSleepThread", "OSWakeupThread", "__OSUnmaskInterrupts"};
    for (u32 i = 0; i < NAME_COUNT + 3u; i++) {
        const char* name = i < NAME_COUNT ? g_names[i] : os[i - NAME_COUNT];
        if (omit && strcmp(omit, name) == 0)
            continue;
        const u32 shifted = shift && strcmp(shift, name) == 0 ? 4u : 0u;
        test_sym_add(map, address_of(name) + shifted, 4, name);
    }
}

/** Returns the size of the captured standard error so far. */
static long log_mark(void) {
    fflush(stderr);
    struct stat st;
    return stat(g_log_path, &st) == 0 ? (long)st.st_size : 0;
}

/** Returns the captured standard error after mark. */
static const char* log_text(long mark) {
    static char text[TEXT_MAX];
    fflush(stderr);
    FILE* f = fopen(g_log_path, "rb");
    if (!f)
        return "";
    fseek(f, mark, SEEK_SET);
    const size_t n = fread(text, 1, sizeof(text) - 1u, f);
    text[n] = 0;
    fclose(f);
    return text;
}

/** Counts the occurrences of needle in the captured standard error after mark. */
static u32 count_since(long mark, const char* needle) {
    u32 n = 0;
    for (const char* p = log_text(mark); (p = strstr(p, needle)) != NULL; p += strlen(needle))
        n++;
    return n;
}

/** Which report to capture. */
typedef enum Report {
    REPORT_VI,
    REPORT_SC,
    REPORT_TIMERS,
} Report;

/** Runs a report with standard output redirected and returns its text. */
static const char* report_text(Report which) {
    static char text[TEXT_MAX];
    fflush(stdout);
    const int saved = dup(1);
    const int fd = open(g_out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dup2(fd, 1);
    close(fd);
    if (which == REPORT_VI)
        vi_native_report();
    else if (which == REPORT_SC)
        sc_report();
    else
        timers_report(&g_cpu);
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    FILE* f = fopen(g_out_path, "rb");
    const size_t n = f ? fread(text, 1, sizeof(text) - 1u, f) : 0;
    text[n] = 0;
    if (f)
        fclose(f);
    return text;
}

/** Returns true when the report text holds needle. */
static bool report_has(Report which, const char* needle) {
    return strstr(report_text(which), needle) != NULL;
}

/** Calls the hooked function name through the dispatcher with the given link register and stack; returns r3. */
static u32 call_with(const char* name, u32 lr, u32 sp, u32 a0, u32 a1, u32 a2, u32 a3) {
    g_cpu.timebase = g_tb;
    g_cpu.lr = lr;
    g_cpu.gpr[1] = sp;
    g_cpu.gpr[3] = a0;
    g_cpu.gpr[4] = a1;
    g_cpu.gpr[5] = a2;
    g_cpu.gpr[6] = a3;
    g_cpu.pc = address_of(name);
    check(hooks_dispatch(&g_cpu, g_cpu.pc), "a native video function replaces the game's");
    return g_cpu.gpr[3];
}

/** Calls the hooked function name with one argument; the caller is CALLER. */
static u32 call(const char* name, u32 a0) {
    return call_with(name, CALLER, STACK, a0, 0, 0, 0);
}

/** Returns true when the last call returned to its caller. */
static bool returned(void) {
    return g_cpu.pc == CALLER;
}

/** Writes a render mode object at the synthetic offsets. */
static void write_mode(u32 object, u32 tv_mode, u16 width, u16 height) {
    mem_write32(&g_cpu, object + AT_TV_MODE, tv_mode);
    mem_write16(&g_cpu, object + AT_FB_WIDTH, width);
    mem_write16(&g_cpu, object + AT_EFB_HEIGHT, height);
}

/** Configures one render mode and returns whether the call returned to its caller. */
static bool configure(u32 tv_mode, u16 width, u16 height) {
    write_mode(MODE, tv_mode, width, height);
    call("VIConfigure", MODE);
    return returned();
}

/** Polls the timers at tb with external interrupts on. */
static void poll_at(u64 tb) {
    g_cpu.timebase = tb;
    g_cpu.msr |= PPC_MSR_EE;
    if (g_cpu.timebase >= g_timers_due)
        timers_poll(&g_cpu);
}

/** Registers native video against fresh maps, a fresh hook table and fresh timers. */
static bool fresh_with(const Maps* maps, const ViRenderModeLayout* layout, u32 queue, ViConfigureFn receiver) {
    fill_map(&g_map, maps ? maps->omit_map : NULL, NULL);
    fill_map(&g_verified, maps ? maps->omit_verified : NULL, maps ? maps->shift_verified : NULL);
    hooks_init(&g_map);
    timers_hooks_init(&g_map);
    events_set_runner(record_call);
    timers_set_input_observer(NULL);
    timers_set_retrace_observer(NULL);
    g_configured = 0;
    return vi_native_register(&g_cpu, &g_map, &g_verified, layout, receiver, queue);
}

/** Registers native video with the synthetic layout and the wait queue at QUEUE. */
static bool fresh(void) {
    static const ViRenderModeLayout layout = {AT_TV_MODE, AT_FB_WIDTH, AT_EFB_HEIGHT};
    return fresh_with(NULL, &layout, QUEUE, configured);
}

/** Returns true when no replaced name of the library has a handler. */
static bool nothing_hooked(void) {
    for (u32 i = 0; i < NAME_COUNT; i++)
        if (hooks_has_handler(address_of(g_names[i])))
            return false;
    return !hooks_has_handler(OS_UNMASK);
}

/** Calls VIInit at tb, the game's first call, and returns to the step after its tail call. */
static void init_at(u64 tb) {
    g_tb = tb;
    call("VIInit", 0);
}

static void test_registration(void) {
    mem_write32(&g_cpu, QUEUE, 0xDEADBEEFu);
    mem_write32(&g_cpu, QUEUE + 4u, 0xFEEDF00Du);
    long mark = log_mark();
    check(fresh(), "registration succeeds with every name usable");
    check(log_text(mark)[0] == 0, "a good registration prints nothing");
    for (u32 i = 0; i < NAME_COUNT; i++)
        check(hooks_replaced(address_of(g_names[i])), "every name of the library is replaced");
    check(hooks_has_handler(OS_UNMASK) && !hooks_replaced(OS_UNMASK),
          "the unmask function gets a filter, not a replacement");
    check(mem_read32(&g_cpu, QUEUE) == 0 && mem_read32(&g_cpu, QUEUE + 4u) == 0, "the wait queue starts empty");
    u64 periods = 0;
    u64 into = 0;
    u64 length = 0;
    check(!timers_retrace_phase(START_TB, &periods, &into, &length), "the tick is off until VIInit");
    check(report_has(REPORT_TIMERS, "retraces      : off (VIInit has not been called)\n"),
          "the timers report says VIInit has not been called");
    check(report_has(REPORT_VI, "VI calls      : none\n"), "no calls are reported before any call");
    check(report_has(REPORT_VI, "VI state      : VIInit not called; native count 0, 0 waits"),
          "the state line says VIInit has not been called");

    const Maps no_sleep = {"OSSleepThread", NULL, NULL};
    const Maps no_wakeup = {"OSWakeupThread", NULL, NULL};
    const Maps no_unmask = {"__OSUnmaskInterrupts", NULL, NULL};
    const ViRenderModeLayout layout = {AT_TV_MODE, AT_FB_WIDTH, AT_EFB_HEIGHT};
    const struct {
        Maps maps;
        const char* why;
    } refusals[] = {
        {no_sleep, "OSSleepThread is not in the symbol map"},
        {no_wakeup, "OSWakeupThread is not in the symbol map"},
        {no_unmask, "__OSUnmaskInterrupts is not in the symbol map"},
        {{"VIFlush", NULL, NULL}, "VIFlush is not in the symbol map"},
        {{NULL, "VIGetCurrentLine", NULL}, "VIGetCurrentLine is not in the verified map"},
        {{NULL, NULL, "VIConfigurePan"}, "VIConfigurePan is not in the verified map at the address"},
        {{"vi_set_gamma", NULL, NULL}, "vi_set_gamma is not in the symbol map"},
    };
    for (u32 i = 0; i < sizeof(refusals) / sizeof(refusals[0]); i++) {
        mark = log_mark();
        check(!fresh_with(&refusals[i].maps, &layout, QUEUE, configured),
              "registration refuses a missing or unverified name");
        check(count_since(mark, refusals[i].why) == 1, refusals[i].why);
        check(count_since(mark, "\n") == 1, "one stderr line per reason");
        check(nothing_hooked(), "nothing is hooked after a refusal");
    }

    mark = log_mark();
    check(!fresh_with(NULL, NULL, QUEUE, configured), "registration refuses a missing layout");
    check(count_since(mark, "the layout has no render mode keys") == 1 && nothing_hooked(),
          "the missing layout is reported and nothing is hooked");

    mark = log_mark();
    check(!fresh_with(NULL, &layout, 0, configured), "registration refuses when the wait queue cannot be reserved");
    check(count_since(mark, "no guest memory for the retrace wait queue") == 1 && nothing_hooked(),
          "the failed reservation is reported and nothing is hooked");
    mark = log_mark();
    check(!fresh_with(NULL, &layout, UNMAPPED, configured), "registration refuses a wait queue outside guest memory");
    check(nothing_hooked(), "nothing is hooked after an unmapped queue");

    fill_map(&g_map, NULL, NULL);
    fill_map(&g_verified, NULL, NULL);
    hooks_init(&g_map);
    hooks_filter(&g_map, "__OSUnmaskInterrupts", NULL);
    mark = log_mark();
    check(!vi_native_register(&g_cpu, &g_map, &g_verified, &layout, configured, QUEUE),
          "registration refuses when __OSUnmaskInterrupts has a handler");
    check(count_since(mark, "__OSUnmaskInterrupts already has a handler") == 1, "the handler clash is reported");
    check(!hooks_has_handler(address_of("VIInit")), "nothing else is hooked after the clash");

    hooks_init(&g_map);
    hooks_filter(&g_map, "VIWaitForRetrace", NULL);
    mark = log_mark();
    check(!vi_native_register(&g_cpu, &g_map, &g_verified, &layout, configured, QUEUE),
          "registration refuses when a video name already has a handler");
    check(count_since(mark, "VIWaitForRetrace already has a handler") == 1, "the video name clash is reported");
    check(!hooks_has_handler(address_of("VIInit")), "nothing else is hooked after the video name clash");

    const Maps no_internal = {"getTiming", NULL, NULL};
    mark = log_mark();
    check(fresh_with(&no_internal, &layout, QUEUE, configured), "an internal name that is not usable does not refuse");
    check(count_since(mark, "getTiming is not in the symbol map; not replaced") == 1, "the skipped name is reported");
    check(!hooks_has_handler(address_of("getTiming")) && hooks_replaced(address_of("setFbbRegs")),
          "the other internal names are still replaced");
    const Maps unverified_internal = {NULL, "setVerticalRegs", NULL};
    check(fresh_with(&unverified_internal, &layout, QUEUE, configured) &&
              !hooks_has_handler(address_of("setVerticalRegs")),
          "an internal name missing from the verified map is skipped");
}

static void test_before_init(void) {
    mem_write32(&g_cpu, LOMEM_TV_FORMAT, 1);
    check(fresh(), "registration for the pre-init state");
    g_tb = START_TB;
    check(call("VIGetTvFormat", 0) == 1 && returned(), "the TV format before VIInit comes from low memory");
    check(call("VIGetRetraceCount", 0) == 0, "the retrace count is 0 before VIInit");
    check(call("VIGetScanMode", 0) == 0, "the scan mode is interlaced before any configure");
    check(call("VIGetNextField", 0) == 1, "the next field is 1 before the tick starts");
    g_tb = START_TB + 5000u;
    check(call("VIGetCurrentLine", 0) == 0, "the line is 0 before the tick starts");
    check(vi_native_black(), "black is on before VIInit");
    check(call("VISetPreRetraceCallback", PRE_CALLBACK) == 0, "no pre-retrace callback is set before the first set");
    check(call("VISetPostRetraceCallback", POST_CALLBACK) == 0, "no post-retrace callback is set before the first set");
    mem_write32(&g_cpu, LOMEM_TV_FORMAT, 0);
}

static void test_init(void) {
    mem_write32(&g_cpu, LOMEM_TV_FORMAT, 0);
    check(fresh(), "registration for VIInit");
    check(report_has(REPORT_SC, "SC calls      : none\n"), "SC has no calls before VIInit");
    mem_write32(&g_cpu, LOMEM_TV_FORMAT, 2);
    g_cpu.msr = 0;
    init_at(START_TB);
    check(g_cpu.pc == OS_UNMASK && g_cpu.gpr[3] == VIDEO_BIT && g_cpu.lr == CALLER,
          "VIInit continues at __OSUnmaskInterrupts with the video bit and keeps the caller's link register");
    u64 periods = 0;
    u64 into = 0;
    u64 length = 0;
    check(timers_retrace_phase(START_TB + 10u, &periods, &into, &length) && periods == 0 && into == 10u,
          "the tick starts at VIInit");
    check(g_timers_due == retrace_at(1), "the first retrace is one period after VIInit");
    check(call("VIGetTvFormat", 0) == 2, "VIInit takes the TV format from low memory");
    check(report_has(REPORT_SC, "SCGetDisplayOffsetH 1, SCGetScreenSaverMode 1"),
          "VIInit asks native SC for the display offset and the screen saver mode");
    check(report_has(REPORT_VI, "VI state      : SC display offset 0, screen saver 0; native count 0"),
          "the report shows the two SC inputs");
    check(report_has(REPORT_TIMERS, "retraces      : 0 signalled, 0 held while masked (native count 0)\n"),
          "the timers report shows the native count");

    check(!hooks_dispatch(&g_cpu, g_cpu.pc), "the tail call target runs the game's unmask function");
    check(g_cpu.lr == CALLER, "the unmask filter leaves the link register while nothing is held");

    g_tb = START_TB + 700u;
    call("VIInit", 0);
    check(returned(), "a second VIInit returns at once");
    check(timers_retrace_phase(START_TB + 10u, &periods, &into, &length) && into == 10u,
          "a second VIInit does not restart the tick");
    check(report_has(REPORT_VI, "VIInit 2"), "both VIInit calls are counted");
    check(report_has(REPORT_SC, "SCGetDisplayOffsetH 1, SCGetScreenSaverMode 1"),
          "a second VIInit does not ask SC again");

    mem_write32(&g_cpu, LOMEM_TV_FORMAT, 9);
    check(fresh(), "registration for a bad TV format");
    const long mark = log_mark();
    init_at(START_TB);
    check(call("VIGetTvFormat", 0) == 0, "a TV format above 8 is taken as NTSC");
    check(count_since(mark, "the TV format in low memory is above 8") == 1, "the bad TV format is reported");
    mem_write32(&g_cpu, LOMEM_TV_FORMAT, 8);
    check(fresh(), "registration for the largest TV format");
    init_at(START_TB);
    check(call("VIGetTvFormat", 0) == 8, "TV format 8 is accepted");
    mem_write32(&g_cpu, LOMEM_TV_FORMAT, 0);
}

static void test_retrace(void) {
    mem_write32(&g_cpu, LOMEM_PREV_MASK, 0);
    mem_write32(&g_cpu, LOMEM_CURRENT_MASK, 0);
    check(fresh(), "registration for retraces");
    deliver();
    timers_set_input_observer(input_observer);
    timers_set_retrace_observer(retrace_observer);
    init_at(START_TB);
    g_sequence = 0;

    check(call("VISetPreRetraceCallback", PRE_CALLBACK) == 0, "the first pre-retrace callback replaces none");
    check(call("VISetPostRetraceCallback", POST_CALLBACK) == 0, "the first post-retrace callback replaces none");
    check(call("VISetPreRetraceCallback", PRE_CALLBACK + 4u) == PRE_CALLBACK, "a callback swap returns the old one");
    check(call("VISetPreRetraceCallback", PRE_CALLBACK) == PRE_CALLBACK + 4u, "the swap back returns the other");
    poll_at(retrace_at(1));
    check(timers_retraces() == 1, "the first retrace is signalled");
    check(g_work_before_observers && g_input_at == 1 && g_retrace_at == 2,
          "the retrace work runs before the input observer, which runs before the retrace observer");
    check(deliver() == 3, "a retrace queues the two callbacks and the wake-up");
    check(call_is(0, PRE_CALLBACK, 1) && call_is(1, POST_CALLBACK, 1) && call_is(2, OS_WAKEUP, QUEUE),
          "pre, post and the wake-up of the wait queue run in that order with the new count");
    check(call("VIGetRetraceCount", 0) == 1, "the native count is 1");

    call("VISetPreRetraceCallback", 0);
    poll_at(retrace_at(2));
    check(deliver() == 2 && call_is(0, POST_CALLBACK, 2) && call_is(1, OS_WAKEUP, QUEUE),
          "a removed pre-retrace callback is not posted");
    call("VISetPostRetraceCallback", 0);
    poll_at(retrace_at(3));
    check(deliver() == 1 && call_is(0, OS_WAKEUP, QUEUE), "with no callbacks only the wake-up is posted");

    poll_at(retrace_at(10) + 5u);
    check(call("VIGetRetraceCount", 0) == 4, "retraces merged by a late poll count once");
    deliver();
    check(report_has(REPORT_TIMERS, "(native count 4)"), "the timers report shows the native count");

    mem_write32(&g_cpu, LOMEM_PREV_MASK, VIDEO_BIT);
    poll_at(retrace_at(11));
    check(timers_retraces() == 4 && call("VIGetRetraceCount", 0) == 4,
          "no retrace while the OS masks the video interrupt");
    g_cpu.lr = CALLER;
    g_cpu.gpr[1] = STACK;
    g_cpu.pc = OS_UNMASK;
    check(!hooks_dispatch(&g_cpu, OS_UNMASK) && g_cpu.lr == HOOKS_RETURN_TRAP,
          "a held retrace watches the unmask return");
    mem_write32(&g_cpu, LOMEM_PREV_MASK, 0);
    g_cpu.pc = g_cpu.lr;
    check(hooks_return(&g_cpu) && g_cpu.pc == CALLER, "the unmask return resumes at the caller");
    check(g_timers_due == 0, "the held retrace is released when the unmask returns");
    poll_at(retrace_at(11));
    check(call("VIGetRetraceCount", 0) == 5, "the held retrace is signalled once it is released");
    deliver();

    const char* callbacks[] = {"VISetPreRetraceCallback", "VISetPostRetraceCallback"};
    for (u32 i = 0; i < 2; i++) {
        const long mark = log_mark();
        call(callbacks[i], UNMAPPED);
        call(callbacks[i], UNMAPPED + 4u);
        check(count_since(mark, "is not a mapped guest address; stored anyway") == 1,
              "an unmapped callback address is reported once per callback");
        check(call(callbacks[i], 0) == UNMAPPED + 4u, "an unmapped callback address is stored");
    }
}

static void test_getters(void) {
    check(fresh(), "registration for the getters");
    init_at(START_TB);
    check(call("VIGetNextField", 0) == 1, "the next field in period 0 is 1");
    g_tb = retrace_at(1) - 1u;
    check(call("VIGetNextField", 0) == 1, "the field holds to the end of the period");
    g_tb = retrace_at(1);
    check(call("VIGetNextField", 0) == 0, "the field alternates with each period");
    g_tb = retrace_at(2);
    check(call("VIGetNextField", 0) == 1, "the field alternates back");
    check(call("VIGetCurrentLine", 0) == 0, "a period starts at line 0");
    g_tb = retrace_at(2) + (retrace_at(3) - retrace_at(2)) / 2u + 1u;
    check(call("VIGetCurrentLine", 0) == 131, "half a field is line 131");
    g_tb = retrace_at(3) - 1u;
    check(call("VIGetCurrentLine", 0) == 262, "a field ends at line 262");

    check(configure(6, 608, 448), "VIConfigure returns to its caller");
    check(call("VIGetScanMode", 0) == 2, "the scan mode follows the configured mode");
    g_tb = retrace_at(2) + (retrace_at(3) - retrace_at(2)) / 2u + 1u;
    check(call("VIGetCurrentLine", 0) == 262, "half a progressive frame is line 262");
    g_tb = retrace_at(3) - 1u;
    check(call("VIGetCurrentLine", 0) == 524, "a progressive frame ends at line 524");
    g_tb = START_TB;
}

static void test_configure(void) {
    check(fresh(), "registration for VIConfigure");
    init_at(START_TB);
    long mark = log_mark();
    check(configure(6, 608, 448), "an accepted mode returns to its caller");
    check(g_configured == 1 && g_tv_mode == 6 && g_width == 608 && g_height == 448, "the mode is passed on");
    check(call("VIGetScanMode", 0) == 2 && call("VIGetTvFormat", 0) == 1,
          "scan mode and TV format become current at once, without a flush");
    check(log_text(mark)[0] == 0, "an accepted mode prints nothing");

    configure(1, 640, 528);
    check(g_configured == 2 && call("VIGetScanMode", 0) == 1 && call("VIGetTvFormat", 0) == 0,
          "the largest size is accepted");
    configure(0, 1, 1);
    check(g_configured == 3, "the smallest size is accepted");
    configure(8, 600, 400);
    check(g_configured == 4 && call("VIGetTvFormat", 0) == 2 && call("VIGetScanMode", 0) == 0,
          "a mode with format 2 and scan 0");

    configure(3, 640, 480);
    configure(0, 0, 480);
    configure(0, 641, 480);
    configure(0, 640, 0);
    configure(0, 640, 529);
    check(g_configured == 4, "unusable modes are not passed on");
    check(call("VIGetScanMode", 0) == 0 && call("VIGetTvFormat", 0) == 2 && g_tv_mode == 8,
          "unusable modes change nothing");
    check(count_since(mark, "the render mode at") == 5, "each refused mode prints a line");
    check(count_since(mark, "unknown scan mode") == 1 && count_since(mark, "size out of range") == 4,
          "the reason names the scan mode or the size");

    call("VIConfigure", UNMAPPED);
    check(returned() && g_configured == 4, "an unreadable object is refused and returns");
    check(count_since(mark, "(unreadable)") == 1, "an unreadable object is reported");
    call("VIConfigure", 0x80000000u + g_cpu.ram_size - 0x28u);
    check(g_configured == 4 && count_since(mark, "(unreadable)") == 2,
          "an object whose last field is not mapped is refused whole");

    for (u32 i = 0; i < 20; i++)
        configure(0, 0, 0);
    check(count_since(mark, "the render mode at") == 16, "refused modes print at most 16 lines");
    check(report_has(REPORT_VI, "settings   : TV format 2, scan 0, 600x400, black 1"),
          "the settings line shows the last accepted mode");
    check(report_has(REPORT_VI, ", 27 render modes refused"), "every refused mode is counted");

    const ViRenderModeLayout layout = {AT_TV_MODE, AT_FB_WIDTH, AT_EFB_HEIGHT};
    check(fresh_with(NULL, &layout, QUEUE, NULL), "registration with no configure receiver");
    configure(2, 640, 480);
    check(g_configured == 0 && call("VIGetScanMode", 0) == 2, "a mode is noted with no receiver");
}

static void test_flush(void) {
    mem_write32(&g_cpu, LOMEM_PREV_MASK, 0);
    check(fresh(), "registration for the flush");
    deliver();
    init_at(START_TB);
    check(report_has(REPORT_VI, "pan 0,0 0x0"), "the pan starts empty");
    configure(6, 608, 448);
    call_with("VIConfigurePan", CALLER, STACK, 3, 4, 5, 6);
    check(returned(), "VIConfigurePan returns");
    call("VISetNextFrameBuffer", 0x80500000u);
    call("VISetNextFrameBuffer", 0x80500000u);
    call("VISetBlack", 0);
    check(vi_native_black(), "black stays on until a retrace follows a flush");
    poll_at(retrace_at(1));
    deliver();
    check(vi_native_black() && report_has(REPORT_VI, "pan 0,0 0x0"), "a retrace without a flush changes nothing");
    check(report_has(REPORT_VI,
                     "VI settings   : TV format 1, scan 2, 608x448, black 1, pan 0,0 0x0, 1 frame buffer changes"),
          "the pending frame buffer is counted once for two equal sets");
    call("VIFlush", 0);
    check(returned() && g_cpu.gpr[3] == 0, "VIFlush returns and leaves r3");
    check(vi_native_black() && report_has(REPORT_VI, "pan 0,0 0x0") && report_has(REPORT_VI, "a flush pending"),
          "the flush alone changes nothing");
    poll_at(retrace_at(2));
    deliver();
    check(!vi_native_black(), "black is current at the first retrace after the flush");
    check(call("VIGetScanMode", 0) == 2 && call("VIGetTvFormat", 0) == 1 && report_has(REPORT_VI, ", 608x448,"),
          "a configured mode survives a flush");
    check(report_has(REPORT_VI, "pan 3,4 5x6") && report_has(REPORT_VI, "no flush pending"),
          "the pan is current at the first retrace after the flush");
    call("VISetBlack", 7);
    call("VIFlush", 0);
    poll_at(retrace_at(3));
    deliver();
    check(vi_native_black(), "any non-zero argument turns black on");
    call_with("VIConfigurePan", CALLER, STACK, 0x10001, 2, 3, 4);
    call("VIFlush", 0);
    poll_at(retrace_at(4));
    check(report_has(REPORT_VI, "pan 1,2 3x4"), "the pan values are 16-bit");
    deliver();
}

static void test_other(void) {
    check(fresh(), "registration for the setters");
    check(call("VIResetDimmingCount", 0) == 1 && returned(), "VIResetDimmingCount answers TRUE");
    check(call("__VIResetRFIdle", 0) == 1 && returned(), "__VIResetRFIdle answers TRUE");
    check(call("__VISetRGBModeImm", 0x1234) == 0x1234 && returned(), "__VISetRGBModeImm does nothing");
    long mark = log_mark();
    call("vi_set_gamma", 22);
    check(returned() && report_has(REPORT_VI, ", gamma 22,"), "the gamma is stored");
    call("vi_set_gamma", 1);
    call("vi_set_gamma", 30);
    check(report_has(REPORT_VI, ", gamma 30,") && log_text(mark)[0] == 0, "gamma 1 and 30 are valid and not reported");
    call("vi_set_gamma", 0);
    call("vi_set_gamma", 31);
    check(report_has(REPORT_VI, ", gamma 31,"), "a gamma outside 1 to 30 is stored");
    check(count_since(mark, "outside 1 to 30; stored anyway") == 1, "a gamma outside 1 to 30 is reported once");
    check(report_has(REPORT_VI,
                     "VI calls      : VIResetDimmingCount 1, __VIResetRFIdle 1, __VISetRGBModeImm 1, vi_set_gamma 5\n"),
          "each call is counted under its name and names with no calls are left out");
}

static void test_wait(void) {
    check(fresh(), "registration for the wait");
    const long before = log_mark();
    g_cpu.msr = PPC_MSR_EE;
    const u32 result = call("VIWaitForRetrace", 0);
    check(result == QUEUE && g_cpu.pc == OS_SLEEP, "a wait before VIInit sleeps on the wait queue");
    check(count_since(before, "before VIInit") == 1, "a wait before VIInit is reported");
    check(report_has(REPORT_VI, ", 1 before VIInit"), "a wait before VIInit is counted");
    g_cpu.pc = g_cpu.lr;
    hooks_return(&g_cpu);

    init_at(START_TB);
    g_cpu.msr = PPC_MSR_EE | 0x1000u;
    const u32 queue = call_with("VIWaitForRetrace", CALLER, STACK, 0, 0, 0, 0);
    check(queue == QUEUE && g_cpu.pc == OS_SLEEP, "the wait continues at OSSleepThread with the wait queue");
    check(!(g_cpu.msr & PPC_MSR_EE) && (g_cpu.msr & 0x1000u), "the wait clears only the interrupt enable bit");
    check(g_cpu.lr == HOOKS_RETURN_TRAP, "the wait sets a return trap");
    g_cpu.pc = g_cpu.lr;
    check(hooks_return(&g_cpu) && g_cpu.pc == CALLER, "the sleep returns to the caller through the trap");
    check((g_cpu.msr & PPC_MSR_EE) && (g_cpu.msr & 0x1000u), "the caller's interrupt enable bit comes back");

    g_cpu.msr = 0x1000u;
    call("VIWaitForRetrace", 0);
    g_cpu.pc = g_cpu.lr;
    hooks_return(&g_cpu);
    check(!(g_cpu.msr & PPC_MSR_EE) && (g_cpu.msr & 0x1000u), "a caller that had interrupts off gets them off again");

    g_cpu.msr = PPC_MSR_EE;
    call_with("VIWaitForRetrace", CALLER, STACK, 0, 0, 0, 0);
    const u32 first_lr = g_cpu.lr;
    check(first_lr == HOOKS_RETURN_TRAP, "the first of two waiters is trapped");
    g_cpu.msr = 0;
    call_with("VIWaitForRetrace", CALLER, STACK_OTHER, 0, 0, 0, 0);
    check(g_cpu.lr == HOOKS_RETURN_TRAP && hooks_returns_mark() == 2, "two waiters are pending");
    g_cpu.msr = 0;
    g_cpu.gpr[1] = STACK;
    g_cpu.pc = HOOKS_RETURN_TRAP;
    check(hooks_return(&g_cpu) && (g_cpu.msr & PPC_MSR_EE), "the first waiter gets its own enable bit back");
    g_cpu.msr = PPC_MSR_EE;
    g_cpu.gpr[1] = STACK_OTHER;
    g_cpu.pc = HOOKS_RETURN_TRAP;
    check(hooks_return(&g_cpu) && !(g_cpu.msr & PPC_MSR_EE), "the second waiter gets its own enable bit back");
    check(report_has(REPORT_VI, "peak pending 2"), "the peak number of pending returns is reported");

    long mark = log_mark();
    g_cpu.msr = PPC_MSR_EE;
    call_with("VIWaitForRetrace", HOOKS_RETURN_TRAP, STACK, 0, 0, 0, 0);
    check(g_cpu.pc == OS_SLEEP && (g_cpu.msr & PPC_MSR_EE) && g_cpu.lr == HOOKS_RETURN_TRAP && g_cpu.gpr[3] == QUEUE,
          "a wait whose link register is the trap continues unguarded without touching interrupts");
    check(count_since(mark, "without guard: the return address is already a return trap") == 1,
          "the unguarded wait is reported with its reason");
    check(report_has(REPORT_VI, "1 without guard (1 return trap, 0 no free trap)"), "the unguarded wait is counted");

    for (u32 i = 0; i < 16u; i++) {
        g_cpu.lr = CALLER;
        g_cpu.gpr[1] = STACK + i * 16u;
        hooks_after(&g_cpu, NULL, NULL);
    }
    mark = log_mark();
    g_cpu.msr = PPC_MSR_EE;
    call_with("VIWaitForRetrace", CALLER, STACK, 0, 0, 0, 0);
    check(g_cpu.pc == OS_SLEEP && g_cpu.lr == CALLER && (g_cpu.msr & PPC_MSR_EE),
          "a wait with no free return trap continues unguarded");
    check(count_since(mark, "without guard: no return trap is free") == 1, "the full table is reported");
    check(report_has(REPORT_VI, "2 without guard (1 return trap, 1 no free trap)"), "both refusals are counted");
    check(report_has(REPORT_VI, "peak pending 16"), "the peak counts a full table");
    hooks_drop_returns(0);
    check(report_has(REPORT_VI, ", 7 waits"), "every wait is counted");
}

static void test_wait_lines(void) {
    check(fresh(), "registration for the wait report lines");
    long mark = log_mark();
    for (u32 i = 0; i < 20; i++) {
        call("VIWaitForRetrace", 0);
        g_cpu.pc = g_cpu.lr;
        hooks_return(&g_cpu);
    }
    check(count_since(mark, "before VIInit") == 16, "waits before VIInit print at most 16 lines");
    mark = log_mark();
    call_with("VIWaitForRetrace", HOOKS_RETURN_TRAP, STACK, 0, 0, 0, 0);
    check(count_since(mark, "without guard") == 1, "early waits do not use up the lines of the unguarded waits");
    for (u32 i = 0; i < 20; i++)
        call_with("VIWaitForRetrace", HOOKS_RETURN_TRAP, STACK, 0, 0, 0, 0);
    check(count_since(mark, "without guard") == 16, "unguarded waits print at most 16 lines");

    setenv("ALCHEMILLA_VI_LOG", "1", 1);
    check(fresh(), "registration for the wait log");
    init_at(START_TB);
    mark = log_mark();
    call("VIWaitForRetrace", 0);
    check(count_since(mark, "VIWaitForRetrace() guarded") == 1, "a guarded wait is logged as guarded");
    hooks_drop_returns(0);
    call_with("VIWaitForRetrace", HOOKS_RETURN_TRAP, STACK, 0, 0, 0, 0);
    check(count_since(mark, "unguarded (link register already the trap)") == 1, "a trapped link register is logged");
    for (u32 i = 0; i < 16u; i++) {
        g_cpu.lr = CALLER;
        g_cpu.gpr[1] = STACK + i * 16u;
        hooks_after(&g_cpu, NULL, NULL);
    }
    call("VIWaitForRetrace", 0);
    check(count_since(mark, "unguarded (no free trap)") == 1 && count_since(mark, "() waiting") == 0,
          "a wait refused for a full trap table is logged as such");
    hooks_drop_returns(0);
    unsetenv("ALCHEMILLA_VI_LOG");
}

static void test_internal(void) {
    check(fresh(), "registration for the internal names");
    u8* before = (u8*)malloc(g_cpu.ram_size);
    check(before != NULL, "memory for a snapshot");
    if (!before)
        return;
    memcpy(before, g_cpu.ram, g_cpu.ram_size);
    const long mark = log_mark();
    for (u32 i = NAME_FIRST_INTERNAL; i < NAME_COUNT; i++) {
        g_cpu.gpr[3] = 0x77;
        call_with(g_names[i], CALLER, STACK, 0x77, 0, 0, 0);
        check(g_cpu.gpr[3] == 0 && returned(), "an internal name returns 0 to its caller");
        check(count_since(mark, g_names[i]) == 1, "an internal name prints one line per call");
    }
    check(memcmp(before, g_cpu.ram, g_cpu.ram_size) == 0, "the internal names write no guest memory");
    free(before);
    for (u32 i = 0; i < 20; i++)
        call("VISetTimeToDimming", 0);
    check(count_since(mark, "VISetTimeToDimming was entered") == 16, "an internal name prints at most 16 lines");
    const char* report = report_text(REPORT_VI);
    check(strstr(report, "VI unexpected : __VIRetraceHandler 1, getTiming 1, __VIInit 1, setFbbRegs 1, "
                         "setHorizontalRegs 1, setVerticalRegs 1, VIGetDTVStatus 1, VISetTimeToDimming 21\n") != NULL,
          "the internal names are counted on their own line");
}

static void test_log(void) {
    setenv("ALCHEMILLA_VI_LOG", "1", 1);
    check(fresh(), "registration with logging on");
    long mark = log_mark();
    init_at(START_TB);
    call("VIFlush", 0);
    for (u32 i = 0; i < 20; i++) {
        call("VIGetTvFormat", 0);
        call("VIGetRetraceCount", 0);
    }
    check(count_since(mark, "[vi] VIInit") == 1 && count_since(mark, "[vi] VIFlush") == 1, "every call is logged");
    check(count_since(mark, "[vi] VIGetTvFormat") == 16 && count_since(mark, "[vi] VIGetRetraceCount") == 16,
          "the per-frame getters log only their first 16 calls");
    setenv("ALCHEMILLA_VI_LOG", "0", 1);
    mark = log_mark();
    check(fresh(), "registration with logging 0");
    init_at(START_TB);
    check(log_text(mark)[0] == 0, "logging 0 prints nothing");
    setenv("ALCHEMILLA_VI_LOG", "yes", 1);
    mark = log_mark();
    check(fresh(), "registration with a bad logging value");
    check(count_since(mark, "ALCHEMILLA_VI_LOG \"yes\" is not 0 or 1; logging off") == 1,
          "a bad logging value is reported");
    init_at(START_TB);
    check(count_since(mark, "[vi] VIInit") == 0, "a bad logging value leaves logging off");
    unsetenv("ALCHEMILLA_VI_LOG");
}

#define STATE_AT_VERSION 16u
#define STATE_AT_VALUES 24u

/** Loads size bytes of a saved state and returns whether they were accepted. */
static bool state_loads(const uint8_t* data, size_t size) {
    StateIo io;
    state_io_load(&io, data, size);
    vi_state(&io);
    return state_ok(&io);
}

/** Saves the state into io and returns whether that worked. */
static bool state_saves(StateIo* io) {
    state_io_save(io);
    vi_state(io);
    return state_ok(io);
}

/** Returns whether the saved state is refused with value added to the byte at offset. */
static bool state_refused_with(StateIo* saved, size_t offset, uint8_t value) {
    saved->data[offset] = (uint8_t)(saved->data[offset] + value);
    const bool refused = !state_loads(saved->data, saved->size);
    saved->data[offset] = (uint8_t)(saved->data[offset] - value);
    return refused;
}

/** Checks that a truncated state and one of another version are refused. */
static void check_state_refusals(StateIo* saved) {
    check(!state_loads(saved->data, saved->size - 1u) && !state_loads(saved->data, STATE_AT_VALUES + 2u) &&
              !state_loads(saved->data, 0),
          "a truncated state is refused");
    check(state_refused_with(saved, STATE_AT_VERSION, 1), "a state of another version is refused");
}

#define STATE_AT_QUEUE (STATE_AT_VALUES + 1u)
#define STATE_AT_SCAN (STATE_AT_VALUES + 26u)

static void test_state(void) {
    check(fresh(), "registration for a state");
    init_at(START_TB);
    call("VISetPreRetraceCallback", PRE_CALLBACK);
    configure(6, 608, 448);
    poll_at(retrace_at(1));
    poll_at(retrace_at(2));
    deliver();
    call("VISetBlack", 0);
    call("VIFlush", 0);
    StateIo saved;
    check(state_saves(&saved), "a state is saved");

    configure(0, 640, 480);
    call("VISetPreRetraceCallback", 0);
    call("VISetPostRetraceCallback", POST_CALLBACK);
    poll_at(retrace_at(3));
    deliver();
    call("VISetBlack", 1);
    check(!vi_native_black(), "the run went on after the state");
    g_configured = 0;
    check(state_loads(saved.data, saved.size), "the state is loaded");
    check(g_configured == 1 && g_tv_mode == 6 && g_width == 608 && g_height == 448,
          "a load passes the loaded render mode on");
    check(call("VIGetScanMode", 0) == 2 && call("VIGetTvFormat", 0) == 1 && call("VIGetRetraceCount", 0) == 2 &&
              vi_native_black(),
          "the getters answer as at the saved moment");
    poll_at(retrace_at(4));
    check(deliver() == 2 && call_is(0, PRE_CALLBACK, 3) && call_is(1, OS_WAKEUP, QUEUE),
          "the next retrace counts on and runs the saved callback only");
    check(!vi_native_black(), "the flush pending in the state applies at the next retrace");

    check_state_refusals(&saved);
    check(state_refused_with(&saved, STATE_AT_QUEUE, 8), "a state with another wait queue is refused");
    check(state_refused_with(&saved, STATE_AT_SCAN, 1), "a state with an unknown scan mode is refused");
    check(state_loads(saved.data, saved.size), "the unchanged state is still accepted");
    check(fresh() && !state_loads(saved.data, saved.size) && g_configured == 0,
          "a state is refused before VIInit and configures nothing");
    state_io_free(&saved);
}

int main(void) {
    snprintf(g_base, sizeof(g_base), "/tmp/alchemilla-vi-test-XXXXXX");
    if (!mkdtemp(g_base)) {
        perror("mkdtemp");
        return 2;
    }
    snprintf(g_log_path, sizeof(g_log_path), "%s/stderr.log", g_base);
    snprintf(g_out_path, sizeof(g_out_path), "%s/stdout.txt", g_base);
    fflush(stderr);
    const int saved_stderr = dup(2);
    const int log_fd = open(g_log_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (log_fd < 0 || dup2(log_fd, 2) < 0)
        return 2;
    close(log_fd);
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_fail_stream(stdout);
    unsetenv("ALCHEMILLA_VI_LOG");

    if (!cpu_init(&g_cpu))
        return 2;
    test_registration();
    test_before_init();
    test_init();
    test_retrace();
    test_getters();
    test_configure();
    test_flush();
    test_other();
    test_wait();
    test_wait_lines();
    test_internal();
    test_log();
    test_state();

    fflush(stderr);
    dup2(saved_stderr, 2);
    close(saved_stderr);
    if (test_failures())
        printf("stderr of the run: %s (kept)\n", g_log_path);
    else {
        unlink(g_log_path);
        unlink(g_out_path);
        rmdir(g_base);
    }
    free(g_map.entries);
    free(g_verified.entries);
    cpu_free(&g_cpu);
    return test_finish("vi tests passed");
}
