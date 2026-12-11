// SPDX-License-Identifier: GPL-3.0-or-later
#include "system.h"

#include "hooks.h"
#include "nand.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SC_STATUS_OK 0u
#define SC_ASPECT_4_3 0u
#define SC_ASPECT_16_9 1u
#define SC_LANGUAGE_ENGLISH 1u
#define SC_PROGRESSIVE_OFF 0u
#define SC_PRODUCT_AREA_USA 1u
#define SC_GAME_REGION_USA 1u

#define REPORT_TEXT_MAX 1024u
#define SPEC_DIGITS_MAX 3u
#define SC_MISS_MAX 16u

static u32 g_sc_missed[SC_MISS_MAX];
static u32 g_sc_missed_count;
static u64 g_reports;
static u32 g_sc_aspect = SC_ASPECT_16_9;

static u32 g_stm_ready;
static u32 g_stm_event_hook_registered;
static u32 g_stm_power_callback;
static u32 g_stm_reset_callback;
static u32 g_default_power_callback;
static u32 g_default_reset_callback;

static void return_zero(CPUState* cpu) {
    hook_return(cpu, 0);
}

/**
 * SCInit: there is no settings file to load, so it returns 0. It also initialises the native NAND library, as the
 * console's start-up does before the game runs; a native settings library that replaces this stand-in must keep
 * doing so.
 */
static void sc_init(CPUState* cpu) {
    nand_init_startup();
    hook_return(cpu, 0);
}

/** Remembers a configuration item the game asked for that the runner does not provide. */
static void sc_note_missing(u32 item) {
    for (u32 i = 0; i < g_sc_missed_count; i++)
        if (g_sc_missed[i] == item)
            return;
    if (g_sc_missed_count < SC_MISS_MAX)
        g_sc_missed[g_sc_missed_count++] = item;
}

/** __OSInitSTM: leaves the state the function leaves after opening STM and arming its event hook. */
static void stm_init(CPUState* cpu) {
    mem_write32(cpu, g_stm_power_callback, g_default_power_callback);
    mem_write32(cpu, g_stm_reset_callback, g_default_reset_callback);
    mem_write32(cpu, g_stm_event_hook_registered, 1);
    mem_write32(cpu, g_stm_ready, 1);
    hook_return(cpu, 1);
}

/** SCFindU8Item, SCFindS8Item, SCFindU32Item and SCFindByteArrayItem: no item is stored. */
static void sc_find_none(CPUState* cpu) {
    sc_note_missing(hook_arg(cpu, 1));
    hook_return(cpu, 0);
}

static void sc_aspect_ratio(CPUState* cpu) {
    hook_return(cpu, g_sc_aspect);
}

/** Reads THAWMERE_ASPECT: 16:9 (the default) or 4:3. Any other value is reported and 16:9 is used. */
static void parse_aspect(void) {
    const char* text = getenv("THAWMERE_ASPECT");
    if (!text || !*text || strcmp(text, "16:9") == 0)
        g_sc_aspect = SC_ASPECT_16_9;
    else if (strcmp(text, "4:3") == 0)
        g_sc_aspect = SC_ASPECT_4_3;
    else {
        fprintf(stderr, "[system] THAWMERE_ASPECT \"%s\" is not 16:9 or 4:3; using 16:9\n", text);
        g_sc_aspect = SC_ASPECT_16_9;
    }
}

bool system_aspect_wide(void) {
    return g_sc_aspect == SC_ASPECT_16_9;
}

static void sc_language(CPUState* cpu) {
    hook_return(cpu, SC_LANGUAGE_ENGLISH);
}

static void sc_progressive_mode(CPUState* cpu) {
    hook_return(cpu, SC_PROGRESSIVE_OFF);
}

static void sc_check_status(CPUState* cpu) {
    hook_return(cpu, SC_STATUS_OK);
}

static void sc_product_area(CPUState* cpu) {
    hook_return(cpu, SC_PRODUCT_AREA_USA);
}

static void sc_game_region(CPUState* cpu) {
    hook_return(cpu, SC_GAME_REGION_USA);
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
    hooks_register(map, "SCInit", sc_init);
    hooks_register(map, "SCCheckStatus", sc_check_status);
    hooks_register(map, "SCFindU8Item", sc_find_none);
    hooks_register(map, "SCFindS8Item", sc_find_none);
    parse_aspect();
    hooks_register(map, "SCGetAspectRatio", sc_aspect_ratio);
    hooks_register(map, "SCGetLanguage", sc_language);
    hooks_register(map, "SCGetProgressiveMode", sc_progressive_mode);
    hooks_register(map, "SCFindU32Item", sc_find_none);
    hooks_register(map, "SCFindByteArrayItem", sc_find_none);
    hooks_register(map, "SCGetProductArea", sc_product_area);
    hooks_register(map, "SCGetProductGameRegion", sc_game_region);
}

void system_report(void) {
    printf("\ngame reports  : %" PRIu64 "\n", g_reports);
    if (g_sc_missed_count) {
        printf("configuration items asked for and not provided:");
        for (u32 i = 0; i < g_sc_missed_count; i++)
            printf(" 0x%02x", g_sc_missed[i]);
        printf("\n");
    }
}
