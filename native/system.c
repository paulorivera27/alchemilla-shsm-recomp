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

static void return_zero(CPUState* cpu) {
    hook_return(cpu, 0);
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

/** The next variadic arguments of a guest call. */
typedef struct GuestArgs {
    u32 next_int;
    u32 next_float;
} GuestArgs;

/** One conversion of a guest format: as the host's printf takes it without length letters, and as it was written. */
typedef struct FormatSpec {
    char text[32];
    char raw[40];
    char conversion;
    u32 longs;
    u32 shorts;
} FormatSpec;

/**
 * Reads the conversion whose text after the '%' starts at *format, and moves *format past it. conversion stays 0 for
 * one that is not known. Returns false when the format ends inside it.
 */
static bool read_spec(CPUState* cpu, u32* format, FormatSpec* spec) {
    *spec = (FormatSpec){.text = "%", .raw = "%"};
    size_t n = 1;
    size_t raw_n = 1;
    u32 digits = 0;
    while (n + 4u < sizeof(spec->text) && raw_n + 2u < sizeof(spec->raw)) {
        const char f = (char)mem_read8(cpu, *format);
        if (!f)
            return false;
        (*format)++;
        spec->raw[raw_n++] = f;
        if (f == 'l' || f == 'h') {
            spec->longs += f == 'l';
            spec->shorts += f == 'h';
            continue;
        }
        spec->text[n++] = f;
        if (strchr("diuxXcspfgeE%", f)) {
            spec->conversion = f;
            break;
        }
        if (f >= '0' && f <= '9')
            digits++;
        if (!strchr("-+ #0123456789.", f) || digits > SPEC_DIGITS_MAX)
            break;
    }
    return true;
}

/** Prints the next argument as spec asks into out, which holds room bytes. Returns the length it needed. */
static size_t print_argument(CPUState* cpu, FormatSpec* spec, GuestArgs* args, char* out, size_t room) {
    if (spec->conversion == 's') {
        char value[256];
        u32 address = next_int(cpu, &args->next_int);
        size_t k = 0;
        for (; k + 1u < sizeof(value); k++) {
            value[k] = (char)mem_read8(cpu, address + (u32)k);
            if (!value[k])
                break;
        }
        value[k] = 0;
        return printed(snprintf(out, room, "%s", value));
    }
    if (spec->conversion == 'f' || spec->conversion == 'g' || spec->conversion == 'e' || spec->conversion == 'E') {
        const f64 value = args->next_float <= 8u ? cpu->fpr[args->next_float] : 0.0;
        args->next_float++;
        return printed(snprintf(out, room, spec->text, value));
    }
    if (spec->conversion == '%') {
        return printed(snprintf(out, room, "%%"));
    }
    if (spec->conversion == 'p') {
        return printed(snprintf(out, room, "%08x", next_int(cpu, &args->next_int)));
    }
    if (spec->longs >= 2u && strchr("diuxX", spec->conversion)) {
        char* end = spec->text + strlen(spec->text) - 1u;
        snprintf(end, sizeof(spec->text) - (size_t)(end - spec->text), "ll%c", spec->conversion);
        const u64 wide = next_int64(cpu, &args->next_int);
        if (spec->conversion == 'd' || spec->conversion == 'i')
            return printed(snprintf(out, room, spec->text, (long long)wide));
        return printed(snprintf(out, room, spec->text, (unsigned long long)wide));
    }
    if (spec->shorts && strchr("di", spec->conversion)) {
        const u32 word = next_int(cpu, &args->next_int);
        const int value = spec->shorts >= 2u ? (int)(signed char)word : (int)(short)word;
        return printed(snprintf(out, room, spec->text, value));
    }
    if (spec->shorts && strchr("uxX", spec->conversion)) {
        const u32 word = next_int(cpu, &args->next_int);
        return printed(snprintf(out, room, spec->text, spec->shorts >= 2u ? word & 0xFFu : word & 0xFFFFu));
    }
    return printed(snprintf(out, room, spec->text, next_int(cpu, &args->next_int)));
}

size_t system_format_report(CPUState* cpu, u32 format, char* text, size_t size) {
    if (!size)
        return 0;
    size_t length = 0;
    GuestArgs args = {1, 1};
    for (u32 guard = 0; guard < REPORT_TEXT_MAX && length + 1u < size; guard++) {
        const char c = (char)mem_read8(cpu, format++);
        if (!c)
            break;
        if (c != '%') {
            text[length++] = c;
            continue;
        }
        FormatSpec spec;
        if (!read_spec(cpu, &format, &spec))
            break;
        if (spec.conversion)
            length += print_argument(cpu, &spec, &args, text + length, size - length);
        else
            length += printed(snprintf(text + length, size - length, "%s", spec.raw));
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
    hooks_register(map, "OSReport", os_report);
    hooks_register(map, "__OSInitNet", return_zero);
    hooks_register(map, "__OSInitPlayTime", return_zero);
    hooks_register(map, "__OSStartPlayRecord", return_zero);
}

void system_report(void) {
    printf("\ngame reports  : %" PRIu64 "\n", g_reports);
}
