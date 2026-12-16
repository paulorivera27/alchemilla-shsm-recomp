// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_PAD_SCRIPT_H
#define THAWMERE_PAD_SCRIPT_H

#include "core/cpu.h"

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

#ifdef __cplusplus
}
#endif

#endif
