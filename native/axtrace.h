// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_AXTRACE_H
#define THAWMERE_AXTRACE_H

#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Measurement tool for the audio library, off unless THAWMERE_AXTRACE names an output file. Records, by function
 * name, each call into the audio library from the game with its arguments and return value; for calls that take a
 * voice, the bytes of the voice structure that the call changed; and per audio frame the voice-structure words that
 * changed outside the library's own calls and inside the frame function. The output is written line by line and the
 * summary when the run ends. Settings, all environment variables:
 * - THAWMERE_AXTRACE_WINDOW: size of the voice structure to watch in bytes, hexadecimal, 0x40 to 0x400 (default 0x300).
 * - THAWMERE_AXTRACE_AT: functions with no map name yet, a comma-separated list of hexadecimal address:label pairs;
 *   each is treated as a function that takes a voice.
 * - THAWMERE_AXTRACE_PEEK: comma-separated hexadecimal guest addresses whose words are printed before and after the
 *   library's init call and at the dump frame.
 * - THAWMERE_AXTRACE_DUMP: decimal frame number at which every known voice structure is written out.
 * - THAWMERE_AXTRACE_RANGE: base,count,stride in hexadecimal of an array of voice structures, written after the init
 *   call and at the dump frame.
 * Limit: a call interrupted by an audio frame between its hook and its return is compared with the copy taken at its
 * entry, so the frame's own writes can appear in that call's changed bytes.
 */
void axtrace_init(const SymMap* map);

/** Writes the summary and closes the output file. Runs by itself when the process ends; does nothing a second time. */
void axtrace_finish(void);

#ifdef __cplusplus
}
#endif

#endif
