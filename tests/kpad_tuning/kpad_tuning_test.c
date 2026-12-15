// SPDX-License-Identifier: GPL-3.0-or-later
#include "kpad_tuning.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MEM_BASE 0x80001000u
#define MEM_SIZE 0x100u
#define OUTSIDE_ADDRESS 0x70000000u
#define REPORT_MAX 8192u

static int g_failures;
static uint8_t g_mem[MEM_SIZE];

static void check(bool ok, const char* what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        g_failures++;
    }
}

/** Test guest memory: MEM_SIZE bytes at MEM_BASE. */
static const uint8_t* read_mem(void* context, uint32_t address) {
    (void)context;
    if (address < MEM_BASE || address + 4u > MEM_BASE + MEM_SIZE)
        return NULL;
    return &g_mem[address - MEM_BASE];
}

static void put32(uint32_t address, uint32_t value) {
    uint8_t* p = &g_mem[address - MEM_BASE];
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static void putf(uint32_t address, float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    put32(address, bits);
}

/** Made-up values at made-up addresses. */
static void fill_memory(void) {
    memset(g_mem, 0, sizeof(g_mem));
    putf(MEM_BASE + 0x00, 0.3f);
    put32(MEM_BASE + 0x04, 7u);
    put32(MEM_BASE + 0x08, 40u);
    put32(MEM_BASE + 0x0C, 21u);
    put32(MEM_BASE + 0x10, 500u);
    put32(MEM_BASE + 0x14, 11u);
    put32(MEM_BASE + 0x18, 99u);
    putf(MEM_BASE + 0x1C, 2.5f);
    putf(MEM_BASE + 0x20, 1.75f);
    putf(MEM_BASE + 0x24, 0.0f);
    putf(MEM_BASE + 0x28, -1.0f);
    putf(MEM_BASE + 0x2C, NAN);
    put32(MEM_BASE + 0x30, 21u);
}

typedef struct MapRow {
    uint32_t address;
    uint32_t size;
    const char* name;
} MapRow;

static const MapRow g_rows[] = {
    {MEM_BASE + 0x00, 4, "made_rate"},   {MEM_BASE + 0x04, 4, "made_nun_lo"}, {MEM_BASE + 0x08, 4, "made_nun_hi"},
    {MEM_BASE + 0x0C, 4, "made_cls_lo"}, {MEM_BASE + 0x10, 4, "made_cls_hi"}, {MEM_BASE + 0x14, 4, "made_trg_lo"},
    {MEM_BASE + 0x18, 4, "made_trg_hi"}, {MEM_BASE + 0x1C, 4, "made_lim_a"},  {MEM_BASE + 0x20, 4, "made_lim_b"},
    {MEM_BASE + 0x24, 4, "made_zero"},   {MEM_BASE + 0x28, 4, "made_neg"},    {MEM_BASE + 0x2C, 4, "made_nan"},
    {MEM_BASE + 0x30, 4, "made_equal"},  {MEM_BASE + 0x34, 8, "made_wide"},   {OUTSIDE_ADDRESS, 4, "made_far"},
};

static SymMap g_map;

static void build_map(void) {
    const uint32_t n = (uint32_t)(sizeof(g_rows) / sizeof(g_rows[0]));
    g_map.entries = (SymMapEntry*)calloc(n, sizeof(SymMapEntry));
    g_map.count = n;
    g_map.capacity = n;
    for (uint32_t i = 0; i < n; i++) {
        g_map.entries[i].address = g_rows[i].address;
        g_map.entries[i].size = g_rows[i].size;
        snprintf(g_map.entries[i].name, sizeof(g_map.entries[i].name), "%s", g_rows[i].name);
    }
}

static const char g_valid[] = "# made-up layout\n"
                              "F1 = made_rate, f32\n"
                              "  N1=made_nun_lo,s32   # comment\n"
                              "N2 = made_nun_hi , s32\n"
                              "\n"
                              "C1 = made_cls_lo, s32\n"
                              "C2 = made_cls_hi, s32\n"
                              "T1 = made_trg_lo, s32\n"
                              "T2 = made_trg_hi, s32\n"
                              "L1 = made_lim_a, f32\n"
                              "L2 = made_lim_b, f32\n";

static char g_report[REPORT_MAX];

/** Runs the loader on text with the made-up map and memory; the report goes to g_report. */
static uint32_t load(KpadTuning* t, const char* text) {
    FILE* report = tmpfile();
    const uint32_t n = kpad_tuning_load(t, text, &g_map, read_mem, NULL, report);
    rewind(report);
    const size_t got = fread(g_report, 1, REPORT_MAX - 1u, report);
    g_report[got] = '\0';
    fclose(report);
    return n;
}

static uint32_t count_lines(const char* text) {
    uint32_t n = 0;
    for (const char* p = text; *p; p++)
        n += *p == '\n';
    return n;
}

/** Replaces the line of the layout that starts with prefix by line (or appends line when prefix is NULL). */
static void edit(char* out, size_t size, const char* prefix, const char* line) {
    out[0] = '\0';
    const char* p = g_valid;
    while (*p) {
        const char* eol = strchr(p, '\n');
        const size_t len = (size_t)(eol - p) + 1u;
        if (prefix && strncmp(p, prefix, strlen(prefix)) == 0)
            strncat(out, line, size - strlen(out) - 1u);
        else
            strncat(out, p, len < size - strlen(out) - 1u ? len : size - strlen(out) - 1u);
        p = eol + 1;
    }
    if (!prefix)
        strncat(out, line, size - strlen(out) - 1u);
}

static void test_valid(void) {
    KpadTuning t;
    const uint32_t n = load(&t, g_valid);
    check(n == 9u, "valid layout: 9 from the game's data");
    check(t.f1 == 0.3f && t.n1 == 7 && t.n2 == 40 && t.c1 == 21 && t.c2 == 500 && t.t1 == 11 && t.t2 == 99 &&
              t.l1 == 2.5f && t.l2 == 1.75f,
          "valid layout: the supplied values");
    check(strstr(g_report, "9 of 9 from the game's data") != NULL, "valid layout: summary 9 of 9");
    check(count_lines(g_report) == 1u, "valid layout: only the summary line");
    check(strstr(g_report, "0.3") == NULL && strstr(g_report, "500") == NULL, "report holds no value");
}

static void test_missing(void) {
    KpadTuning t;
    const uint32_t n = load(&t, NULL);
    KpadTuning g;
    kpad_tuning_generic(&g);
    check(n == 0u, "missing layout: 0 from the game's data");
    check(t.f1 == g.f1 && t.n1 == g.n1 && t.n2 == g.n2 && t.c1 == g.c1 && t.c2 == g.c2 && t.t1 == g.t1 &&
              t.t2 == g.t2 && isinf(t.l1) && isinf(t.l2),
          "missing layout: generic values");
    check(count_lines(g_report) == 10u, "missing layout: nine fallback lines and the summary");
    check(strstr(g_report, "0 of 9") != NULL, "missing layout: summary 0 of 9");
}

/** Loads the layout with one line replaced and checks which labels fall back and why. */
static void expect(const char* what, const char* prefix, const char* line, uint32_t mask, uint32_t reason_label,
                   uint32_t reason) {
    char text[2048];
    edit(text, sizeof(text), prefix, line);
    KpadTuning t;
    KpadTuning g;
    kpad_tuning_generic(&g);
    const uint32_t n = load(&t, text);
    char msg[256];
    uint32_t fell = 0;
    for (uint32_t i = 0; i < KPAD_TUNE_COUNT; i++)
        if (t.reason[i] != KPAD_TUNE_OK)
            fell |= 1u << i;
    snprintf(msg, sizeof(msg), "%s: labels that fall back", what);
    check(fell == mask, msg);
    snprintf(msg, sizeof(msg), "%s: reason", what);
    check(t.reason[reason_label] == reason, msg);
    snprintf(msg, sizeof(msg), "%s: summary below 9", what);
    check(n == 9u - (uint32_t)__builtin_popcount(mask) && n < 9u, msg);
    char want[128];
    snprintf(want, sizeof(want), "kpad tuning: %s uses the generic value: %s", kpad_tuning_label_name(reason_label),
             kpad_tuning_reason_text(reason));
    snprintf(msg, sizeof(msg), "%s: report line", what);
    check(strstr(g_report, want) != NULL, msg);
    for (uint32_t i = 0; i < KPAD_TUNE_COUNT; i++) {
        if (!(mask & (1u << i)) || i == reason_label)
            continue;
        snprintf(want, sizeof(want), "kpad tuning: %s uses the generic value: %s", kpad_tuning_label_name(i),
                 kpad_tuning_reason_text(KPAD_TUNE_PARTNER));
        snprintf(msg, sizeof(msg), "%s: partner report line", what);
        check(strstr(g_report, want) != NULL, msg);
    }
    if (mask & (1u << KPAD_TUNE_F1)) {
        snprintf(msg, sizeof(msg), "%s: F1 generic", what);
        check(t.f1 == g.f1, msg);
    }
    if (mask & (1u << KPAD_TUNE_N1)) {
        snprintf(msg, sizeof(msg), "%s: N pair generic", what);
        check(t.n1 == g.n1 && t.n2 == g.n2, msg);
    }
    if (mask & (1u << KPAD_TUNE_C2)) {
        snprintf(msg, sizeof(msg), "%s: C pair generic", what);
        check(t.c1 == g.c1 && t.c2 == g.c2, msg);
    }
    if (mask & (1u << KPAD_TUNE_L1)) {
        snprintf(msg, sizeof(msg), "%s: L1 generic", what);
        check(isinf(t.l1), msg);
    }
}

#define BIT(label) (1u << (label))
#define PAIR_N (BIT(KPAD_TUNE_N1) | BIT(KPAD_TUNE_N2))
#define PAIR_C (BIT(KPAD_TUNE_C1) | BIT(KPAD_TUNE_C2))
#define PAIR_T (BIT(KPAD_TUNE_T1) | BIT(KPAD_TUNE_T2))

static void test_fallbacks(void) {
    expect("line that does not parse", "C1 ", "C1 = made_cls_lo s32\n", PAIR_C, KPAD_TUNE_C1, KPAD_TUNE_BAD_LINE);
    expect("s32 for F1", "F1 ", "F1 = made_rate, s32\n", BIT(KPAD_TUNE_F1), KPAD_TUNE_F1, KPAD_TUNE_WRONG_TYPE);
    expect("f32 for N1", "  N1", "N1 = made_nun_lo, f32\n", PAIR_N, KPAD_TUNE_N1, KPAD_TUNE_WRONG_TYPE);
    expect("unknown type", "T2 ", "T2 = made_trg_hi, u16\n", PAIR_T, KPAD_TUNE_T2, KPAD_TUNE_UNKNOWN_TYPE);
    expect("name not in the map", "L2 ", "L2 = made_absent, f32\n", BIT(KPAD_TUNE_L2), KPAD_TUNE_L2,
           KPAD_TUNE_NOT_IN_MAP);
    expect("map row of size 8", "L1 ", "L1 = made_wide, f32\n", BIT(KPAD_TUNE_L1), KPAD_TUNE_L1, KPAD_TUNE_BAD_SIZE);
    expect("address outside guest memory", "F1 ", "F1 = made_far, f32\n", BIT(KPAD_TUNE_F1), KPAD_TUNE_F1,
           KPAD_TUNE_OUTSIDE);
    expect("f32 NaN", "L1 ", "L1 = made_nan, f32\n", BIT(KPAD_TUNE_L1), KPAD_TUNE_L1, KPAD_TUNE_BAD_VALUE);
    expect("F1 of 0", "F1 ", "F1 = made_zero, f32\n", BIT(KPAD_TUNE_F1), KPAD_TUNE_F1, KPAD_TUNE_BAD_VALUE);
    expect("L1 of -1", "L1 ", "L1 = made_neg, f32\n", BIT(KPAD_TUNE_L1), KPAD_TUNE_L1, KPAD_TUNE_BAD_VALUE);
    expect("upper bound equal to its dead zone", "C2 ", "C2 = made_equal, s32\n", PAIR_C, KPAD_TUNE_C2,
           KPAD_TUNE_BAD_VALUE);
    expect("no line for a label", "T1 ", "", PAIR_T, KPAD_TUNE_T1, KPAD_TUNE_NO_LINE);
    expect("F1 above 1", "F1 ", "F1 = made_lim_b, f32\n", BIT(KPAD_TUNE_F1), KPAD_TUNE_F1, KPAD_TUNE_BAD_VALUE);
}

static void test_line_rules(void) {
    char text[2048];
    KpadTuning t;
    edit(text, sizeof(text), NULL, "X9 = made_rate, f32\nF1 = made_lim_a, f32\n");
    uint32_t n = load(&t, text);
    check(n == 9u && t.f1 == 0.3f, "unknown label and a later line: the first line counts");
    check(strstr(g_report, "layout line 12: unknown label, ignored") != NULL, "unknown label reported");
    check(strstr(g_report, "layout line 13: a later line for F1, ignored") != NULL, "later line reported");

    edit(text, sizeof(text), "F1 ", "F1 = made_rate\n");
    strncat(text, "F1 = made_rate, f32\n", sizeof(text) - strlen(text) - 1u);
    n = load(&t, text);
    check(n == 8u && t.reason[KPAD_TUNE_F1] == KPAD_TUNE_BAD_LINE, "invalid first line, valid later line: fallback");
    check(strstr(g_report, "layout line 2 does not parse (label F1)") != NULL, "unparsable line reported by number");

    edit(text, sizeof(text), "N2 ", "   N2\n");
    n = load(&t, text);
    check(t.reason[KPAD_TUNE_N2] == KPAD_TUNE_BAD_LINE && t.reason[KPAD_TUNE_N1] == KPAD_TUNE_PARTNER && n == 7u,
          "label taken after leading spaces");
}

/** Writes text to a new temporary file and returns its path in path. */
static bool write_file(char* path, size_t size, const char* text) {
    snprintf(path, size, "%s", "/tmp/kpad_tuning_test_XXXXXX");
    const char* dir = getenv("TMPDIR");
    if (dir && *dir)
        snprintf(path, size, "%s/kpad_tuning_test_XXXXXX", dir);
    FILE* f = NULL;
    for (unsigned attempt = 0; attempt < 100u && !f; attempt++) {
        char* x = strstr(path, "XXXXXX");
        if (!x)
            return false;
        snprintf(x, 7, "%06u", (unsigned)(rand() % 1000000));
        f = fopen(path, "wx");
        if (!f)
            memcpy(x, "XXXXXX", 6);
    }
    if (!f)
        return false;
    fputs(text, f);
    fclose(f);
    return true;
}

static void test_files(void) {
    char layout[512];
    char generated[512];
    char verified[512];
    char rows[1024];
    snprintf(rows, sizeof(rows), "# made-up verified map\n%08x 4 made_rate\n%08x 4 made_nun_lo\n%08x 4 made_nun_hi\n",
             MEM_BASE + 0x00, MEM_BASE + 0x04, MEM_BASE + 0x08);
    char generated_rows[256];
    snprintf(generated_rows, sizeof(generated_rows), "%08x 4 made_cls_lo\n%08x 4 made_cls_hi\n%08x 8 made_hex\n",
             MEM_BASE + 0x0C, MEM_BASE + 0x10, MEM_BASE + 0x14);
    char hex_rows[256];
    snprintf(hex_rows, sizeof(hex_rows), "%08x 8 made_hex\n", MEM_BASE + 0x14);
    strncat(rows, hex_rows, sizeof(rows) - strlen(rows) - 1u);
    const char* text = "F1 = made_rate, f32\nN1 = made_nun_lo, s32\nN2 = made_nun_hi, s32\n"
                       "C1 = made_cls_lo, s32\nC2 = made_cls_hi, s32\nT1 = made_hex, s32\n";
    if (!write_file(layout, sizeof(layout), text) || !write_file(generated, sizeof(generated), generated_rows) ||
        !write_file(verified, sizeof(verified), rows)) {
        check(false, "temporary files");
        return;
    }
    KpadTuning t;
    const uint32_t n = kpad_tuning_load_files(&t, layout, verified, read_mem, NULL, NULL);
    check(n == 3u, "files: F1 and the N pair from the verified map");
    check(t.reason[KPAD_TUNE_C1] == KPAD_TUNE_NOT_IN_MAP && t.reason[KPAD_TUNE_C2] == KPAD_TUNE_NOT_IN_MAP,
          "files: names only in the generated map are not in the verified map");
    check(t.reason[KPAD_TUNE_T1] == KPAD_TUNE_BAD_SIZE, "files: a map row size of hexadecimal 8");
    const uint32_t m = kpad_tuning_load_files(&t, "/nonexistent/kpad.layout", verified, read_mem, NULL, NULL);
    check(m == 0u && t.reason[KPAD_TUNE_F1] == KPAD_TUNE_NO_FILE, "files: missing layout file");
    remove(layout);
    remove(generated);
    remove(verified);
}

static void test_changed(void) {
    KpadTuning t;
    load(&t, g_valid);
    FILE* report = tmpfile();
    check(kpad_tuning_changed(&t, read_mem, NULL, report) == 0u, "unchanged values");
    put32(MEM_BASE + 0x10, 600u);
    putf(MEM_BASE + 0x00, 0.4f);
    const uint32_t mask = kpad_tuning_changed(&t, read_mem, NULL, report);
    check(mask == (BIT(KPAD_TUNE_C2) | BIT(KPAD_TUNE_F1)), "changed values named");
    check(t.c2 == 500 && t.f1 == 0.3f, "the values in use stay as read");
    rewind(report);
    char text[1024];
    const size_t got = fread(text, 1, sizeof(text) - 1u, report);
    text[got] = '\0';
    fclose(report);
    check(strstr(text, "kpad tuning: C2 changed since it was read") != NULL &&
              strstr(text, "kpad tuning: F1 changed since it was read") != NULL,
          "changed labels reported");
    check(strstr(text, "600") == NULL && strstr(text, "0.4") == NULL, "change report holds no value");
    fill_memory();
}

int main(void) {
    fill_memory();
    build_map();
    test_valid();
    test_missing();
    test_fallbacks();
    test_line_rules();
    test_files();
    test_changed();
    free(g_map.entries);
    if (g_failures) {
        printf("%d failure(s)\n", g_failures);
        return 1;
    }
    printf("kpad tuning: all tests passed\n");
    return 0;
}
