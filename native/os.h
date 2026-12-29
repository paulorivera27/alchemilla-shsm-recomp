// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_OS_H
#define ALCHEMILLA_OS_H

#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Registers the native replacement for the OS audio-system start-up (no DSP to boot). */
void os_hooks_init(const SymMap* map);

#ifdef __cplusplus
}
#endif

#endif
