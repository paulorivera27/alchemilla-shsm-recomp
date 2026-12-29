// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "events.h"
#include "hooks.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"
#include "timers.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FAKE_WAKEUP 0x80100000u
#define FAKE_VI_INIT 0x80100100u
#define FAKE_UNMASK 0x80100600u
#define FAKE_COUNT 0x80200000u
#define FAKE_QUEUE 0x80200010u
#define FAKE_PRE_SLOT 0x80200020u
#define FAKE_POST_SLOT 0x80200024u
#define FAKE_CALLER 0x80100400u
#define FAKE_STACK 0x80300000u
#define PREV_INTERRUPT_MASK 0x800000C4u
#define VI_MASK_BIT 0x00000080u
#define START_TB 1000ull
#define TEXT_MAX (1u << 16)

static CPUState g_cpu;
static SymMap g_map;
static char g_base[256];
static char g_log_path[300];
static char g_out_path[300];
static u32 g_work_calls;
static u32 g_count;
static u32 g_sequence;
static u32 g_work_at;
static u32 g_input_at;
static u32 g_retrace_at;

/** The native work of a synthetic source: counts the retrace and notes its place in the order. */
static void work(CPUState* cpu) {
    (void)cpu;
    g_work_calls++;
    g_count++;
    g_work_at = ++g_sequence;
}

static u32 count_value(void) {
    return g_count;
}

static void input_observer(u64 retrace) {
    (void)retrace;
    g_input_at = ++g_sequence;
}

static void retrace_observer(u64 retrace) {
    (void)retrace;
    g_retrace_at = ++g_sequence;
}

/** Returns the timebase n retrace periods after START_TB. */
static u64 retrace_at(u64 n) {
    return START_TB + n * TIMERS_TIMEBASE_HZ * 1001ull / 60000ull;
}

/** Fills the map with the names a retrace tick needs, leaving out those flagged. */
static void make_map(bool guest_slots, bool vi_init, bool unmask) {
    free(g_map.entries);
    memset(&g_map, 0, sizeof(g_map));
    g_map.capacity = 16;
    g_map.entries = (SymMapEntry*)calloc(g_map.capacity, sizeof(SymMapEntry));
    test_sym_add(&g_map, FAKE_WAKEUP, 4, "OSWakeupThread");
    if (vi_init)
        test_sym_add(&g_map, FAKE_VI_INIT, 4, "VIInit");
    if (unmask)
        test_sym_add(&g_map, FAKE_UNMASK, 4, "__OSUnmaskInterrupts");
    if (guest_slots) {
        test_sym_add(&g_map, FAKE_COUNT, 4, "vi_retrace_count");
        test_sym_add(&g_map, FAKE_QUEUE, 4, "vi_retrace_queue");
        test_sym_add(&g_map, FAKE_PRE_SLOT, 4, "vi_pre_retrace_callback");
        test_sym_add(&g_map, FAKE_POST_SLOT, 4, "vi_post_retrace_callback");
    }
}

/** Starts a fresh hook table and fresh timers over a new map. */
static void fresh(bool guest_slots, bool vi_init, bool unmask) {
    make_map(guest_slots, vi_init, unmask);
    hooks_init(&g_map);
    timers_hooks_init(&g_map);
    timers_set_input_observer(NULL);
    timers_set_retrace_observer(NULL);
    g_work_calls = 0;
    g_count = 0;
    g_sequence = 0;
}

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

/** Returns the text timers_report prints. */
static const char* report_text(void) {
    static char text[TEXT_MAX];
    fflush(stdout);
    const int saved = dup(1);
    const int fd = open(g_out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dup2(fd, 1);
    close(fd);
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

/** Polls the timers at tb with external interrupts on. */
static void poll_at(u64 tb) {
    g_cpu.timebase = tb;
    g_cpu.msr |= PPC_MSR_EE;
    if (g_cpu.timebase >= g_timers_due)
        timers_poll(&g_cpu);
}

static void test_setup(void) {
    fresh(false, false, true);
    check(!timers_native_setup(&g_map, NULL, count_value), "a native source needs its work function");
    check(!timers_native_setup(&g_map, work, NULL), "a native source needs its count function");
    check(!hooks_has_handler(FAKE_UNMASK), "a refused set-up hooks nothing");
    fresh(false, false, false);
    check(!timers_native_setup(&g_map, work, count_value), "a native source needs __OSUnmaskInterrupts in the map");
    fresh(false, false, true);
    hooks_filter(&g_map, "__OSUnmaskInterrupts", NULL);
    check(!timers_native_setup(&g_map, work, count_value), "a native source needs __OSUnmaskInterrupts unhooked");

    fresh(false, false, true);
    g_cpu.timebase = START_TB;
    timers_native_start(&g_cpu);
    poll_at(retrace_at(3));
    check(timers_retraces() == 0 && g_work_calls == 0, "a start without a set-up does nothing");

    fresh(false, false, true);
    check(timers_native_setup(&g_map, work, count_value), "the native source is set up without the guest slots");
    check(hooks_has_handler(FAKE_UNMASK), "the set-up hooks __OSUnmaskInterrupts");
    check(g_timers_due == TIMERS_NO_DEADLINE, "nothing is due before the start");
    poll_at(retrace_at(3));
    check(timers_retraces() == 0 && g_work_calls == 0, "no retrace before the start");
    check(strstr(report_text(), "retraces      : off (VIInit has not been called)\n") != NULL,
          "the report says VIInit has not been called before the start");
}

static void test_tick(void) {
    fresh(false, false, true);
    timers_native_setup(&g_map, work, count_value);
    timers_set_input_observer(input_observer);
    timers_set_retrace_observer(retrace_observer);
    mem_write32(&g_cpu, PREV_INTERRUPT_MASK, 0);
    mem_write32(&g_cpu, 0x800000C8u, 0);
    g_cpu.timebase = START_TB;
    timers_native_start(&g_cpu);
    check(g_timers_due == retrace_at(1), "the first retrace is one period after the start");
    u64 periods = 0;
    u64 into = 0;
    u64 length = 0;
    check(timers_retrace_phase(START_TB + 7u, &periods, &into, &length) && periods == 0 && into == 7u,
          "the slot grid begins at the start");
    for (u64 n = 1; n <= 4; n++)
        check(timers_retrace_phase(retrace_at(n), &periods, &into, &length) && periods == n && into == 0 &&
                  length == retrace_at(n + 1) - retrace_at(n),
              "each slot begins a period on the grid");

    g_cpu.timebase = retrace_at(1) + 500u;
    timers_native_start(&g_cpu);
    check(g_timers_due == retrace_at(1), "a second start does not move the grid");

    poll_at(retrace_at(1));
    check(timers_retraces() == 1 && g_work_calls == 1, "the native work runs at the first retrace");
    check(g_work_at == 1 && g_input_at == 2 && g_retrace_at == 3,
          "the work runs first, then the input observer, then the retrace observer");
    check(strstr(report_text(), "retraces      : 1 signalled, 0 held while masked (native count 1)\n") != NULL,
          "the report shows the native count");

    poll_at(retrace_at(2));
    check(g_work_calls == 2 && g_count == 2, "the next retrace runs the work again");

    mem_write32(&g_cpu, PREV_INTERRUPT_MASK, VI_MASK_BIT);
    poll_at(retrace_at(3));
    check(g_work_calls == 2, "no retrace while the OS masks the video interrupt");
    check(strstr(report_text(), "1 held while masked, one pending (native count 2)\n") != NULL,
          "the report shows the held retrace");
    g_cpu.lr = FAKE_CALLER;
    g_cpu.gpr[1] = FAKE_STACK;
    check(!hooks_dispatch(&g_cpu, FAKE_UNMASK) && g_cpu.lr == HOOKS_RETURN_TRAP,
          "the unmask filter watches the return while a retrace is held");
    mem_write32(&g_cpu, PREV_INTERRUPT_MASK, 0);
    g_cpu.pc = g_cpu.lr;
    g_cpu.cycle_budget = 100;
    check(hooks_return(&g_cpu) && g_cpu.pc == FAKE_CALLER, "the unmask returns to its caller");
    check(g_timers_due == 0 && g_cpu.cycle_budget == 0,
          "the held retrace is due at once after the unmask and ends the module's direct calls");
    poll_at(retrace_at(3) + 10u);
    check(g_work_calls == 3 && g_timers_due == retrace_at(4), "the held retrace runs the work once on the grid");
}

static void test_guest_slots_untouched(void) {
    fresh(true, true, true);
    timers_native_setup(&g_map, work, count_value);
    mem_write32(&g_cpu, FAKE_COUNT, 77);
    mem_write32(&g_cpu, FAKE_PRE_SLOT, 0x80100200u);
    mem_write32(&g_cpu, PREV_INTERRUPT_MASK, 0);
    g_cpu.timebase = START_TB;
    timers_native_start(&g_cpu);
    poll_at(retrace_at(1));
    check(g_work_calls == 1 && mem_read32(&g_cpu, FAKE_COUNT) == 77, "a native source leaves the guest count alone");
    check(!events_pending(), "a native source queues no callback of its own");
}

static void test_message(void) {
    long mark = log_mark();
    fresh(false, true, true);
    check(log_text(mark)[0] == 0, "timers_hooks_init prints nothing");
    mark = log_mark();
    check(!timers_watch_vi_init(&g_map), "VIInit is not watched without the guest slots");
    check(strstr(log_text(mark), "[timers] retrace state not in the map; no retrace tick\n") != NULL,
          "the missing guest slots are reported where VIInit is watched");
    fresh(true, false, true);
    mark = log_mark();
    check(!timers_watch_vi_init(&g_map), "VIInit is not watched when it is missing");
    check(log_text(mark)[0] == 0, "a missing VIInit alone prints nothing");
    fresh(false, false, true);
    mark = log_mark();
    timers_native_setup(&g_map, work, count_value);
    check(log_text(mark)[0] == 0, "a native source prints nothing about the guest slots");
    fresh(true, true, true);
    mark = log_mark();
    check(timers_watch_vi_init(&g_map), "VIInit is watched with the guest slots");
    check(log_text(mark)[0] == 0, "watching VIInit prints nothing when everything is mapped");
}

int main(void) {
    snprintf(g_base, sizeof(g_base), "/tmp/alchemilla-timers-test-XXXXXX");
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
    if (!cpu_init(&g_cpu))
        return 2;

    test_setup();
    test_tick();
    test_guest_slots_untouched();
    test_message();

    fflush(stderr);
    dup2(saved_stderr, 2);
    close(saved_stderr);
    if (test_failures()) {
        printf("stderr of the run: %s (kept)\n", g_log_path);
    } else {
        unlink(g_log_path);
        unlink(g_out_path);
        rmdir(g_base);
    }
    free(g_map.entries);
    cpu_free(&g_cpu);
    return test_finish("timers native test: all checks passed");
}
