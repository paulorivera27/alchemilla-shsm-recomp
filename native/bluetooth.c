// SPDX-License-Identifier: GPL-3.0-or-later
#include "bluetooth.h"

#include "hooks.h"

#define WUD_INIT_STARTED 1u
#define WUD_INIT_ALREADY_DONE 0u

static bool g_wud_started;

/**
 * WUDInit: reports that start-up began without bringing up a Bluetooth stack, so no controller ever connects.
 * As in the library, only the first call reports a start; the library lets it start again only after the
 * Bluetooth stack reports its own shutdown, which never happens here.
 */
static void wud_init(CPUState* cpu) {
    const u32 result = g_wud_started ? WUD_INIT_ALREADY_DONE : WUD_INIT_STARTED;
    g_wud_started = true;
    hook_return(cpu, result);
}

void bluetooth_hooks_init(const SymMap* map) {
    hooks_register(map, "WUDInit", wud_init);
}
