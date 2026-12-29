// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_SKIP_INTRO_H
#define ALCHEMILLA_SKIP_INTRO_H

#include "core/cpu.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Makes the game leave out the screens and the film before its title: changes the words of the loaded executable that
 * the file at path lists. A line is "address expected value" in hexadecimal; '#' starts a comment; a line has at most
 * 254 characters. Every address must be a multiple of 4 in main memory and hold its expected word. Call it before the
 * game runs. On any fault nothing is changed, and false is returned with the reason (never a word of the game) in
 * error.
 */
bool skip_intro_apply(CPUState* cpu, const char* path, char* error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
