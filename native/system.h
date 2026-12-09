// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_SYSTEM_H
#define THAWMERE_SYSTEM_H

#include "core/cpu.h"
#include "sym_map.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Registers the native replacements for system services: STM, system configuration, network and play time. */
void system_hooks_init(const SymMap* map);

/**
 * Formats a guest printf-style call whose format string is at the guest address format and whose arguments follow in
 * the registers and stack of cpu, into text of size bytes (nothing is written when size is 0). Returns the length of
 * the resulting string. Only the conversions d i u x X c s p f g e E and %% are passed on, with flags, width and
 * precision of at most three digits in total; h, hh, l and ll are interpreted here and rebuilt for the host. Anything
 * else, including n, *, positional arguments and L, is written as literal text. Output is cut to fit size.
 */
size_t system_format_report(CPUState* cpu, u32 format, char* text, size_t size);

/** Returns true when the console's aspect setting reported to the game is 16:9, false for 4:3. */
bool system_aspect_wide(void);

/** Prints the system services the game used. */
void system_report(void);

#ifdef __cplusplus
}
#endif

#endif
