// SPDX-License-Identifier: GPL-3.0-or-later
#include "rvlax_layout.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_MAX_LEN 1024u

/** Writes a formatted reason into error when there is room for it. */
static void fail(char* error, size_t error_size, const char* format, const char* detail) {
    if (error && error_size)
        snprintf(error, error_size, format, detail);
}

/** Removes leading and trailing white space in place and returns the start of the text. */
static char* trim(char* text) {
    while (*text && isspace((unsigned char)*text))
        text++;
    size_t length = strlen(text);
    while (length && isspace((unsigned char)text[length - 1u]))
        text[--length] = '\0';
    return text;
}

/** Parses one whole-string unsigned number into out; returns false for empty, malformed or out-of-range text. */
static bool parse_number(const char* text, uint32_t* out) {
    if (!*text || *text == '-' || *text == '+')
        return false;
    char* end = NULL;
    errno = 0;
    const bool hex = text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    if (text[0] == '0' && text[1] && !hex)
        return false;
    const unsigned long value = strtoul(text, &end, hex ? 16 : 10);
    if (errno || end == text || *end || value > 0xFFFFFFFFul)
        return false;
    *out = (uint32_t)value;
    return true;
}

/** Splits value on white space and commas into at most max tokens in place; returns the count or -1 when too many. */
static int split_tokens(char* value, char** tokens, int max) {
    int count = 0;
    char* cursor = value;
    while (*cursor) {
        while (*cursor && (isspace((unsigned char)*cursor) || *cursor == ','))
            cursor++;
        if (!*cursor)
            break;
        if (count == max)
            return -1;
        tokens[count++] = cursor;
        while (*cursor && !isspace((unsigned char)*cursor) && *cursor != ',')
            cursor++;
        if (*cursor)
            *cursor++ = '\0';
    }
    return count;
}

/** Parses a list of numbers into out, at most max of them; returns false on a malformed token or overflow. */
static bool parse_number_list(char* value, uint32_t* out, uint32_t* count, uint32_t max) {
    char* tokens[RVLAX_NAMES_MAX];
    const int found = split_tokens(value, tokens, (int)(max < RVLAX_NAMES_MAX ? max : RVLAX_NAMES_MAX));
    if (found < 0)
        return false;
    for (int i = 0; i < found; i++)
        if (!parse_number(tokens[i], &out[i]))
            return false;
    *count = (uint32_t)found;
    return true;
}

/** Parses a list of names into out, rejecting names that do not fit. */
static bool parse_name_list(char* value, char (*out)[RVLAX_NAME_MAX], uint32_t* count) {
    char* tokens[RVLAX_NAMES_MAX];
    const int found = split_tokens(value, tokens, RVLAX_NAMES_MAX);
    if (found < 0)
        return false;
    for (int i = 0; i < found; i++) {
        if (strlen(tokens[i]) >= RVLAX_NAME_MAX)
            return false;
        strcpy(out[i], tokens[i]);
    }
    *count = (uint32_t)found;
    return true;
}

/** Parses a list of mask@offset+size tokens into the layout's change map; false on a malformed or over-long list. */
static bool parse_change_map(char* value, RvlaxLayout* layout) {
    char* tokens[RVLAX_CHANGE_RANGES_MAX];
    const int found = split_tokens(value, tokens, (int)RVLAX_CHANGE_RANGES_MAX);
    if (found < 0)
        return false;
    for (int i = 0; i < found; i++) {
        char* at = strchr(tokens[i], '@');
        char* plus = at ? strchr(at, '+') : NULL;
        if (!at || !plus)
            return false;
        *at = '\0';
        *plus = '\0';
        if (!parse_number(tokens[i], &layout->change_mask[i]) || !parse_number(at + 1, &layout->change_offset[i]) ||
            !parse_number(plus + 1, &layout->change_size[i]))
            return false;
    }
    layout->change_count = (uint32_t)found;
    return true;
}

static const char* const g_setter_names[RVLAX_SETTER_COUNT] = {
    [RVLAX_SETTER_STATE] = "AXSetVoiceState",
    [RVLAX_SETTER_TYPE] = "AXSetVoiceType",
    [RVLAX_SETTER_SRC_TYPE] = "AXSetVoiceSrcType",
    [RVLAX_SETTER_ADDR] = "AXSetVoiceAddr",
    [RVLAX_SETTER_CURRENT_ADDR] = "AXSetVoiceCurrentAddr",
    [RVLAX_SETTER_ADPCM] = "AXSetVoiceAdpcm",
    [RVLAX_SETTER_ADPCM_LOOP] = "AXSetVoiceAdpcmLoop",
    [RVLAX_SETTER_SRC] = "AXSetVoiceSrc",
    [RVLAX_SETTER_SRC_RATIO] = "AXSetVoiceSrcRatio",
    [RVLAX_SETTER_LPF] = "AXSetVoiceLpf",
    [RVLAX_SETTER_LPF_COEFS] = "AXSetVoiceLpfCoefs",
    [RVLAX_SETTER_BIQUAD] = "AXSetVoiceBiquad",
    [RVLAX_SETTER_BIQUAD_COEFS] = "AXSetVoiceBiquadCoefs",
    [RVLAX_SETTER_RMT_ON] = "AXSetVoiceRmtOn",
    [RVLAX_SETTER_GET_LPF_COEFS] = "AXGetLpfCoefs",
};

const char* rvlax_setter_name(uint32_t setter) {
    return setter < RVLAX_SETTER_COUNT ? g_setter_names[setter] : NULL;
}

/** Returns the function of RvlaxSetter with this name, or RVLAX_SETTER_COUNT. */
static uint32_t find_setter(const char* name) {
    uint32_t setter = 0;
    while (setter < RVLAX_SETTER_COUNT && strcmp(g_setter_names[setter], name) != 0)
        setter++;
    return setter;
}

/** Replaces the marks of the native_setters list with the names in value, noting the names that are unknown. */
static void parse_native_setters(char* value, RvlaxLayout* layout) {
    for (uint32_t i = 0; i < RVLAX_SETTER_COUNT; i++)
        layout->setters[i].listed = false;
    layout->unknown_setter_count = 0;
    char* tokens[LINE_MAX_LEN / 2u];
    const int found = split_tokens(value, tokens, (int)(LINE_MAX_LEN / 2u));
    for (int i = 0; i < found; i++) {
        const char* token = tokens[i];
        const uint32_t setter = find_setter(token);
        if (setter < RVLAX_SETTER_COUNT) {
            layout->setters[setter].listed = true;
            continue;
        }
        if (layout->unknown_setter_count < RVLAX_UNKNOWN_SETTERS_MAX)
            snprintf(layout->unknown_setters[layout->unknown_setter_count], RVLAX_NAME_MAX, "%.*s",
                     (int)(RVLAX_NAME_MAX - 1u), token);
        layout->unknown_setter_count++;
    }
}

/** Stores the set or the clear mask of the setter called name; a key for an unknown name is ignored. */
static void parse_setter_mask(const char* name, const char* value, bool clear, RvlaxLayout* layout) {
    const uint32_t setter = find_setter(name);
    if (setter == RVLAX_SETTER_COUNT)
        return;
    RvlaxSetterEntry* entry = &layout->setters[setter];
    uint32_t mask = 0;
    const bool ok = parse_number(value, &mask);
    if (clear) {
        entry->clear = ok ? mask : 0u;
        entry->bad_clear = !ok;
    } else {
        entry->set = ok ? mask : 0u;
        entry->bad_set = !ok;
    }
}

typedef struct NumberKey {
    const char* name;
    size_t offset;
    bool required;
} NumberKey;

static const NumberKey g_number_keys[] = {
    {"voice_array_base", offsetof(RvlaxLayout, array_base), true},
    {"voice_stride", offsetof(RvlaxLayout, stride), true},
    {"voice_count", offsetof(RvlaxLayout, count), true},
    {"index_word", offsetof(RvlaxLayout, index_word), true},
    {"priority_word", offsetof(RvlaxLayout, priority_word), true},
    {"callback_word", offsetof(RvlaxLayout, callback_word), true},
    {"context_word", offsetof(RvlaxLayout, context_word), true},
    {"flag_word", offsetof(RvlaxLayout, flag_word), true},
    {"param_area", offsetof(RvlaxLayout, param_area), true},
    {"reset_flag_word", offsetof(RvlaxLayout, reset_flag_word), false},
};

#define NUMBER_KEY_COUNT (sizeof(g_number_keys) / sizeof(g_number_keys[0]))

/** Copies a name value into a fixed buffer; false when it does not fit. */
static bool copy_name(char* out, const char* value) {
    if (strlen(value) >= RVLAX_NAME_MAX)
        return false;
    strcpy(out, value);
    return true;
}

/** Applies one key and value to the layout. Returns false with error set when a known key is malformed. */
static bool apply(RvlaxLayout* layout, const char* key, char* value, bool* seen, bool* variant_ok, char* error,
                  size_t error_size) {
    for (size_t i = 0; i < NUMBER_KEY_COUNT; i++) {
        if (strcmp(key, g_number_keys[i].name) != 0)
            continue;
        if (!parse_number(value, (uint32_t*)((char*)layout + g_number_keys[i].offset))) {
            fail(error, error_size, "bad number for %s", key);
            return false;
        }
        seen[i] = true;
        return true;
    }
    bool ok = true;
    if (strcmp(key, "param_variant") == 0) {
        *variant_ok = strcmp(value, "L3") == 0;
        if (!*variant_ok) {
            fail(error, error_size, "unsupported param_variant %s", value);
            return false;
        }
    } else if (strcmp(key, "link_a") == 0 || strcmp(key, "link_b") == 0) {
        uint32_t word = 0;
        const uint32_t slot = key[5] == 'a' ? 0u : 1u;
        ok = parse_number(value, &word);
        if (ok) {
            layout->link_words[slot] = word;
            if (layout->link_count < slot + 1u)
                layout->link_count = slot + 1u;
        }
    } else if (strcmp(key, "internal_words") == 0) {
        ok = parse_number_list(value, layout->internal_words, &layout->internal_count, RVLAX_LIST_WORDS_MAX);
    } else if (strcmp(key, "reset_zero_words") == 0) {
        ok = parse_number_list(value, layout->reset_zero_words, &layout->reset_zero_count, RVLAX_LIST_WORDS_MAX);
    } else if (strcmp(key, "range_first") == 0) {
        ok = copy_name(layout->range_first, value);
    } else if (strcmp(key, "range_last") == 0) {
        ok = copy_name(layout->range_last, value);
    } else if (strcmp(key, "verified_names") == 0) {
        ok = parse_name_list(value, layout->verified_names, &layout->verified_count);
    } else if (strcmp(key, "pure_names") == 0) {
        ok = parse_name_list(value, layout->pure_names, &layout->pure_name_count);
    } else if (strcmp(key, "change_map") == 0) {
        ok = parse_change_map(value, layout);
    } else if (strcmp(key, "pure_addresses") == 0) {
        ok = parse_number_list(value, layout->pure_addresses, &layout->pure_address_count, RVLAX_PURE_ADDRESSES_MAX);
    } else if (strcmp(key, "stop_pending_word") == 0) {
        layout->has_stop_pending_word = parse_number(value, &layout->stop_pending_word);
    } else if (strcmp(key, "native_setters") == 0) {
        parse_native_setters(value, layout);
    } else if (strncmp(key, "setter_flag.", 12) == 0) {
        parse_setter_mask(key + 12, value, false, layout);
    } else if (strncmp(key, "setter_clear.", 13) == 0) {
        parse_setter_mask(key + 13, value, true, layout);
    }
    if (!ok)
        fail(error, error_size, "bad value for %s", key);
    return ok;
}

bool rvlax_layout_parse(const char* text, RvlaxLayout* layout, char* error, size_t error_size) {
    memset(layout, 0, sizeof(*layout));
    bool seen[NUMBER_KEY_COUNT] = {false};
    bool variant_seen = false;
    bool variant_ok = false;
    const char* cursor = text;
    while (*cursor) {
        char line[LINE_MAX_LEN];
        size_t length = 0;
        while (cursor[length] && cursor[length] != '\n')
            length++;
        if (length >= LINE_MAX_LEN) {
            fail(error, error_size, "%s", "a line is too long");
            return false;
        }
        memcpy(line, cursor, length);
        line[length] = '\0';
        cursor += length;
        if (*cursor == '\n')
            cursor++;
        char* hash = strchr(line, '#');
        if (hash)
            *hash = '\0';
        char* equals = strchr(line, '=');
        if (!equals)
            continue;
        *equals = '\0';
        char* key = trim(line);
        char* value = trim(equals + 1);
        if (strcmp(key, "param_variant") == 0)
            variant_seen = true;
        if (!apply(layout, key, value, seen, &variant_ok, error, error_size))
            return false;
    }
    for (size_t i = 0; i < NUMBER_KEY_COUNT; i++) {
        if (g_number_keys[i].required && !seen[i]) {
            fail(error, error_size, "missing key %s", g_number_keys[i].name);
            return false;
        }
    }
    if (!variant_seen) {
        fail(error, error_size, "%s", "missing key param_variant");
        return false;
    }
    return rvlax_layout_check(layout, error, error_size);
}

/** True when a word of size bytes at offset lies inside the stride. */
static bool fits(const RvlaxLayout* layout, uint32_t offset, uint32_t size) {
    return offset <= layout->stride && size <= layout->stride - offset;
}

/** True when the two ranges [a, a + a_size) and [b, b + b_size) share a byte. */
static bool overlaps(uint32_t a, uint32_t a_size, uint32_t b, uint32_t b_size) {
    return a < b + b_size && b < a + a_size;
}

/** True when the range [offset, offset + size) touches one of the five named words. */
static bool hits_named(const uint32_t* words, uint32_t offset, uint32_t size) {
    for (uint32_t i = 0; i < 5u; i++)
        if (overlaps(offset, size, words[i], 4u))
            return true;
    return false;
}

bool rvlax_layout_check(const RvlaxLayout* layout, char* error, size_t error_size) {
    if (!layout->count || layout->count > RVLAX_VOICES_MAX) {
        fail(error, error_size, "%s", "voice_count must be 1 to 256");
        return false;
    }
    if (layout->stride % 4u || layout->stride < RVLAX_PARAM_AREA_SIZE || layout->stride > 0x10000u ||
        layout->param_area > layout->stride - RVLAX_PARAM_AREA_SIZE) {
        fail(error, error_size, "%s",
             "voice_stride must be a multiple of 4, at most 0x10000 and hold the parameter area");
        return false;
    }
    if (layout->array_base % 4u || layout->array_base > 0xFFFFFFFFu - layout->stride * layout->count) {
        fail(error, error_size, "%s", "voice_array_base is misaligned or the array wraps");
        return false;
    }
    if (layout->param_area % 4u) {
        fail(error, error_size, "%s", "param_area must be a multiple of 4");
        return false;
    }
    const uint32_t words[5] = {layout->index_word, layout->priority_word, layout->callback_word, layout->context_word,
                               layout->flag_word};
    for (uint32_t i = 0; i < 5u; i++) {
        if (words[i] % 4u || !fits(layout, words[i], 4u) ||
            overlaps(words[i], 4u, layout->param_area, RVLAX_PARAM_AREA_SIZE)) {
            fail(error, error_size, "%s",
                 "a named word is misaligned, outside the stride or inside the parameter area");
            return false;
        }
        for (uint32_t j = i + 1u; j < 5u; j++) {
            if (words[i] == words[j]) {
                fail(error, error_size, "%s", "two named words share an offset");
                return false;
            }
        }
    }
    for (uint32_t i = 0; i < layout->link_count; i++) {
        if (layout->link_words[i] % 4u || !fits(layout, layout->link_words[i], 4u) ||
            hits_named(words, layout->link_words[i], 4u)) {
            fail(error, error_size, "%s", "a link word is misaligned, outside the stride or on a named word");
            return false;
        }
    }
    for (uint32_t i = 0; i < layout->internal_count; i++) {
        if (layout->internal_words[i] % 2u || !fits(layout, layout->internal_words[i], 4u) ||
            hits_named(words, layout->internal_words[i], 4u)) {
            fail(error, error_size, "%s", "an internal word is misaligned, outside the stride or on a named word");
            return false;
        }
    }
    for (uint32_t i = 0; i < layout->reset_zero_count; i++) {
        if (layout->reset_zero_words[i] % 2u || !fits(layout, layout->reset_zero_words[i], 2u) ||
            hits_named(words, layout->reset_zero_words[i], 2u)) {
            fail(error, error_size, "%s", "a reset word is misaligned, outside the stride or on a named word");
            return false;
        }
    }
    for (uint32_t i = 0; i < layout->change_count; i++) {
        if (!layout->change_mask[i] || !layout->change_size[i] || layout->change_offset[i] > RVLAX_PARAM_AREA_SIZE ||
            layout->change_size[i] > RVLAX_PARAM_AREA_SIZE - layout->change_offset[i]) {
            fail(error, error_size, "%s", "a change map entry has no bit, no size or lies outside the parameter area");
            return false;
        }
    }
    return true;
}

/** True when the stop-pending word is present and lies where the state setter may write it. */
static bool stop_pending_usable(const RvlaxLayout* layout) {
    const uint32_t offset = layout->stop_pending_word;
    const uint32_t words[5] = {layout->index_word, layout->priority_word, layout->callback_word, layout->context_word,
                               layout->flag_word};
    return layout->has_stop_pending_word && offset % 4u == 0u && fits(layout, offset, 4u) &&
           !overlaps(offset, 4u, layout->param_area, RVLAX_PARAM_AREA_SIZE) && !hits_named(words, offset, 4u);
}

const char* rvlax_layout_setter_problem(const RvlaxLayout* layout, uint32_t setter) {
    if (setter >= RVLAX_SETTER_COUNT)
        return "not a function the library implements";
    if (setter == RVLAX_SETTER_GET_LPF_COEFS)
        return NULL;
    const RvlaxSetterEntry* entry = &layout->setters[setter];
    if (entry->bad_set)
        return "unreadable setter_flag value";
    if (entry->bad_clear)
        return "unreadable setter_clear value";
    if (!entry->set)
        return "setter_flag is missing or zero";
    if (entry->set & entry->clear)
        return "setter_flag and setter_clear overlap";
    if (setter == RVLAX_SETTER_STATE && !stop_pending_usable(layout))
        return "stop_pending_word is missing or unusable";
    return NULL;
}
