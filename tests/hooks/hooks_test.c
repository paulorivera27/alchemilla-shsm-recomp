// SPDX-License-Identifier: GPL-3.0-or-later
#include "hooks.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FN_A 0x80001000u
#define FN_B 0x80001100u
#define FN_C 0x80001200u
#define FN_UNKNOWN 0x80001300u
#define CALLER 0x80002000u
#define TAIL_BASE 0x80005000u
#define ENTRIES_MAX 32u
#define PENDING_MAX 16u
#define TABLE_MAX 768u
#define TABLE_BASE 0x80100000u
#define FILTER_ALIAS 0x00040000u

static u32 g_replaced_calls;
static u32 g_observed_calls;
static u32 g_filter_calls;
static bool g_filter_result;
static u32 g_range_calls;
static u32 g_range_boundary_calls;
static u32 g_range_last;
static u32 g_after_calls;
static void* g_after_context;

/** Replacement that returns its first argument plus one. */
static void replaced(CPUState* cpu) {
    g_replaced_calls++;
    hook_return(cpu, hook_arg(cpu, 0) + 1u);
}

/** Observer that only counts. */
static void observed(CPUState* cpu) {
    (void)cpu;
    g_observed_calls++;
}

/** Filter that returns the configured result. */
static bool filtered(CPUState* cpu) {
    (void)cpu;
    g_filter_calls++;
    return g_filter_result;
}

/** Records a return trap resumption. */
static void after(CPUState* cpu, void* context) {
    (void)cpu;
    g_after_calls++;
    g_after_context = context;
}

/** Sets the registers a call site presents. */
static void call_site(CPUState* cpu, u32 lr, u32 sp, u32 arg0) {
    cpu->lr = lr;
    cpu->gpr[1] = sp;
    cpu->gpr[3] = arg0;
}

/** Tells the hooks that the module returned to the runner with pc to run next. */
static void module_left_at(CPUState* cpu, u32 pc) {
    cpu->pc = pc;
    hooks_module_left(cpu);
}

/** Filter that watches the return of the call it lets through. */
static bool watching(CPUState* cpu) {
    g_filter_calls++;
    hooks_after(cpu, after, NULL);
    return false;
}

/** Observer that runs another hooked call, as a handler that calls guest code does. */
static void nesting(CPUState* cpu) {
    const u32 lr = cpu->lr;
    const u32 sp = cpu->gpr[1];
    g_observed_calls++;
    call_site(cpu, CALLER + 8u, sp - 0x100u, 1);
    hooks_dispatch(cpu, FN_C);
    module_left_at(cpu, CALLER + 8u);
    call_site(cpu, lr, sp, 7);
}

/** Records the address and boundary flag of a watched dispatch. */
static void range_watch(CPUState* cpu, u32 address, bool boundary) {
    (void)cpu;
    g_range_calls++;
    g_range_last = address;
    if (boundary)
        g_range_boundary_calls++;
}

/** Clears every counter. */
static void reset_counters(void) {
    g_replaced_calls = 0;
    g_observed_calls = 0;
    g_filter_calls = 0;
    g_filter_result = false;
    g_range_calls = 0;
    g_range_boundary_calls = 0;
    g_range_last = 0;
    g_after_calls = 0;
    g_after_context = NULL;
}

/** Runs fn with stdout redirected to a file and returns the file's text in out. */
static void capture_stdout(const char* path, void (*fn)(const SymMap*), const SymMap* map, char* out, size_t size) {
    fflush(stdout);
    const int saved = dup(1);
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    check(saved >= 0 && fd >= 0, "C0 the output can be redirected");
    out[0] = '\0';
    if (saved < 0 || fd < 0)
        return;
    dup2(fd, 1);
    close(fd);
    fn(map);
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    FILE* file = fopen(path, "r");
    if (!file)
        return;
    const size_t n = fread(out, 1, size - 1u, file);
    out[n] = '\0';
    fclose(file);
}

/** Tests registration, lookup of handlers and the error cases. */
static void test_registration(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    reset_counters();
    check(!hooks_has_handler(FN_A), "R1 nothing is hooked after init");
    check(hooks_register(map, "fn_a", replaced), "R2 a named function registers");
    check(!hooks_register(map, "no_such_function", replaced), "R3 a name outside the map is refused");
    check(!hooks_register(map, "fn_a", observed), "R4 a second handler at the same address is refused");
    check(hooks_has_handler(FN_A) && hooks_replaced(FN_A), "R5 a replacement is a handler and replaces");
    check(hooks_observe(map, "fn_b", observed) && hooks_has_handler(FN_B) && !hooks_replaced(FN_B),
          "R6 an observer is a handler but replaces nothing");
    check(hooks_filter(map, "fn_c", filtered) && hooks_has_handler(FN_C) && !hooks_replaced(FN_C),
          "R7 a filter is a handler but replaces nothing");
    check(!hooks_has_handler(FN_UNKNOWN) && !hooks_replaced(FN_UNKNOWN), "R8 other addresses have no handler");
    check(hooks_filter_at(FN_UNKNOWN, "by_address", filtered) && hooks_has_handler(FN_UNKNOWN),
          "R9 a filter by address registers without the map");
    check(!hooks_filter_at(FN_A, "again", filtered), "R10 a filter by address on a taken address is refused");

    call_site(cpu, CALLER, 0x1000, 1);
    check(hooks_dispatch(cpu, FN_A) && g_replaced_calls == 1, "R11 only the first replacement is the one that runs");
    hooks_init(map);
    check(!hooks_has_handler(FN_A) && !hooks_has_handler(FN_B) && !hooks_has_handler(FN_C),
          "R12 init forgets every handler");
}

/** Tests what dispatch does for each handler kind. */
static void test_dispatch(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    reset_counters();
    hooks_register(map, "fn_a", replaced);
    hooks_observe(map, "fn_b", observed);
    hooks_filter(map, "fn_c", filtered);

    const u64 handled = hooks_handled();
    call_site(cpu, CALLER, 0x1000, 41);
    cpu->pc = FN_A;
    check(hooks_dispatch(cpu, FN_A), "D1 a replacement reports the call handled");
    check(g_replaced_calls == 1 && cpu->gpr[3] == 42u && cpu->pc == CALLER,
          "D2 it ran with the arguments and returned");
    check(hooks_handled() == handled + 1u, "D3 the handled count rises by one");

    check(!hooks_dispatch(cpu, FN_B) && g_observed_calls == 1, "D4 an observer runs and lets the original run");
    check(hooks_handled() == handled + 1u, "D5 an observer is not counted as handled");

    g_filter_result = true;
    check(hooks_dispatch(cpu, FN_C) && g_filter_calls == 1, "D6 a filter returning true handles the call");
    check(hooks_handled() == handled + 2u, "D7 a handled filter is counted");
    g_filter_result = false;
    check(!hooks_dispatch(cpu, FN_C) && g_filter_calls == 2, "D8 a filter returning false lets the original run");
    check(hooks_handled() == handled + 2u, "D9 a declined filter is not counted");

    check(!hooks_dispatch(cpu, FN_UNKNOWN), "D10 an unhooked address is not handled");
    check(!hooks_dispatch(cpu, FN_A + FILTER_ALIAS) && g_replaced_calls == 1,
          "D11 an address sharing the filter bit of a hooked one is not mistaken for it");
}

/** Tests that a call a filter let through is not offered again at a dispatch boundary. */
static void test_boundary(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    reset_counters();
    hooks_filter(map, "fn_c", filtered);

    call_site(cpu, CALLER, 0x1000, 7);
    check(!hooks_dispatch(cpu, FN_C) && g_filter_calls == 1, "B1 the first call reaches the filter");
    module_left_at(cpu, FN_C);
    hooks_mark_boundary();
    check(!hooks_dispatch(cpu, FN_C) && g_filter_calls == 1, "B2 a resumption of the same call skips the filter");
    hooks_mark_boundary();
    check(!hooks_dispatch(cpu, FN_C) && g_filter_calls == 2, "B3 the record is used once");

    check(!hooks_dispatch(cpu, FN_C) && g_filter_calls == 3, "B4 a fresh call reaches the filter again");
    module_left_at(cpu, FN_C);
    hooks_mark_boundary();
    cpu->gpr[3] = 8;
    check(!hooks_dispatch(cpu, FN_C) && g_filter_calls == 4, "B5 a boundary with other arguments is a new call");
    hooks_mark_boundary();
    call_site(cpu, CALLER, 0x2000, 7);
    check(!hooks_dispatch(cpu, FN_C) && g_filter_calls == 5, "B6 a boundary in another frame is a new call");

    call_site(cpu, CALLER, 0x3000, 7);
    hooks_dispatch(cpu, FN_C);
    module_left_at(cpu, CALLER);
    hooks_mark_boundary();
    check(!hooks_dispatch(cpu, FN_C) && g_filter_calls == 7, "B7 a call the module made itself leaves no record");

    call_site(cpu, CALLER, 0x4000, 7);
    hooks_dispatch(cpu, FN_C);
    module_left_at(cpu, FN_C);
    for (u32 i = 0; i < 100u; i++) {
        call_site(cpu, CALLER, 0x5000u + 0x10u * i, 7);
        hooks_dispatch(cpu, FN_C);
        module_left_at(cpu, CALLER);
    }
    call_site(cpu, CALLER, 0x4000, 7);
    hooks_mark_boundary();
    check(!hooks_dispatch(cpu, FN_C) && g_filter_calls == 108,
          "B8 a waiting call keeps its record while others are made");

    hooks_filter(map, "fn_a", watching);
    call_site(cpu, CALLER, 0x1000, 7);
    hooks_dispatch(cpu, FN_A);
    check(cpu->lr == HOOKS_RETURN_TRAP && g_filter_calls == 109, "B9 the return of the call is watched");
    module_left_at(cpu, FN_A);
    hooks_mark_boundary();
    check(!hooks_dispatch(cpu, FN_A) && g_filter_calls == 109, "B10 a resumed call with a watched return is not new");
    hooks_drop_returns(0);

    hooks_observe(map, "fn_b", nesting);
    call_site(cpu, CALLER, 0x1000, 7);
    hooks_dispatch(cpu, FN_B);
    module_left_at(cpu, FN_B);
    hooks_mark_boundary();
    check(!hooks_dispatch(cpu, FN_B) && g_observed_calls == 1, "B11 a handler's own calls keep the record");
}

/** Tests the return trap. */
static void test_returns(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    reset_counters();
    int first = 0;
    int second = 0;

    cpu->pc = HOOKS_RETURN_TRAP;
    check(!hooks_return(cpu), "T1 a trap with nothing pending does nothing");

    call_site(cpu, CALLER, 0x1000, 0);
    check(hooks_after(cpu, after, &first) && cpu->lr == HOOKS_RETURN_TRAP, "T2 the return address points at the trap");
    check(hooks_return_pending(&first) && !hooks_return_pending(&second), "T3 the pending return is found by context");
    check(!hooks_after(cpu, after, &second), "T4 a call already returning to the trap is refused");

    cpu->pc = CALLER + 4u;
    check(!hooks_return(cpu), "T5 a return elsewhere than the trap is not taken");
    cpu->pc = HOOKS_RETURN_TRAP;
    check(hooks_return(cpu) && cpu->pc == CALLER && g_after_calls == 1 && g_after_context == &first,
          "T6 the trap resumes at the saved address and runs the function");
    check(!hooks_return_pending(&first), "T7 the return is no longer pending");

    call_site(cpu, 0x80002100u, 0x1000, 0);
    hooks_after(cpu, after, &first);
    call_site(cpu, 0x80002200u, 0x2000, 0);
    hooks_after(cpu, after, &second);
    cpu->pc = HOOKS_RETURN_TRAP;
    cpu->gpr[1] = 0x1000;
    check(hooks_return(cpu) && cpu->pc == 0x80002100u && g_after_context == &first && hooks_return_pending(&second),
          "T8 the pending return of the matching frame is taken first");
    cpu->pc = HOOKS_RETURN_TRAP;
    cpu->gpr[1] = 0x9999;
    check(hooks_return(cpu) && cpu->pc == 0x80002200u && g_after_context == &second,
          "T9 a frame that matches nothing resumes the newest");

    const u32 mark = hooks_returns_mark();
    call_site(cpu, CALLER, 0x1000, 0);
    hooks_after(cpu, after, &first);
    check(hooks_returns_mark() == mark + 1u, "T10 the mark counts pending returns");
    hooks_drop_returns(mark + 5u);
    check(hooks_return_pending(&first), "T11 dropping past the count changes nothing");
    hooks_drop_returns(mark);
    check(!hooks_return_pending(&first) && hooks_returns_mark() == mark,
          "T12 dropping to a mark forgets later returns");

    int contexts[PENDING_MAX];
    bool all = true;
    for (u32 i = 0; i < PENDING_MAX; i++) {
        call_site(cpu, CALLER, 0x100u * (i + 1u), 0);
        all = hooks_after(cpu, after, &contexts[i]) && all;
    }
    check(all, "T13 the table takes its limit of pending returns");
    call_site(cpu, CALLER, 0x9000, 0);
    check(!hooks_after(cpu, after, &first), "T14 one more is refused");
    hooks_drop_returns(0);
    check(hooks_returns_mark() == 0, "T15 dropping to zero empties the table");
}

static u32 g_module_calls;
static bool g_module_reran;
static u32 g_module_stop;
static int g_module_result;

/** Stands in for the module: asks the hooks about address first, as its dispatch does, then stops at g_module_stop. */
static int module_stub(CPUState* cpu, u32 address) {
    g_module_calls++;
    g_module_reran = hooks_dispatch(cpu, address) || g_filter_calls != 1;
    if (g_module_result)
        cpu->pc = g_module_stop;
    return g_module_result;
}

/** Forgets a call to fn_a that was let through and its trapped return. */
static void forget_call(CPUState* cpu) {
    hooks_drop_returns(0);
    hooks_module_left(cpu);
    hooks_mark_boundary();
    hooks_dispatch(cpu, FN_A);
}

/** Filter on fn_b that watches the return of its own call. */
static bool watching_inner(CPUState* cpu) {
    hooks_after(cpu, after, &g_module_stop);
    return false;
}

/** Stands in for the module: fn_a makes a trapped call to fn_b, and both return. */
static int nesting_module(CPUState* cpu, u32 address) {
    g_module_calls++;
    g_module_reran = hooks_dispatch(cpu, address) || g_module_reran;
    if (address == FN_A) {
        call_site(cpu, CALLER + 0x40u, 0x0F00, 0);
        if (!hooks_dispatch(cpu, FN_B) || cpu->pc != CALLER + 0x40u)
            g_module_reran = true;
        cpu->gpr[1] = 0x1000;
    }
    cpu->pc = HOOKS_RETURN_TRAP;
    return 1;
}

/** Makes a trapped call to fn_a from a call site with a cycle budget, with a module that stops at stop. */
static bool trapped_call(CPUState* cpu, u32 stop, int result) {
    reset_counters();
    g_module_calls = 0;
    g_module_reran = false;
    g_module_stop = stop;
    g_module_result = result;
    cpu->downcount = 0;
    cpu->cycle_budget = 100;
    call_site(cpu, CALLER, 0x1000, 0);
    cpu->pc = FN_A;
    return hooks_dispatch(cpu, FN_A);
}

/** Tests running a trapped function from its call site. */
static void test_trapped_calls(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    hooks_filter(map, "fn_a", watching);
    check(!trapped_call(cpu, HOOKS_RETURN_TRAP, 1) && !g_module_calls, "M1 without a module the call site goes on");
    forget_call(cpu);

    hooks_init(map);
    hooks_filter(map, "fn_a", watching);
    hooks_set_module(module_stub);
    const u64 handled = hooks_handled();
    check(trapped_call(cpu, HOOKS_RETURN_TRAP, 1) && cpu->pc == CALLER && g_module_calls == 1 && g_after_calls == 1,
          "M2 a trapped function runs from its call site and returns to it");
    check(!g_module_reran && hooks_returns_mark() == 0, "M3 the handler runs once and no return stays pending");
    check(hooks_handled() == handled, "M4 the call does not count as replaced");

    check(trapped_call(cpu, FN_B, 1) && cpu->pc == FN_B && !g_after_calls && hooks_returns_mark() == 1u,
          "M5 a function that stops early keeps its return pending");
    cpu->pc = HOOKS_RETURN_TRAP;
    check(hooks_return(cpu) && cpu->pc == CALLER && g_after_calls == 1, "M6 its return is taken later");

    check(!trapped_call(cpu, 0, 0) && g_module_calls == 1 && !g_module_reran && hooks_returns_mark() == 1u,
          "M7 a function the module does not have is left to the call site");
    hooks_drop_returns(0);

    reset_counters();
    g_module_calls = 0;
    cpu->downcount = -100;
    call_site(cpu, CALLER, 0x1000, 0);
    check(!hooks_dispatch(cpu, FN_A) && !g_module_calls, "M8 with the cycle budget used up the call site goes on");
    hooks_drop_returns(0);

    reset_counters();
    cpu->downcount = 0;
    call_site(cpu, CALLER, 0x1000, 0);
    hooks_mark_boundary();
    check(!hooks_dispatch(cpu, FN_A) && !g_module_calls && g_filter_calls == 1,
          "M9 at a dispatch boundary the run loop goes on");
    hooks_drop_returns(0);

    hooks_filter(map, "fn_b", watching_inner);
    hooks_set_module(nesting_module);
    reset_counters();
    g_module_calls = 0;
    g_module_reran = false;
    cpu->cycle_budget = 100;
    call_site(cpu, CALLER, 0x1000, 0);
    check(hooks_dispatch(cpu, FN_A) && cpu->pc == CALLER && g_module_calls == 2 && g_after_calls == 2 &&
              g_filter_calls == 1 && !g_module_reran && hooks_returns_mark() == 0,
          "M10 a trapped function can make a trapped call; both return in order");
    cpu->cycle_budget = 0;
}

/** Tests the range watch. */
static void test_range_watch(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    reset_counters();
    hooks_register(map, "fn_a", replaced);

    hooks_set_range_watch(0x80001000u, 0x80001200u, range_watch);
    call_site(cpu, CALLER, 0x1000, 0);
    hooks_dispatch(cpu, FN_B);
    check(g_range_calls == 1 && g_range_last == FN_B && g_range_boundary_calls == 0,
          "W1 a dispatch in range without a handler is reported");
    hooks_dispatch(cpu, FN_A);
    check(g_range_calls == 1, "W2 an address with a handler is not reported");
    hooks_dispatch(cpu, FN_C);
    check(g_range_calls == 1, "W3 the end of the range is outside it");
    hooks_dispatch(cpu, 0x80000FFCu);
    check(g_range_calls == 1, "W4 below the range is outside it");
    hooks_mark_boundary();
    hooks_dispatch(cpu, FN_B);
    check(g_range_calls == 2 && g_range_boundary_calls == 1, "W5 a resumption is flagged as a boundary");
    hooks_dispatch(cpu, FN_B);
    check(g_range_boundary_calls == 1, "W6 the boundary flag lasts for one dispatch");

    const u32 before = g_range_calls;
    hooks_set_range_watch(0x80001000u, 0x80001000u, range_watch);
    hooks_dispatch(cpu, FN_B);
    check(g_range_calls == before, "W7 an empty range clears the watch");
    hooks_set_range_watch(0x80001000u, 0x80001200u, range_watch);
    hooks_set_range_watch(0x80001000u, 0x80001200u, NULL);
    hooks_dispatch(cpu, FN_B);
    check(g_range_calls == before, "W8 a null function clears the watch");
    hooks_set_range_watch(0x80001000u, 0x80001200u, range_watch);
    hooks_init(map);
    hooks_dispatch(cpu, FN_B);
    check(g_range_calls == before, "W9 init clears the watch");
}

/** Tests the address lists for skips and watches. */
static void test_lists(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    reset_counters();
    hooks_register(map, "fn_a", replaced);

    hooks_add_skips("80003000,80003004");
    check(hooks_replaced(0x80003000u) && hooks_replaced(0x80003004u), "S1 every listed address is skipped");
    call_site(cpu, CALLER, 0x1000, 5);
    cpu->pc = 0x80003000u;
    check(hooks_dispatch(cpu, 0x80003000u) && cpu->gpr[3] == 0u && cpu->pc == CALLER,
          "S2 a skipped function returns zero at once");

    char list[64];
    snprintf(list, sizeof(list), "%x,80003008", FN_A);
    hooks_add_skips(list);
    check(hooks_replaced(0x80003008u), "S3 later entries are still added");
    cpu->gpr[3] = 4;
    check(hooks_dispatch(cpu, FN_A) && g_replaced_calls == 1 && cpu->gpr[3] == 5u,
          "S4 an address that already has a replacement keeps it");

    hooks_add_skips("80003100,xyz,80003108");
    check(hooks_replaced(0x80003100u) && !hooks_has_handler(0x80003108u), "S5 an unparsable item ends the list");
    hooks_add_skips("0,80003200");
    check(!hooks_has_handler(0) && hooks_replaced(0x80003200u), "S6 a zero address is ignored");
    hooks_add_skips(NULL);
    hooks_add_skips("");

    hooks_add_watches("80004000");
    check(hooks_has_handler(0x80004000u) && !hooks_replaced(0x80004000u), "S7 a watch is an observer");
    cpu->gpr[1] = 0;
    check(!hooks_dispatch(cpu, 0x80004000u), "S8 a watched call still runs the original");
}

/** Tests the handler table limit. */
static void test_table_limit(const SymMap* map) {
    hooks_init(map);
    bool all = true;
    for (u32 i = 0; i < TABLE_MAX; i++)
        all = hooks_filter_at(TABLE_BASE + 4u * i, "limit", filtered) && all;
    check(all, "X1 the table takes its limit of handlers");
    check(!hooks_filter_at(TABLE_BASE + 4u * TABLE_MAX, "limit", filtered), "X2 one more is refused");
    check(hooks_has_handler(TABLE_BASE + 4u * (TABLE_MAX - 1u)) && !hooks_has_handler(TABLE_BASE + 4u * TABLE_MAX),
          "X3 the refused one is not found");
    hooks_init(map);
    check(hooks_filter_at(TABLE_BASE, "limit", filtered), "X4 init makes room again");
}

/** Tests host access to guest memory. */
static void test_guest_range(CPUState* cpu) {
    check(guest_range(cpu, 0x80000010u, 16) == cpu->ram + 0x10, "G1 a cached address maps into MEM1");
    check(guest_range(cpu, 0xC0000010u, 16) == cpu->ram + 0x10, "G2 the uncached alias maps to the same bytes");
    const u32 last = 0x80000000u + cpu->ram_size - 4u;
    check(guest_range(cpu, last, 4) == cpu->ram + cpu->ram_size - 4u, "G3 a range ending at the region end is valid");
    check(guest_range(cpu, last, 5) == NULL, "G4 a range past the region end is refused");
    check(guest_range(cpu, 0x80000000u, 0xFFFFFFFFu) == NULL, "G5 an enormous size does not wrap the check");
    check(guest_range(cpu, 0x80000000u + cpu->ram_size, 0) == NULL,
          "G6 an unmapped address is refused even for size 0");
    check(guest_range(cpu, 0x80000020u, 0) == cpu->ram + 0x20, "G7 a size of zero needs only a mapped address");
    check(guest_range(cpu, 0x00001000u, 4) == NULL, "G8 a physical-looking address is not mapped");
    check(guest_range(cpu, 0x90000000u, 4) == NULL, "G9 MEM2 is refused while it is absent");

    cpu->exram_size = 0x1000;
    cpu->exram = (u8*)calloc(1, cpu->exram_size);
    check(cpu->exram && guest_range(cpu, 0x90000100u, 16) == cpu->exram + 0x100, "G10 MEM2 maps once present");
    check(cpu->exram && guest_range(cpu, 0xD0000100u, 16) == cpu->exram + 0x100,
          "G11 the MEM2 uncached alias maps too");
    check(cpu->exram && guest_range(cpu, 0x90000FFCu, 8) == NULL, "G12 a range past the MEM2 end is refused");
    free(cpu->exram);
    cpu->exram = NULL;
    cpu->exram_size = 0;
}

/** Tests the call log and the dispatch tail reports. */
static void test_reports(CPUState* cpu, SymMap* map, const char* path) {
    char text[4096];
    hooks_init(map);
    reset_counters();
    unsetenv("THAWMERE_CALLS_RANGE");
    hooks_register(map, "fn_a", replaced);
    call_site(cpu, CALLER, 0x1000, 1);

    capture_stdout(path, hooks_report, map, text, sizeof(text));
    check(text[0] == '\0', "P1 the call report is empty while logging is off");
    capture_stdout(path, hooks_report_tail, map, text, sizeof(text));
    check(text[0] == '\0', "P2 the tail report is empty while the tail is off");

    hooks_enable_log(true);
    hooks_dispatch(cpu, FN_A);
    hooks_dispatch(cpu, FN_A);
    hooks_dispatch(cpu, FN_A);
    hooks_dispatch(cpu, FN_UNKNOWN);
    capture_stdout(path, hooks_report, map, text, sizeof(text));
    const char* first = strstr(text, "fn_a");
    check(strstr(text, "call targets: 2 distinct") != NULL, "P3 the report counts distinct targets");
    char line[256] = "";
    if (first) {
        const char* end = strchr(first, '\n');
        const size_t length = end ? (size_t)(end - first) : strlen(first);
        snprintf(line, sizeof(line), "%.*s", (int)length, first);
    }
    const size_t line_length = strlen(line);
    check(strstr(line, "HOOKED") != NULL && line_length > 2 && strcmp(line + line_length - 2, " 3") == 0,
          "P4 a handled target is marked with its count");
    check(first && first < strstr(text, "80001300"), "P5 the most called target comes first");

    setenv("THAWMERE_CALLS_RANGE", "80001300-80001400", 1);
    capture_stdout(path, hooks_report, map, text, sizeof(text));
    check(strstr(text, "80001300") && !strstr(text, "fn_a"), "P6 a range limits the report");
    unsetenv("THAWMERE_CALLS_RANGE");
    hooks_enable_log(false);
    capture_stdout(path, hooks_report, map, text, sizeof(text));
    check(text[0] == '\0', "P7 the report is empty again once logging stops");

    hooks_enable_tail(4);
    for (u32 i = 0; i < 6; i++)
        hooks_dispatch(cpu, TAIL_BASE + 4u * i);
    hooks_dispatch(cpu, TAIL_BASE + 4u * 5u);
    capture_stdout(path, hooks_report_tail, map, text, sizeof(text));
    check(strstr(text, "last 4 calls (oldest first)") != NULL, "P8 the tail keeps its size of calls");
    const char* t2 = strstr(text, "tail_2");
    const char* t3 = strstr(text, "tail_3");
    const char* t5 = strstr(text, "tail_5");
    check(t2 && t3 && t5 && t2 < t3 && t3 < t5 && !strstr(text, "tail_1"),
          "P9 the oldest are dropped and the order holds");
    check(t5 && !strstr(t5 + 1, "tail_5"), "P10 a repeated address is recorded once");
    hooks_enable_tail(0);
    capture_stdout(path, hooks_report_tail, map, text, sizeof(text));
    check(text[0] == '\0', "P11 the tail report is empty after the tail is turned off");
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;

    SymMap map = {0};
    map.capacity = ENTRIES_MAX;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    test_sym_add(&map, FN_A, 0x10, "fn_a");
    test_sym_add(&map, FN_B, 0x10, "fn_b");
    test_sym_add(&map, FN_C, 0x10, "fn_c");
    for (u32 i = 0; i < 6; i++) {
        char name[16];
        snprintf(name, sizeof(name), "tail_%u", i);
        test_sym_add(&map, TAIL_BASE + 4u * i, 4, name);
    }

    const char* tmp = getenv("TMPDIR");
    char root[512];
    snprintf(root, sizeof(root), "%s/thawmere-hooks-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(root)) {
        fprintf(stderr, "FAIL: no temporary directory\n");
        return 1;
    }
    char path[600];
    snprintf(path, sizeof(path), "%s/out.txt", root);

    test_registration(&cpu, &map);
    test_dispatch(&cpu, &map);
    test_boundary(&cpu, &map);
    test_returns(&cpu, &map);
    test_trapped_calls(&cpu, &map);
    test_range_watch(&cpu, &map);
    test_lists(&cpu, &map);
    test_table_limit(&map);
    test_guest_range(&cpu);
    test_reports(&cpu, &map, path);

    unlink(path);
    if (rmdir(root) != 0)
        check(false, "the temporary directory is left empty");
    free(map.entries);
    cpu_free(&cpu);
    return test_finish("hooks test: all checks passed");
}
