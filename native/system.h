// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_SYSTEM_H
#define THAWMERE_SYSTEM_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Registers the native replacements for system services: STM, system configuration, network and play time. */
void system_hooks_init(const SymMap* map);

/** Prints the system services the game used. */
void system_report(void);

#ifdef __cplusplus
}
#endif

#endif
