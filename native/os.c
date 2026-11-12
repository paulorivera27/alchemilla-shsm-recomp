// SPDX-License-Identifier: GPL-3.0-or-later
#include "os.h"

#include "hooks.h"

/** Returns 0 without running the function. */
static void return_zero(CPUState* cpu) {
    hook_return(cpu, 0);
}

void os_hooks_init(const SymMap* map) {
    hooks_register(map, "__OSInitAudioSystem", return_zero);
    hooks_register(map, "__AI_SRC_INIT", return_zero);
}
