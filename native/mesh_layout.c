// SPDX-License-Identifier: GPL-3.0-or-later
#include "mesh_layout.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define BLANKS " \t\r\n"

static const char* const g_names[MESH_LAYOUT_LABELS] = {
    "skin_weights",         "skin_indices",       "streams_out_positions", "streams_out_normals",
    "streams_in_positions", "streams_in_normals", "streams_position_size", "streams_normal_size",
    "streams_normal_gap",   "streams_count",      "gqr_weights",           "gqr_positions",
    "gqr_normals",
};

const char* mesh_layout_label_name(MeshLayoutLabel label) {
    return label < MESH_LAYOUT_LABELS ? g_names[label] : "?";
}

/** Returns the label with the given name, or MESH_LAYOUT_LABELS for none. */
static u32 find_label(const char* name) {
    u32 label = 0;
    while (label < MESH_LAYOUT_LABELS && strcmp(g_names[label], name) != 0)
        label++;
    return label;
}

/** Cuts the blanks from both ends of text in place. Returns its first other character. */
static char* trim(char* text) {
    text += strspn(text, BLANKS);
    size_t length = strlen(text);
    while (length && strchr(BLANKS, text[length - 1u]))
        length--;
    text[length] = 0;
    return text;
}

/** Parses a whole token as an unsigned 32-bit number, decimal or hexadecimal with 0x. Returns false otherwise. */
static bool parse_number(const char* text, u32* out) {
    const bool hex = text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    const char* digits = hex ? text + 2 : text;
    if (hex ? !isxdigit((unsigned char)*digits) : !isdigit((unsigned char)*digits))
        return false;
    char* end = NULL;
    errno = 0;
    const unsigned long long value = strtoull(digits, &end, hex ? 16 : 10);
    if (*end || errno || value > UINT32_MAX)
        return false;
    *out = (u32)value;
    return true;
}

/** Parses one line into layout and marks its label in seen. Returns false on a fault, described in error. */
static bool parse_line(MeshLayout* layout, bool* seen, char* line, u32 number, char* error, size_t error_size) {
    line[strcspn(line, "#")] = 0;
    char* name = trim(line);
    if (!*name)
        return true;
    char* equals = strchr(name, '=');
    if (!equals) {
        snprintf(error, error_size, "line %u does not parse", number);
        return false;
    }
    *equals = 0;
    name = trim(name);
    const u32 label = find_label(name);
    if (label == MESH_LAYOUT_LABELS) {
        snprintf(error, error_size, "line %u has an unknown label", number);
        return false;
    }
    if (seen[label]) {
        snprintf(error, error_size, "line %u repeats %s", number, g_names[label]);
        return false;
    }
    if (!parse_number(trim(equals + 1), &layout->value[label])) {
        snprintf(error, error_size, "line %u gives no valid number for %s", number, g_names[label]);
        return false;
    }
    seen[label] = true;
    return true;
}

/** Checks the offsets of the labels first to last, one structure, and sets its span. Returns false on a fault. */
static bool check_offsets(const MeshLayout* layout, u32 first, u32 last, MeshSpan* span, char* error,
                          size_t error_size) {
    u32 low = MESH_LAYOUT_OFFSET_END;
    u32 high = 0;
    for (u32 label = first; label <= last; label++) {
        const u32 offset = layout->value[label];
        if (offset % 4u || offset >= MESH_LAYOUT_OFFSET_END) {
            snprintf(error, error_size, "%s is not a multiple of 4 below %u", g_names[label], MESH_LAYOUT_OFFSET_END);
            return false;
        }
        for (u32 other = first; other < label; other++) {
            if (layout->value[other] == offset) {
                snprintf(error, error_size, "%s and %s are the same offset", g_names[other], g_names[label]);
                return false;
            }
        }
        low = offset < low ? offset : low;
        high = offset > high ? offset : high;
    }
    span->first = low;
    span->size = high + 4u - low;
    return true;
}

bool mesh_layout_read(MeshLayout* layout, FILE* file, char* error, size_t error_size) {
    bool seen[MESH_LAYOUT_LABELS] = {false};
    char* line = NULL;
    size_t capacity = 0;
    bool ok = true;
    memset(layout, 0, sizeof(*layout));
    for (u32 number = 1; ok && getline(&line, &capacity, file) >= 0; number++)
        ok = parse_line(layout, seen, line, number, error, error_size);
    free(line);
    if (ok && !feof(file)) {
        snprintf(error, error_size, "the file cannot be read");
        return false;
    }
    for (u32 label = 0; ok && label < MESH_LAYOUT_LABELS; label++) {
        if (!seen[label]) {
            snprintf(error, error_size, "%s is missing", g_names[label]);
            ok = false;
        }
    }
    return ok && check_offsets(layout, MESH_SKIN_WEIGHTS, MESH_SKIN_INDICES, &layout->skin, error, error_size) &&
           check_offsets(layout, MESH_STREAMS_OUT_POSITIONS, MESH_STREAMS_COUNT, &layout->streams, error, error_size);
}

bool mesh_layout_load(MeshLayout* layout, const char* path, char* error, size_t error_size) {
    FILE* file = path ? fopen(path, "r") : NULL;
    if (!file) {
        snprintf(error, error_size, "the file is missing or unreadable");
        return false;
    }
    const bool ok = mesh_layout_read(layout, file, error, error_size);
    fclose(file);
    return ok;
}
