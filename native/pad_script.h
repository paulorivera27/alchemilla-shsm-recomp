// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_PAD_SCRIPT_H
#define ALCHEMILLA_PAD_SCRIPT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PAD_STEPS_MAX 256u

/** One script step: from retrace onward the held buttons are buttons. */
typedef struct PadStep {
    uint64_t retrace;
    uint32_t buttons;
} PadStep;

/** A parsed button script, steps in strictly increasing retrace order. */
typedef struct PadScript {
    PadStep steps[PAD_STEPS_MAX];
    uint32_t count;
} PadScript;

/**
 * Parses "retrace:mask,retrace:mask,..." (decimal retrace, hexadecimal button mask without a 0x prefix). Returns
 * false and leaves script empty for an empty, malformed, unordered or too long text.
 */
bool pad_parse_script(const char* text, PadScript* script);

/** Returns the buttons the script holds at retrace: those of the last step at or before it, 0 before the first. */
uint32_t pad_script_buttons(const PadScript* script, uint64_t retrace);

#ifdef __cplusplus
}
#endif

#endif
