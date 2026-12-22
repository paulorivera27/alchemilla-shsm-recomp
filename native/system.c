// SPDX-License-Identifier: GPL-3.0-or-later
#include "system.h"

#include "hooks.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REPORT_TEXT_MAX 1024u
#define SPEC_DIGITS_MAX 3u

static u64 g_reports;

static u32 g_stm_ready;
static u32 g_stm_event_hook_registered;
static u32 g_stm_power_callback;
static u32 g_stm_reset_callback;
static u32 g_default_power_callback;
static u32 g_default_reset_callback;

static void return_zero(CPUState* cpu) {
    hook_return(cpu, 0);
}

/** __OSInitSTM: leaves the state the function leaves after opening STM and arming its event hook. */
static void stm_init(CPUState* cpu) {
    mem_write32(cpu, g_stm_power_callback, g_default_power_callback);
    mem_write32(cpu, g_stm_reset_callback, g_default_reset_callback);
    mem_write32(cpu, g_stm_event_hook_registered, 1);
    mem_write32(cpu, g_stm_ready, 1);
    hook_return(cpu, 1);
}

/** Reads the next variadic integer argument of a guest call, from r4-r10 and then the caller's stack area. */
static u32 next_int(CPUState* cpu, u32* index) {
    const u32 n = (*index)++;
    if (n < 8u)
        return cpu->gpr[3u + n];
    return mem_read32(cpu, cpu->gpr[1] + 8u + (n - 8u) * 4u);
}

/** Returns the length snprintf produced, or 0 when it failed. */
static size_t printed(int result) {
    return result > 0 ? (size_t)result : 0u;
}

/**
 * Reads the next 64-bit integer argument. The calling convention puts it in an aligned register pair, or an
 * 8-byte aligned stack slot, so an odd register index is skipped first.
 */
static u64 next_int64(CPUState* cpu, u32* index) {
    if (*index % 2u)
        (*index)++;
    const u64 high = next_int(cpu, index);
    return (high << 32) | next_int(cpu, index);
}

size_t system_format_report(CPUState* cpu, u32 format, char* text, size_t size) {
    if (!size)
        return 0;
    size_t length = 0;
    u32 int_index = 1;
    u32 float_index = 1;
    for (u32 guard = 0; guard < REPORT_TEXT_MAX && length + 1u < size; guard++) {
        const char c = (char)mem_read8(cpu, format++);
        if (!c)
            break;
        if (c != '%') {
            text[length++] = c;
            continue;
        }
        char spec[32];
        char raw[40];
        size_t n = 0;
        size_t raw_n = 0;
        spec[n++] = '%';
        raw[raw_n++] = '%';
        char conversion = 0;
        bool ended = false;
        u32 digits = 0;
        u32 longs = 0;
        u32 shorts = 0;
        while (n + 4u < sizeof(spec) && raw_n + 2u < sizeof(raw)) {
            const char f = (char)mem_read8(cpu, format);
            if (!f) {
                ended = true;
                break;
            }
            format++;
            raw[raw_n++] = f;
            if (f == 'l' || f == 'h') {
                longs += f == 'l';
                shorts += f == 'h';
                continue;
            }
            spec[n++] = f;
            if (strchr("diuxXcspfgeE%", f)) {
                conversion = f;
                break;
            }
            if (f >= '0' && f <= '9')
                digits++;
            if (!strchr("-+ #0123456789.", f) || digits > SPEC_DIGITS_MAX)
                break;
        }
        spec[n] = 0;
        raw[raw_n] = 0;
        if (ended)
            break;
        if (!conversion) {
            length += printed(snprintf(text + length, size - length, "%s", raw));
            continue;
        }
        const size_t room = size - length;
        if (conversion == 's') {
            char value[256];
            u32 address = next_int(cpu, &int_index);
            size_t k = 0;
            for (; k + 1u < sizeof(value); k++) {
                value[k] = (char)mem_read8(cpu, address + (u32)k);
                if (!value[k])
                    break;
            }
            value[k] = 0;
            length += printed(snprintf(text + length, room, "%s", value));
        } else if (conversion == 'f' || conversion == 'g' || conversion == 'e' || conversion == 'E') {
            const f64 value = float_index <= 8u ? cpu->fpr[float_index] : 0.0;
            float_index++;
            length += printed(snprintf(text + length, room, spec, value));
        } else if (conversion == '%') {
            text[length++] = '%';
        } else if (conversion == 'p') {
            length += printed(snprintf(text + length, room, "%08x", next_int(cpu, &int_index)));
        } else if (longs >= 2u && strchr("diuxX", conversion)) {
            spec[n - 1u] = 'l';
            spec[n++] = 'l';
            spec[n++] = conversion;
            spec[n] = 0;
            const u64 wide = next_int64(cpu, &int_index);
            if (conversion == 'd' || conversion == 'i')
                length += printed(snprintf(text + length, room, spec, (long long)wide));
            else
                length += printed(snprintf(text + length, room, spec, (unsigned long long)wide));
        } else if (shorts && strchr("di", conversion)) {
            const u32 word = next_int(cpu, &int_index);
            const int value = shorts >= 2u ? (int)(signed char)word : (int)(short)word;
            length += printed(snprintf(text + length, room, spec, value));
        } else if (shorts && strchr("uxX", conversion)) {
            const u32 word = next_int(cpu, &int_index);
            length += printed(snprintf(text + length, room, spec, shorts >= 2u ? word & 0xFFu : word & 0xFFFFu));
        } else if (conversion) {
            length += printed(snprintf(text + length, room, spec, next_int(cpu, &int_index)));
        }
        if (length >= size)
            length = size - 1u;
    }
    text[length] = 0;
    return strlen(text);
}

/** OSReport(const char* format, ...): prints the formatted text to the runner's output. */
static void os_report(CPUState* cpu) {
    char text[REPORT_TEXT_MAX];
    const size_t length = system_format_report(cpu, hook_arg(cpu, 0), text, sizeof(text));
    g_reports++;
    printf("[game] %s%s", text, length && text[length - 1u] == '\n' ? "" : "\n");
    hook_return(cpu, 0);
}

void system_hooks_init(const SymMap* map) {
    g_stm_ready = sym_map_address_of(map, "stm_ready");
    g_stm_event_hook_registered = sym_map_address_of(map, "stm_event_hook_registered");
    g_stm_power_callback = sym_map_address_of(map, "stm_power_callback");
    g_stm_reset_callback = sym_map_address_of(map, "stm_reset_callback");
    g_default_power_callback = sym_map_address_of(map, "__OSDefaultPowerCallback");
    g_default_reset_callback = sym_map_address_of(map, "__OSDefaultResetCallback");
    if (g_stm_ready && g_stm_event_hook_registered && g_stm_power_callback && g_stm_reset_callback &&
        g_default_power_callback && g_default_reset_callback)
        hooks_register(map, "__OSInitSTM", stm_init);
    else
        fprintf(stderr, "[system] STM state symbols missing from the map, __OSInitSTM not hooked\n");

    hooks_register(map, "OSReport", os_report);
    hooks_register(map, "__OSInitNet", return_zero);
    hooks_register(map, "__OSInitPlayTime", return_zero);
    hooks_register(map, "__OSStartPlayRecord", return_zero);
}

void system_report(void) {
    printf("\ngame reports  : %" PRIu64 "\n", g_reports);
}
