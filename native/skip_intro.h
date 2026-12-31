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
 * the file at path lists. A line is "address value" in hexadecimal; '#' starts a comment; a line has at most 254
 * characters. Every address must be a multiple of 4 in main memory. One line is "check checksum": the 64-bit FNV-1a
 * checksum, in hexadecimal, of the bytes at the addresses before the change, in the order of the lines. Call it before
 * the game runs. On any fault nothing is changed, and false is returned with the reason (never a word of the game) in
 * error.
 */
bool skip_intro_apply(CPUState* cpu, const char* path, char* error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
