// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_OS_H
#define THAWMERE_OS_H

#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Registers the replacements for OS and audio-interface functions that only drive absent hardware. */
void os_hooks_init(const SymMap* map);

#ifdef __cplusplus
}
#endif

#endif
