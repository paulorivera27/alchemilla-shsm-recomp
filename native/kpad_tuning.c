// SPDX-License-Identifier: GPL-3.0-or-later
#include "kpad_tuning.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define GENERIC_F1 0.125f
#define GENERIC_N2 127
#define GENERIC_C2 32767
#define GENERIC_T2 255
#define NAME_MAX_LEN 128u
#define LAYOUT_MAX_BYTES (1u << 20)

static const char* const g_label_names[KPAD_TUNE_COUNT] = {"F1", "N1", "N2", "C1", "C2", "T1", "T2", "L1", "L2"};

static const char* const g_reason_texts[] = {
    "read from the game's data",
    "the layout file is missing or unreadable",
    "no line in the layout file",
    "its layout line does not parse",
    "its layout line gives an unknown type",
    "its layout line gives the wrong type",
    "its name is not in the verified map",
    "its map row's size is not 4",
    "its address is outside guest memory",
    "its value fails the checks",
    "pair partner fell back",
};

/** Returns true for the labels stored as f32. */
static bool is_float_label(uint32_t label) {
    return label == KPAD_TUNE_F1 || label == KPAD_TUNE_L1 || label == KPAD_TUNE_L2;
}

const char* kpad_tuning_label_name(uint32_t label) {
    return label < KPAD_TUNE_COUNT ? g_label_names[label] : "?";
}

const char* kpad_tuning_reason_text(uint32_t reason) {
    return reason < sizeof(g_reason_texts) / sizeof(g_reason_texts[0]) ? g_reason_texts[reason] : "?";
}

void kpad_tuning_generic(KpadTuning* tuning) {
    memset(tuning, 0, sizeof(*tuning));
    tuning->f1 = GENERIC_F1;
    tuning->n1 = 0;
    tuning->n2 = GENERIC_N2;
    tuning->c1 = 0;
    tuning->c2 = GENERIC_C2;
    tuning->t1 = 0;
    tuning->t2 = GENERIC_T2;
    tuning->l1 = INFINITY;
    tuning->l2 = INFINITY;
    for (uint32_t i = 0; i < KPAD_TUNE_COUNT; i++)
        tuning->reason[i] = KPAD_TUNE_NO_FILE;
}

/** Returns the label named by the text [start, end), or KPAD_TUNE_COUNT for none. */
static uint32_t find_label(const char* start, const char* end) {
    const size_t n = (size_t)(end - start);
    for (uint32_t i = 0; i < KPAD_TUNE_COUNT; i++)
        if (n == strlen(g_label_names[i]) && memcmp(start, g_label_names[i], n) == 0)
            return i;
    return KPAD_TUNE_COUNT;
}

static const char* skip_blanks(const char* p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r'))
        p++;
    return p;
}

static bool is_token_char(char c) {
    return c != ' ' && c != '\t' && c != '\r' && c != '=' && c != ',';
}

/** One parsed line: the map name and the type it gives (0 f32, 1 s32, 2 another type). */
typedef struct LayoutLine {
    char name[NAME_MAX_LEN];
    int type;
} LayoutLine;

/** Parses the text after the label: "= name, type" with blanks around tokens. Returns false when it does not parse. */
static bool parse_rest(const char* p, const char* end, LayoutLine* out) {
    p = skip_blanks(p, end);
    if (p == end || *p != '=')
        return false;
    p = skip_blanks(p + 1, end);
    const char* name = p;
    while (p < end && is_token_char(*p))
        p++;
    const size_t name_len = (size_t)(p - name);
    if (!name_len || name_len >= NAME_MAX_LEN)
        return false;
    p = skip_blanks(p, end);
    if (p == end || *p != ',')
        return false;
    p = skip_blanks(p + 1, end);
    const char* type = p;
    while (p < end && is_token_char(*p))
        p++;
    const size_t type_len = (size_t)(p - type);
    if (!type_len || skip_blanks(p, end) != end)
        return false;
    memcpy(out->name, name, name_len);
    out->name[name_len] = '\0';
    if (type_len == 3 && memcmp(type, "f32", 3) == 0)
        out->type = 0;
    else if (type_len == 3 && memcmp(type, "s32", 3) == 0)
        out->type = 1;
    else
        out->type = 2;
    return true;
}

/** Returns the verified map's row with the name, or NULL. */
static const SymMapEntry* find_row(const SymMap* verified, const char* name) {
    if (!verified)
        return NULL;
    for (uint32_t i = 0; i < verified->count; i++)
        if (strcmp(verified->entries[i].name, name) == 0)
            return &verified->entries[i];
    return NULL;
}

static uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static float bits_to_float(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

/** Resolves one label's line: its row, its bytes and the type check. Sets the reason; stores the bits on success. */
static void resolve(KpadTuning* tuning, uint32_t label, const LayoutLine* line, const SymMap* verified,
                    KpadTuningRead read, void* context) {
    if (line->type == 2) {
        tuning->reason[label] = KPAD_TUNE_UNKNOWN_TYPE;
        return;
    }
    if ((line->type == 0) != is_float_label(label)) {
        tuning->reason[label] = KPAD_TUNE_WRONG_TYPE;
        return;
    }
    const SymMapEntry* row = find_row(verified, line->name);
    if (!row) {
        tuning->reason[label] = KPAD_TUNE_NOT_IN_MAP;
        return;
    }
    if (row->size != 4u) {
        tuning->reason[label] = KPAD_TUNE_BAD_SIZE;
        return;
    }
    const uint8_t* bytes = read ? read(context, row->address) : NULL;
    if (!bytes) {
        tuning->reason[label] = KPAD_TUNE_OUTSIDE;
        return;
    }
    tuning->address[label] = row->address;
    tuning->bits[label] = be32(bytes);
    tuning->reason[label] = KPAD_TUNE_OK;
}

/** Checks the single values (f32 finite, F1 in (0, 1], L1 and L2 above 0, dead zones at least 0). */
static void check_values(KpadTuning* tuning) {
    for (uint32_t i = 0; i < KPAD_TUNE_COUNT; i++) {
        if (tuning->reason[i] != KPAD_TUNE_OK)
            continue;
        bool good = true;
        if (is_float_label(i)) {
            const float v = bits_to_float(tuning->bits[i]);
            good = isfinite(v) && v > 0.0f && (i != KPAD_TUNE_F1 || v <= 1.0f);
        } else if (i == KPAD_TUNE_N1 || i == KPAD_TUNE_C1 || i == KPAD_TUNE_T1) {
            good = (int32_t)tuning->bits[i] >= 0;
        }
        if (!good)
            tuning->reason[i] = KPAD_TUNE_BAD_VALUE;
    }
    for (uint32_t dead = KPAD_TUNE_N1; dead <= KPAD_TUNE_T1; dead += 2u) {
        const uint32_t upper = dead + 1u;
        if (tuning->reason[dead] == KPAD_TUNE_OK && tuning->reason[upper] == KPAD_TUNE_OK &&
            (int32_t)tuning->bits[upper] <= (int32_t)tuning->bits[dead])
            tuning->reason[upper] = KPAD_TUNE_BAD_VALUE;
        if (tuning->reason[dead] != KPAD_TUNE_OK && tuning->reason[upper] == KPAD_TUNE_OK)
            tuning->reason[upper] = KPAD_TUNE_PARTNER;
        else if (tuning->reason[upper] != KPAD_TUNE_OK && tuning->reason[dead] == KPAD_TUNE_OK)
            tuning->reason[dead] = KPAD_TUNE_PARTNER;
    }
}

/** Stores the values of the labels that came from the game's data over the generic ones. */
static void apply_values(KpadTuning* tuning) {
    float* floats[KPAD_TUNE_COUNT] = {&tuning->f1, NULL, NULL, NULL, NULL, NULL, NULL, &tuning->l1, &tuning->l2};
    int32_t* ints[KPAD_TUNE_COUNT] = {NULL,        &tuning->n1, &tuning->n2, &tuning->c1, &tuning->c2,
                                      &tuning->t1, &tuning->t2, NULL,        NULL};
    for (uint32_t i = 0; i < KPAD_TUNE_COUNT; i++) {
        if (tuning->reason[i] != KPAD_TUNE_OK)
            continue;
        if (floats[i])
            *floats[i] = bits_to_float(tuning->bits[i]);
        else
            *ints[i] = (int32_t)tuning->bits[i];
        tuning->from_game++;
    }
}

/** Returns the end of the label that starts at p: the first blank or '=', or end. */
static const char* find_label_end(const char* p, const char* end) {
    while (p < end && *p != '=' && *p != ' ' && *p != '\t' && *p != '\r')
        p++;
    return p;
}

/** Reads the layout line [start, end), not blank, into the line of its label; a line that gives none is reported. */
static void read_line(KpadTuning* tuning, const char* start, const char* end, uint32_t number, LayoutLine* lines,
                      bool* parsed, FILE* report) {
    const char* label_end = find_label_end(start, end);
    const uint32_t label = find_label(start, label_end);
    if (label == KPAD_TUNE_COUNT) {
        if (report)
            fprintf(report, "kpad tuning: layout line %u: unknown label, ignored\n", number);
        return;
    }
    if (tuning->line[label]) {
        if (report)
            fprintf(report, "kpad tuning: layout line %u: a later line for %s, ignored\n", number,
                    g_label_names[label]);
        return;
    }
    tuning->line[label] = number;
    parsed[label] = parse_rest(label_end, end, &lines[label]);
    if (parsed[label])
        return;
    tuning->reason[label] = KPAD_TUNE_BAD_LINE;
    if (report)
        fprintf(report, "kpad tuning: layout line %u does not parse (label %s)\n", number, g_label_names[label]);
}

/** Reads every line of the layout text into lines and marks the labels whose line parsed. */
static void read_layout(KpadTuning* tuning, const char* text, LayoutLine* lines, bool* parsed, FILE* report) {
    uint32_t number = 0;
    const char* p = text;
    while (*p) {
        const char* eol = strchr(p, '\n');
        const char* end = eol ? eol : p + strlen(p);
        const char* next = eol ? eol + 1 : end;
        number++;
        const char* hash = memchr(p, '#', (size_t)(end - p));
        if (hash)
            end = hash;
        const char* start = skip_blanks(p, end);
        if (start != end)
            read_line(tuning, start, end, number, lines, parsed, report);
        p = next;
    }
}

/** Reports the labels that use the generic value, with the reason, and how many came from the game's data. */
static void report_tuning(const KpadTuning* tuning, FILE* report) {
    for (uint32_t i = 0; i < KPAD_TUNE_COUNT; i++)
        if (tuning->reason[i] != KPAD_TUNE_OK)
            fprintf(report, "kpad tuning: %s uses the generic value: %s\n", g_label_names[i],
                    g_reason_texts[tuning->reason[i]]);
    fprintf(report, "kpad tuning: %u of %u from the game's data\n", tuning->from_game, (unsigned)KPAD_TUNE_COUNT);
}

uint32_t kpad_tuning_load(KpadTuning* tuning, const char* layout_text, const SymMap* verified, KpadTuningRead read,
                          void* context, FILE* report) {
    kpad_tuning_generic(tuning);
    tuning->loaded = true;
    if (layout_text) {
        for (uint32_t i = 0; i < KPAD_TUNE_COUNT; i++)
            tuning->reason[i] = KPAD_TUNE_NO_LINE;
        LayoutLine lines[KPAD_TUNE_COUNT];
        bool parsed[KPAD_TUNE_COUNT] = {false};
        read_layout(tuning, layout_text, lines, parsed, report);
        for (uint32_t i = 0; i < KPAD_TUNE_COUNT; i++)
            if (parsed[i])
                resolve(tuning, i, &lines[i], verified, read, context);
        check_values(tuning);
    }
    apply_values(tuning);
    if (report)
        report_tuning(tuning, report);
    return tuning->from_game;
}

/** Reads a whole text file into a new buffer, or returns NULL. */
static char* read_text(const char* path) {
    if (!path)
        return NULL;
    FILE* file = fopen(path, "rb");
    if (!file)
        return NULL;
    char* text = (char*)malloc(LAYOUT_MAX_BYTES + 1u);
    size_t n = text ? fread(text, 1, LAYOUT_MAX_BYTES, file) : 0;
    const bool bad = !text || ferror(file) || !feof(file);
    fclose(file);
    if (bad) {
        free(text);
        return NULL;
    }
    text[n] = '\0';
    return text;
}

uint32_t kpad_tuning_load_files(KpadTuning* tuning, const char* layout_path, const char* verified_path,
                                KpadTuningRead read, void* context, FILE* report) {
    char* text = read_text(layout_path);
    SymMap verified;
    memset(&verified, 0, sizeof(verified));
    if (!verified_path || !sym_map_load(&verified, verified_path))
        memset(&verified, 0, sizeof(verified));
    const uint32_t n = kpad_tuning_load(tuning, text, &verified, read, context, report);
    sym_map_free(&verified);
    free(text);
    return n;
}

uint32_t kpad_tuning_changed(const KpadTuning* tuning, KpadTuningRead read, void* context, FILE* report) {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < KPAD_TUNE_COUNT; i++) {
        if (tuning->reason[i] != KPAD_TUNE_OK)
            continue;
        const uint8_t* bytes = read ? read(context, tuning->address[i]) : NULL;
        if (bytes && be32(bytes) == tuning->bits[i])
            continue;
        mask |= 1u << i;
        if (report)
            fprintf(report, "kpad tuning: %s changed since it was read\n", g_label_names[i]);
    }
    return mask;
}
