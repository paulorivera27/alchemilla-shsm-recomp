// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_BLUETOOTH_H
#define THAWMERE_BLUETOOTH_H

#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Registers the replacements that stand in for the console's Bluetooth module. */
void bluetooth_hooks_init(const SymMap* map);

#ifdef __cplusplus
}
#endif

#endif
