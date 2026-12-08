// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_PAD_H
#define THAWMERE_PAD_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PAD_STEPS_MAX 64u

/** One script step: from retrace onward the held buttons are buttons. */
typedef struct PadStep {
    u64 retrace;
    u32 buttons;
} PadStep;

/** A parsed button script, steps in strictly increasing retrace order. */
typedef struct PadScript {
    PadStep steps[PAD_STEPS_MAX];
    u32 count;
} PadScript;

/**
 * Parses "retrace:mask,retrace:mask,..." (decimal retrace, hexadecimal button mask without a 0x prefix). Returns
 * false and leaves script empty for an empty, malformed, unordered or too long text.
 */
bool pad_parse_script(const char* text, PadScript* script);

/** Returns the buttons the script holds at retrace: those of the last step at or before it, 0 before the first. */
u32 pad_script_buttons(const PadScript* script, u64 retrace);

/** The controller state of one retrace; start from pad_sample_reset. */
typedef struct PadSample {
    u64 retrace;
    u32 hold;
    u32 trigger;
    u32 release;
} PadSample;

/** Sets sample to no buttons and no retrace seen. */
void pad_sample_reset(PadSample* sample);

/**
 * Moves sample to retrace: hold comes from the script, trigger and release are the buttons pressed and let go
 * since the previous retrace sampled. A second call for the same retrace changes nothing, so every read within one
 * retrace sees the same trigger; a step that ends before the next sampled retrace is never seen.
 */
void pad_sample_at(PadSample* sample, const PadScript* script, u64 retrace);

/**
 * Turns on the scripted controller when text holds a valid script: channel 0 connects once the game registers
 * its connect callback, and reads return the scripted buttons. An invalid script, or a map without both KPAD
 * functions, is reported and nothing is hooked.
 */
void pad_hooks_init(const SymMap* map, const char* text);

/** Prints what the scripted controller did; prints nothing when it is off. */
void pad_report(void);

#ifdef __cplusplus
}
#endif

#endif
