// SPDX-License-Identifier: GPL-3.0-or-later
#include "stm.h"

#include "events.h"
#include "hooks.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CALLER 0x80100800u
#define STACK 0x80300000u
#define NOT_REPLACED 0xDEADBEEFu
#define CALLBACK_A 0x80100900u
#define CALLBACK_B 0x80100A00u
#define TEXT_MAX 1024u

enum { INIT, SET_RESET, SET_POWER, DIMMING, UNREGISTER, SHUTDOWN, HOT_RESET, NAME_COUNT };

static const char* const g_names[NAME_COUNT] = {
    "__OSInitSTM",           "OSSetResetCallback",       "OSSetPowerCallback",
    "__OSSetVIForceDimming", "__OSUnRegisterStateEvent", "__OSShutdownToSBY",
    "__OSHotReset"};

static u32 g_stops;
static u32 g_external_writes;
static FILE* g_capture;

/** Counts a request to end the run. */
static void count_stop(void) {
    g_stops++;
}

/** Stands for a handler someone else registered. */
static void foreign_handler(CPUState* cpu) {
    hook_return(cpu, NOT_REPLACED);
}

/** Counts writes that fall outside RAM. */
static void count_external_write(CPUState* cpu, u32 ea, u64 value, u8 size) {
    (void)cpu;
    (void)ea;
    (void)value;
    (void)size;
    g_external_writes++;
}

/** Returns the synthetic address of the name at index. */
static u32 address_of(int index) {
    return 0x80100000u + 0x10u * (u32)index;
}

/** The synthetic map with the seven names; the one at skip is left out (-1 for none). */
static SymMap make_map(int skip) {
    SymMap map = {0};
    map.capacity = NAME_COUNT;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    for (int i = 0; i < NAME_COUNT; i++)
        if (i != skip)
            test_sym_add(&map, address_of(i), 0x10, g_names[i]);
    return map;
}

/** Calls the function at index with up to three arguments and checks that it returned; gives r3 after it. */
static u32 call(CPUState* cpu, int index, u32 a0, u32 a1, u32 a2) {
    cpu->lr = CALLER;
    cpu->pc = 0;
    cpu->gpr[1] = STACK;
    cpu->gpr[3] = a0;
    cpu->gpr[4] = a1;
    cpu->gpr[5] = a2;
    if (!hooks_dispatch(cpu, address_of(index)) || cpu->pc != CALLER)
        return NOT_REPLACED;
    return cpu->gpr[3];
}

/** Sends the stream fd to an empty scratch file and returns a copy of the descriptor it had. */
static int redirect(FILE* stream, int fd) {
    fflush(stream);
    const int saved = dup(fd);
    rewind(g_capture);
    check(ftruncate(fileno(g_capture), 0) == 0, "the scratch file is emptied");
    dup2(fileno(g_capture), fd);
    return saved;
}

/** Undoes redirect and returns the text written meanwhile. */
static const char* restore(FILE* stream, int fd, int saved) {
    static char text[TEXT_MAX];
    fflush(stream);
    dup2(saved, fd);
    close(saved);
    rewind(g_capture);
    text[fread(text, 1, sizeof(text) - 1u, g_capture)] = 0;
    return text;
}

/** Returns the number of lines in text. */
static u32 lines(const char* text) {
    u32 n = 0;
    for (; *text; text++)
        n += *text == '\n';
    return n;
}

/** Returns what stm_report prints. */
static const char* report_text(void) {
    const int saved = redirect(stdout, STDOUT_FILENO);
    stm_report();
    return restore(stdout, STDOUT_FILENO, saved);
}

/** Checks that a map without the name at each index replaces nothing and names that one on one line. */
static void test_incomplete_maps(void) {
    for (int skip = 0; skip < NAME_COUNT; skip++) {
        SymMap map = make_map(skip);
        hooks_init(&map);
        const int saved = redirect(stderr, STDERR_FILENO);
        const bool started = stm_hooks_init(&map, count_stop);
        const char* text = restore(stderr, STDERR_FILENO, saved);
        check(!started, "a map without one of the names is refused");
        check(lines(text) == 1 && strstr(text, g_names[skip]), "one line names the missing function");
        for (int i = 0; i < NAME_COUNT; i++)
            check(!hooks_has_handler(address_of(i)), "nothing is replaced with an incomplete map");
        sym_map_free(&map);
    }
}

/** Checks one of the two callback setters: the previous callback comes back and 0 clears it. */
static void test_setter(CPUState* cpu, int setter, int other) {
    check(call(cpu, setter, CALLBACK_A, 0, 0) == 0, "the first callback set finds none before it");
    check(call(cpu, other, 0, 0, 0) == 0, "the other callback is independent");
    check(call(cpu, setter, CALLBACK_B, 0, 0) == CALLBACK_A, "a second callback returns the first");
    check(call(cpu, setter, 0, 0, 0) == CALLBACK_B, "clearing returns the callback kept");
    check(call(cpu, setter, 0, 0, 0) == 0, "after clearing there is none");
}

/** Checks a function that never returns: one line, one stop request, and the caller does not continue. */
static void test_stop(CPUState* cpu, int index, u32 argument, char* line, size_t size) {
    g_stops = 0;
    cpu->lr = CALLER;
    cpu->pc = 0;
    cpu->gpr[1] = STACK;
    cpu->gpr[3] = argument;
    const int saved = redirect(stderr, STDERR_FILENO);
    const bool handled = hooks_dispatch(cpu, address_of(index));
    snprintf(line, size, "%s", restore(stderr, STDERR_FILENO, saved));
    check(handled, "the game's function does not run");
    check(cpu->pc == address_of(index), "the program counter stays at the function, not at its caller");
    check(g_stops == 1, "the run is asked to end once");
    check(lines(line) == 1, "one line is printed");
}

int main(void) {
    CPUState cpu;
    g_capture = tmpfile();
    if (!cpu_init(&cpu) || !g_capture)
        return 2;
    test_incomplete_maps();

    SymMap map = make_map(-1);
    hooks_init(&map);
    hooks_register(&map, g_names[DIMMING], foreign_handler);
    const int saved = redirect(stderr, STDERR_FILENO);
    const bool started = stm_hooks_init(&map, count_stop);
    const char* text = restore(stderr, STDERR_FILENO, saved);
    check(!started && lines(text) == 1 && strstr(text, g_names[DIMMING]) && !hooks_has_handler(address_of(INIT)),
          "a name with a handler of its own is named and nothing is replaced");

    hooks_init(&map);
    check(stm_hooks_init(&map, count_stop), "a complete map is accepted");
    memset(cpu.ram, 0x5A, cpu.ram_size);
    u8* before = (u8*)malloc(cpu.ram_size);
    if (!before)
        return 2;
    memcpy(before, cpu.ram, cpu.ram_size);
    cpu.external_write = count_external_write;

    check(report_text()[0] == 0, "nothing is reported before anything happens");
    check(call(&cpu, INIT, 7, 0, 0) == 1, "the state manager is ready");
    check(call(&cpu, DIMMING, 0, 5, 9) == 1, "forced dimming is accepted");
    check(call(&cpu, DIMMING, 1, 0, 0) == 1, "forced dimming is accepted with other numbers");
    check(call(&cpu, UNREGISTER, 7, 0, 0) == 0, "unregistering succeeds");
    call(&cpu, SET_RESET, 0, 0, 0);
    call(&cpu, SET_POWER, 0, 0, 0);
    check(report_text()[0] == 0, "clearing callbacks is not reported");

    test_setter(&cpu, SET_RESET, SET_POWER);
    test_setter(&cpu, SET_POWER, SET_RESET);
    call(&cpu, SET_RESET, CALLBACK_A, 0, 0);
    call(&cpu, SET_POWER, CALLBACK_B, 0, 0);
    check(call(&cpu, SET_RESET, CALLBACK_A, 0, 0) == CALLBACK_A &&
              call(&cpu, SET_POWER, CALLBACK_B, 0, 0) == CALLBACK_B,
          "both callbacks are kept at the same time");
    check(call(&cpu, INIT, 0, 0, 0) == 1, "a repeated start is ready too");
    check(call(&cpu, SET_RESET, 0, 0, 0) == 0 && call(&cpu, SET_POWER, 0, 0, 0) == 0,
          "a repeated start forgets both callbacks");
    call(&cpu, SET_POWER, CALLBACK_B, 0, 0);
    text = report_text();
    check(lines(text) == 1 && strstr(text, "4 reset and 5 power callbacks") && strstr(text, " 0 stop requests"),
          "one line counts the callbacks set");
    check(g_stops == 0, "nothing so far ends the run");

    char off[TEXT_MAX];
    char restart[TEXT_MAX];
    test_stop(&cpu, SHUTDOWN, 3, off, sizeof(off));
    test_stop(&cpu, HOT_RESET, 0, restart, sizeof(restart));
    check(strcmp(off, restart) != 0, "power off and restart have their own texts");
    text = report_text();
    check(lines(text) == 1 && strstr(text, " 2 stop requests"), "the stop requests are counted");

    check(!events_pending(), "no callback is ever queued");
    check(memcmp(before, cpu.ram, cpu.ram_size) == 0 && g_external_writes == 0, "nothing is written to guest memory");

    hooks_init(&map);
    check(stm_hooks_init(&map, count_stop), "the functions can be replaced again");
    check(report_text()[0] == 0 && call(&cpu, SET_POWER, 0, 0, 0) == 0, "a new start forgets everything");
    call(&cpu, HOT_RESET, 0, 0, 0);
    text = report_text();
    check(lines(text) == 1 && strstr(text, "0 reset and 0 power") && strstr(text, " 1 stop requests"),
          "a stop request alone is reported");

    free(before);
    sym_map_free(&map);
    fclose(g_capture);
    cpu_free(&cpu);
    return test_finish("stm test: all checks passed");
}
