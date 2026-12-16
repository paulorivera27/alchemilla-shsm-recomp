// SPDX-License-Identifier: GPL-3.0-or-later
#include "pad_script.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

bool pad_parse_script(const char* text, PadScript* script) {
    memset(script, 0, sizeof(*script));
    if (!text || !*text)
        return false;
    const char* p = text;
    while (*p) {
        if (script->count == PAD_STEPS_MAX || !isdigit((unsigned char)*p))
            goto invalid;
        char* end;
        errno = 0;
        const unsigned long long retrace = strtoull(p, &end, 10);
        if (errno || *end != ':')
            goto invalid;
        p = end + 1;
        if (!isxdigit((unsigned char)*p) || (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')))
            goto invalid;
        const unsigned long mask = strtoul(p, &end, 16);
        if (errno || mask > 0xFFFFFFFFul || (*end && *end != ','))
            goto invalid;
        if (script->count && retrace <= script->steps[script->count - 1u].retrace)
            goto invalid;
        script->steps[script->count].retrace = retrace;
        script->steps[script->count].buttons = (uint32_t)mask;
        script->count++;
        p = *end ? end + 1 : end;
        if (*end && !*p)
            goto invalid;
    }
    return true;
invalid:
    memset(script, 0, sizeof(*script));
    return false;
}

uint32_t pad_script_buttons(const PadScript* script, uint64_t retrace) {
    uint32_t buttons = 0;
    for (uint32_t i = 0; i < script->count && script->steps[i].retrace <= retrace; i++)
        buttons = script->steps[i].buttons;
    return buttons;
}
