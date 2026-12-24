// SPDX-License-Identifier: GPL-3.0-or-later
#include "stm.h"

#include "hooks.h"

#include <inttypes.h>
#include <stdio.h>

#define ANSWER_READY 1u
#define ANSWER_ACCEPTED 1u
#define ANSWER_SUCCESS 0u

/** One button of the console: the callback the game keeps for it (0 for none) and how often it set one. */
typedef struct Button {
    u32 callback;
    u64 set;
} Button;

static Button g_reset;
static Button g_power;
static u64 g_stops;
static StmStopFn g_stop;
static u32 g_standby_entry;
static u32 g_restart_entry;

/** __OSInitSTM: ready at once, with no callback kept. */
static void init_stm(CPUState* cpu) {
    g_reset.callback = 0;
    g_power.callback = 0;
    hook_return(cpu, ANSWER_READY);
}

/** Keeps the callback in the first argument for button and returns the one kept before. */
static void keep_callback(CPUState* cpu, Button* button) {
    const u32 before = button->callback;
    button->callback = hook_arg(cpu, 0);
    if (button->callback)
        button->set++;
    hook_return(cpu, before);
}

/** OSSetResetCallback: keeps the reset callback, which never runs. */
static void set_reset_callback(CPUState* cpu) {
    keep_callback(cpu, &g_reset);
}

/** OSSetPowerCallback: keeps the power callback, which never runs. */
static void set_power_callback(CPUState* cpu) {
    keep_callback(cpu, &g_power);
}

/** __OSSetVIForceDimming: accepted, without effect. */
static void set_force_dimming(CPUState* cpu) {
    hook_return(cpu, ANSWER_ACCEPTED);
}

/** __OSUnRegisterStateEvent: succeeds; no event is registered anywhere. */
static void unregister_state_event(CPUState* cpu) {
    hook_return(cpu, ANSWER_SUCCESS);
}

/**
 * Asks the runner to end the run and leaves the program counter at entry, the replaced function itself, so that its
 * caller does not continue.
 */
static void stop_at(CPUState* cpu, u32 entry) {
    g_stops++;
    cpu->pc = entry;
    g_stop();
}

/** __OSShutdownToSBY: ends the run in place of switching the console to standby. */
static void shut_down(CPUState* cpu) {
    fprintf(stderr, "[stm] the game switched the console off; stopping\n");
    stop_at(cpu, g_standby_entry);
}

/** __OSHotReset: ends the run in place of restarting the console. */
static void hot_reset(CPUState* cpu) {
    fprintf(stderr, "[stm] the game restarted the console; stopping\n");
    stop_at(cpu, g_restart_entry);
}

static const struct {
    const char* name;
    HookFn fn;
} g_replacements[] = {
    {"__OSInitSTM", init_stm},
    {"OSSetResetCallback", set_reset_callback},
    {"OSSetPowerCallback", set_power_callback},
    {"__OSSetVIForceDimming", set_force_dimming},
    {"__OSUnRegisterStateEvent", unregister_state_event},
    {"__OSShutdownToSBY", shut_down},
    {"__OSHotReset", hot_reset},
};

#define REPLACEMENT_COUNT (sizeof(g_replacements) / sizeof(g_replacements[0]))

bool stm_hooks_init(const SymMap* map, StmStopFn stop) {
    g_reset = (Button){0};
    g_power = (Button){0};
    g_stops = 0;
    g_stop = stop;
    for (size_t i = 0; i < REPLACEMENT_COUNT; i++) {
        const u32 address = sym_map_address_of(map, g_replacements[i].name);
        if (address && !hooks_has_handler(address))
            continue;
        fprintf(stderr, "[stm] %s %s; the power and reset functions are not replaced\n", g_replacements[i].name,
                address ? "already has a handler" : "is not in the map");
        return false;
    }
    g_standby_entry = sym_map_address_of(map, "__OSShutdownToSBY");
    g_restart_entry = sym_map_address_of(map, "__OSHotReset");
    bool all = true;
    for (size_t i = 0; i < REPLACEMENT_COUNT; i++)
        all = hooks_register(map, g_replacements[i].name, g_replacements[i].fn) && all;
    return all;
}

void stm_report(void) {
    if (!g_reset.set && !g_power.set && !g_stops)
        return;
    printf("power, reset  : %" PRIu64 " reset and %" PRIu64 " power callbacks set (never run), %" PRIu64
           " stop requests\n",
           g_reset.set, g_power.set, g_stops);
}
