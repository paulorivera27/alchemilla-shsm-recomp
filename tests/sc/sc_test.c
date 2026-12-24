// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "events.h"
#include "hooks.h"
#include "nand.h"
#include "sc.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FN_BASE 0x80100000u
#define CALLER 0x80180000u
#define CALLBACK_FN 0x80190000u
#define STACK 0x80300000u
#define STRINGS 0x80400000u
#define OUT 0x80710000u
#define OUT_GUARD 0x40u
#define UNMAPPED 0x7FFF0000u
#define FILE_SIZE 0x4000u
#define FOOTER 0x3FFCu
#define SLOTS 40u
#define GUARD 0xEEu
#define DINF_SIZE 0x461u
#define CDIF_SIZE 0x205u
#define TEXT_MAX (1u << 20)

#define FATAL (-128)

enum {
    F_INIT,
    F_CHECK,
    F_FLUSH,
    F_ASPECT,
    F_DH,
    F_LNG,
    F_SSV,
    F_SND,
    F_CB,
    F_IDL,
    F_SENS,
    F_MOT,
    F_BAR,
    F_SPKV,
    F_SET_MOT,
    F_SET_SPKV,
    F_GET_DINF,
    F_GET_CDIF,
    F_SET_DINF,
    F_SET_CDIF,
    F_AREA,
    F_REGION,
    F_C_FIRST,
    F_C_LAST = F_C_FIRST + 8,
    F_NAND_CREATE,
    F_COUNT
};

static const char* const g_names[F_COUNT] = {
    "SCInit",
    "SCCheckStatus",
    "SCFlushAsync",
    "SCGetAspectRatio",
    "SCGetDisplayOffsetH",
    "SCGetLanguage",
    "SCGetScreenSaverMode",
    "SCGetSoundMode",
    "SCGetCounterBias",
    "SCGetIdleMode",
    "SCGetBtDpdSensibility",
    "SCGetWpadMotorMode",
    "SCGetWpadSensorBarPosition",
    "SCGetWpadSpeakerVolume",
    "SCSetWpadMotorMode",
    "SCSetWpadSpeakerVolume",
    "SCGetBtDeviceInfoArray",
    "SCGetBtCmpDevInfoArray",
    "SCSetBtDeviceInfoArray",
    "SCSetBtCmpDevInfoArray",
    "SCGetProductArea",
    "SCGetProductGameRegion",
    "SCFindByteArrayItem",
    "SCFindU8Item",
    "SCFindS8Item",
    "SCFindU32Item",
    "SCReplaceByteArrayItem",
    "SCReplaceU8Item",
    "__SCFlushSyncCallback",
    "SCReloadConfFileAsync",
    "__SCF1",
    "NANDPrivateCreate",
};

typedef struct {
    u8 data[FILE_SIZE];
    u32 count;
    u32 position;
} Builder;

static CPUState g_cpu;
static SymMap g_map;
static char g_base[64];
static char g_log_path[128];
static char g_out_path[128];
static u32 g_string_next;
static u32 g_delivered;
static u32 g_delivered_fn;
static u32 g_delivered_arg;
static bool g_own_mem2;

/** Records each delivered callback instead of running guest code. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    g_delivered++;
    g_delivered_fn = fn;
    g_delivered_arg = argc > 0 ? args[0] : 0xFFFFFFFFu;
    return true;
}

static u8* ram(u32 address, u32 size) {
    return guest_range(&g_cpu, address, size);
}

/** Writes a string into the next guest scratch slot and returns its address. */
static u32 str(const char* text) {
    const u32 address = STRINGS + (g_string_next++ % 16u) * 0x100u;
    memcpy(ram(address, (u32)strlen(text) + 1u), text, strlen(text) + 1u);
    return address;
}

/** Calls the named function as guest code would; returns r3, or 0x7FFFFFFF when nothing replaced it. */
static u32 call(int id, u32 a0, u32 a1, u32 a2) {
    const u32 address = FN_BASE + (u32)id * 0x10u;
    g_cpu.lr = CALLER;
    g_cpu.pc = address;
    g_cpu.gpr[1] = STACK;
    g_cpu.gpr[3] = a0;
    g_cpu.gpr[4] = a1;
    g_cpu.gpr[5] = a2;
    if (!hooks_dispatch(&g_cpu, address) || g_cpu.pc != CALLER)
        return 0x7FFFFFFFu;
    return g_cpu.gpr[3];
}

static u32 get(int id) {
    return call(id, 0, 0, 0);
}

/** Runs the queued callbacks and returns how many ran. */
static u32 deliver(void) {
    g_delivered = 0;
    g_cpu.msr |= PPC_MSR_EE;
    g_cpu.gpr[1] = STACK;
    events_deliver(&g_cpu);
    return g_delivered;
}

/** Formats a host path under the test's base directory. */
static const char* host(const char* fmt, ...) {
    static char out[4][1024];
    static u32 next;
    char* p = out[next++ % 4u];
    const int n = snprintf(p, 1024, "%s/", g_base);
    va_list args;
    va_start(args, fmt);
    vsnprintf(p + n, 1024 - (size_t)n, fmt, args);
    va_end(args);
    return p;
}

static void put_bytes(const char* path, const u8* data, size_t length) {
    FILE* f = fopen(path, "wb");
    if (!f) {
        printf("cannot write %s\n", path);
        exit(2);
    }
    fwrite(data, 1, length, f);
    fclose(f);
}

/** Returns the size of the captured standard error so far, to search only what comes after. */
static long log_mark(void) {
    fflush(stderr);
    struct stat st;
    return stat(g_log_path, &st) == 0 ? (long)st.st_size : 0;
}

/** Returns the captured standard error after mark. */
static const char* log_text(long mark) {
    static char text[TEXT_MAX];
    fflush(stderr);
    FILE* f = fopen(g_log_path, "rb");
    if (!f)
        return "";
    fseek(f, mark, SEEK_SET);
    const size_t n = fread(text, 1, sizeof(text) - 1u, f);
    text[n] = 0;
    fclose(f);
    return text;
}

static bool logged_since(long mark, const char* needle) {
    return strstr(log_text(mark), needle) != NULL;
}

/** Counts the occurrences of needle in the captured standard error after mark. */
static u32 count_since(long mark, const char* needle) {
    u32 n = 0;
    for (const char* p = log_text(mark); (p = strstr(p, needle)) != NULL; p += strlen(needle))
        n++;
    return n;
}

/** Runs sc_report with standard output redirected and returns its text. */
static const char* report_text(void) {
    static char text[TEXT_MAX];
    fflush(stdout);
    const int saved = dup(1);
    const int fd = open(g_out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dup2(fd, 1);
    close(fd);
    sc_report();
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    FILE* f = fopen(g_out_path, "rb");
    const size_t n = f ? fread(text, 1, sizeof(text) - 1u, f) : 0;
    text[n] = 0;
    if (f)
        fclose(f);
    return text;
}

static void put16(u8* p, u32 value) {
    p[0] = (u8)(value >> 8);
    p[1] = (u8)value;
}

/** Starts a SYSCONF image with the magics and an empty item table. */
static void b_begin(Builder* b) {
    memset(b, 0, sizeof(*b));
    memcpy(b->data, "SCv0", 4);
    memcpy(b->data + FOOTER, "SCed", 4);
    b->position = 6u + 2u * SLOTS + 2u;
}

/** Appends an item with the type, name and value bytes given; for arrays the length field is added. */
static void b_item(Builder* b, u32 type, const char* name, const u8* value, u32 length) {
    u8* p = b->data + b->position;
    put16(b->data + 6u + 2u * b->count, b->position);
    b->count++;
    put16(b->data + 4, b->count);
    *p++ = (u8)((type << 5) | (strlen(name) - 1u));
    memcpy(p, name, strlen(name));
    p += strlen(name);
    if (type == 1u) {
        put16(p, length - 1u);
        p += 2;
    } else if (type == 2u) {
        *p++ = (u8)(length - 1u);
    }
    memcpy(p, value, length);
    b->position = (u32)(p - b->data) + length;
}

static void b_byte(Builder* b, const char* name, u32 value) {
    const u8 v = (u8)value;
    b_item(b, 3, name, &v, 1);
}

static void b_long(Builder* b, const char* name, u32 value) {
    const u8 v[4] = {(u8)(value >> 24), (u8)(value >> 16), (u8)(value >> 8), (u8)value};
    b_item(b, 5, name, v, 4);
}

static void b_pattern(Builder* b, u32 type, const char* name, u32 length, u32 seed) {
    u8 bytes[0x500];
    for (u32 i = 0; i < length; i++)
        bytes[i] = (u8)(i * seed + 3u);
    b_item(b, type, name, bytes, length);
}

/** An image with every known item stored with in-range values. */
static void full_file(Builder* b) {
    b_begin(b);
    b_byte(b, "IPL.AR", 0);
    b_byte(b, "IPL.DH", 0xF0);
    b_byte(b, "IPL.LNG", 5);
    b_byte(b, "IPL.SSV", 1);
    b_byte(b, "IPL.SND", 2);
    b_long(b, "IPL.CB", 0x12345678u);
    const u8 idle[2] = {1, 2};
    b_item(b, 2, "IPL.IDL", idle, 2);
    b_long(b, "BT.SENS", 5);
    b_byte(b, "BT.MOT", 0);
    b_byte(b, "BT.BAR", 1);
    b_byte(b, "BT.SPKV", 127);
    b_pattern(b, 1, "BT.DINF", DINF_SIZE, 7);
    b_pattern(b, 1, "BT.CDIF", CDIF_SIZE, 5);
}

static void make_map(SymMap* map, int skip) {
    map->capacity = F_COUNT;
    map->count = 0;
    map->entries = (SymMapEntry*)calloc(map->capacity, sizeof(SymMapEntry));
    for (int i = 0; i < F_COUNT; i++)
        if (i != skip)
            test_sym_add(map, FN_BASE + (u32)i * 0x10u, 0x10, g_names[i]);
}

/** Starts the library on a fresh NAND root holding the file given (none when data is NULL), with the map given. */
static void start_with(const char* name, const u8* data, size_t length, const SymMap* map, bool nand_hooks) {
    char root[1024];
    snprintf(root, sizeof(root), "%s", host("%s", name));
    mkdir(root, 0700);
    if (data) {
        mkdir(host("%s/shared2", name), 0700);
        mkdir(host("%s/shared2/sys", name), 0700);
        put_bytes(host("%s/shared2/sys/SYSCONF", name), data, length);
    }
    nand_shutdown();
    setenv("THAWMERE_NAND", root, 1);
    nand_setup("ZZZZ01", false);
    hooks_init(map);
    if (nand_hooks)
        nand_hooks_init(map);
    sc_hooks_init(map);
}

static void start(const char* name, const u8* data, size_t length) {
    start_with(name, data, length, &g_map, false);
}

static void start_builder(const char* name, const Builder* b) {
    start(name, b->data, FILE_SIZE);
}

/** Fills a guest buffer with the guard byte and returns its address. */
static u32 guard_buffer(u32 size) {
    memset(ram(OUT, size + OUT_GUARD), GUARD, size + OUT_GUARD);
    return OUT;
}

/** Returns true when the guest buffer holds the guard byte everywhere in [from, to). */
static bool guarded(u32 from, u32 to) {
    const u8* p = ram(OUT, to);
    for (u32 i = from; i < to; i++)
        if (p[i] != GUARD)
            return false;
    return true;
}

/** Returns true when the guest buffer's first size bytes equal the pattern of b_pattern with the seed. */
static bool pattern_equal(u32 size, u32 seed) {
    const u8* p = ram(OUT, size);
    for (u32 i = 0; i < size; i++)
        if (p[i] != (u8)(i * seed + 3u))
            return false;
    return true;
}

static void test_defaults(void) {
    start("t-absent", NULL, 0);
    check(get(F_ASPECT) == 1 && get(F_DH) == 0 && get(F_LNG) == 1 && get(F_SSV) == 0 && get(F_SND) == 1 &&
              get(F_CB) == 0 && get(F_SENS) == 2 && get(F_MOT) == 1 && get(F_BAR) == 0 && get(F_SPKV) == 89 &&
              get(F_AREA) == 1 && get(F_REGION) == 1,
          "S1a no file: every getter answers its default");
    check(sc_aspect_wide(), "S1b no file: the aspect is 16:9");
    const u32 buffer = guard_buffer(DINF_SIZE);
    check(call(F_IDL, buffer, 0, 0) == 0 && call(F_GET_DINF, buffer, 0, 0) == 0 &&
              call(F_GET_CDIF, buffer, 0, 0) == 0 && guarded(0, DINF_SIZE + OUT_GUARD),
          "S1c no file: the array and idle getters answer FALSE and write nothing");
    const char* text = report_text();
    check(strstr(text, "SYSCONF absent") != NULL && strstr(text, "aspect from default") != NULL,
          "S1d the report says absent and the aspect source");
    check(strstr(text, "SC defaults   : IPL.AR IPL.DH IPL.LNG IPL.SSV IPL.SND IPL.CB BT.SENS BT.MOT BT.BAR BT.SPKV "
                       "IPL.IDL BT.DINF BT.CDIF\n") != NULL,
          "S1e the report lists the SYSCONF names answered by default in first-use order");
    check(strstr(text, "SC rejected") == NULL && strstr(text, "SC unexpected") == NULL,
          "S1f the report has no rejected and no unexpected line");
}

static void test_values(void) {
    Builder b;
    full_file(&b);
    start_builder("t-full", &b);
    check(get(F_ASPECT) == 0 && !sc_aspect_wide(), "S2a IPL.AR 0 gives 4:3");
    check(get(F_DH) == 0xFFFFFFF0u, "S2b IPL.DH 0xF0 is read as signed: -16");
    check(get(F_LNG) == 5 && get(F_SSV) == 1 && get(F_SND) == 2 && get(F_CB) == 0x12345678u,
          "S2c language, screen saver, sound and counter bias come from the file");
    check(get(F_SENS) == 5 && get(F_MOT) == 0 && get(F_BAR) == 1 && get(F_SPKV) == 127,
          "S2d the Wii Remote settings come from the file, 5 and 127 being the top of their ranges");
    check(get(F_AREA) == 1 && get(F_REGION) == 1, "S2e product area and game region never come from the file");
    u32 buffer = guard_buffer(DINF_SIZE);
    check(call(F_GET_DINF, buffer, 0, 0) == 1 && pattern_equal(DINF_SIZE, 7) &&
              guarded(DINF_SIZE, DINF_SIZE + OUT_GUARD),
          "S2f the device array copies exactly its data bytes");
    buffer = guard_buffer(CDIF_SIZE);
    check(call(F_GET_CDIF, buffer, 0, 0) == 1 && pattern_equal(CDIF_SIZE, 5) &&
              guarded(CDIF_SIZE, CDIF_SIZE + OUT_GUARD),
          "S2g the companion array copies exactly its data bytes");
    buffer = guard_buffer(2);
    check(call(F_IDL, buffer, 0, 0) == 1 && ram(OUT, 2)[0] == 1 && ram(OUT, 2)[1] == 2 && guarded(2, 2 + OUT_GUARD),
          "S2h the idle mode writes its two bytes");
    check(strstr(report_text(), "SYSCONF loaded (13 items)") != NULL, "S2i the report counts the loaded items");
    check(strstr(report_text(), "SC defaults") == NULL, "S2j nothing was answered by default");

    b_begin(&b);
    b_byte(&b, "IPL.DH", 0x7F);
    start_builder("t-dh7f", &b);
    check(get(F_DH) == 0x7F, "S2k IPL.DH 0x7F stays 127");
    b_begin(&b);
    b_byte(&b, "IPL.DH", 0x80);
    start_builder("t-dh80", &b);
    check(get(F_DH) == 0xFFFFFF80u, "S2l IPL.DH 0x80 is -128");
    b_begin(&b);
    b_long(&b, "BT.SENS", 0);
    b_long(&b, "IPL.CB", 0xFFFFFFFFu);
    start_builder("t-sens0", &b);
    check(get(F_SENS) == 0 && get(F_CB) == 0xFFFFFFFFu, "S2m BT.SENS 0 is kept and IPL.CB takes any value");
    b_begin(&b);
    b_byte(&b, "IPL.LNG", 9);
    b_byte(&b, "IPL.AR", 1);
    start_builder("t-lng9", &b);
    check(get(F_LNG) == 9 && get(F_ASPECT) == 1, "S2n the last language is kept");
}

static void test_rejected(void) {
    Builder b;
    b_begin(&b);
    b_byte(&b, "IPL.AR", 2);
    b_byte(&b, "IPL.LNG", 10);
    b_byte(&b, "IPL.SSV", 2);
    b_byte(&b, "IPL.SND", 3);
    b_long(&b, "BT.SENS", 6);
    b_byte(&b, "BT.MOT", 2);
    b_byte(&b, "BT.BAR", 2);
    b_byte(&b, "BT.SPKV", 128);
    long mark = log_mark();
    start_builder("t-range", &b);
    check(get(F_ASPECT) == 1 && sc_aspect_wide() && get(F_LNG) == 1 && get(F_SSV) == 0 && get(F_SND) == 1 &&
              get(F_SENS) == 2 && get(F_MOT) == 1 && get(F_BAR) == 0 && get(F_SPKV) == 89,
          "S3a a value outside its set gives the default");
    get(F_LNG);
    get(F_SPKV);
    check(count_since(mark, "IPL.LNG: out of range") == 1 && logged_since(mark, "BT.SENS: out of range") &&
              logged_since(mark, "IPL.AR: out of range") && count_since(mark, "BT.SPKV: out of range") == 1,
          "S3b each item is reported once, with the reason");
    const char* text = report_text();
    check(strstr(text, "SC rejected   : IPL.AR (out of range) IPL.LNG (out of range)") != NULL &&
              strstr(text, "SC defaults") == NULL,
          "S3c the report lists the rejected items apart from the missing ones");

    b_begin(&b);
    b_item(&b, 4, "IPL.LNG", (const u8*)"\x00\x01", 2);
    b_byte(&b, "IPL.CB", 7);
    b_byte(&b, "BT.SENS", 3);
    b_long(&b, "IPL.SND", 2);
    b_byte(&b, "IPL.IDL", 1);
    b_byte(&b, "BT.DINF", 1);
    b_byte(&b, "BT.CDIF", 1);
    b_long(&b, "IPL.AR", 0);
    mark = log_mark();
    start_builder("t-type", &b);
    check(get(F_LNG) == 1 && get(F_CB) == 0 && get(F_SENS) == 2 && get(F_SND) == 1 && get(F_ASPECT) == 1 &&
              sc_aspect_wide(),
          "S4a an item of another type gives the default");
    const u32 buffer = guard_buffer(DINF_SIZE);
    check(call(F_IDL, buffer, 0, 0) == 0 && call(F_GET_DINF, buffer, 0, 0) == 0 &&
              call(F_GET_CDIF, buffer, 0, 0) == 0 && guarded(0, DINF_SIZE + OUT_GUARD),
          "S4b an array item of another type gives FALSE and writes nothing");
    get(F_LNG);
    check(count_since(mark, "IPL.LNG: wrong type") == 1 && logged_since(mark, "BT.DINF: wrong type"),
          "S4c a wrong type is reported once per item");

    b_begin(&b);
    const u8 three[3] = {1, 2, 3};
    b_item(&b, 2, "IPL.IDL", three, 3);
    b_pattern(&b, 1, "BT.DINF", DINF_SIZE - 1u, 7);
    b_pattern(&b, 1, "BT.CDIF", CDIF_SIZE + 1u, 5);
    mark = log_mark();
    start_builder("t-size", &b);
    const u32 big = guard_buffer(DINF_SIZE);
    check(call(F_IDL, big, 0, 0) == 0 && call(F_GET_DINF, big, 0, 0) == 0 && call(F_GET_CDIF, big, 0, 0) == 0 &&
              guarded(0, DINF_SIZE + OUT_GUARD),
          "S4d an array of another size gives FALSE and writes nothing");
    check(logged_since(mark, "IPL.IDL: wrong size") && logged_since(mark, "BT.DINF: wrong size") &&
              logged_since(mark, "BT.CDIF: wrong size"),
          "S4e a wrong size is reported");
    check(strstr(report_text(), "BT.CDIF (wrong size)") != NULL, "S4f the report names the wrong size");
}

static void test_aspect(void) {
    check(sc_aspect_wide(), "S5a before any start the aspect is 16:9");
    Builder wide;
    Builder narrow;
    b_begin(&wide);
    b_byte(&wide, "IPL.AR", 1);
    b_begin(&narrow);
    b_byte(&narrow, "IPL.AR", 0);

    setenv("THAWMERE_ASPECT", "4:3", 1);
    start_builder("t-a1", &wide);
    check(get(F_ASPECT) == 0 && !sc_aspect_wide(), "S5b THAWMERE_ASPECT 4:3 wins over a stored 16:9");
    setenv("THAWMERE_ASPECT", "16:9", 1);
    check(get(F_ASPECT) == 0, "S5c the choice is fixed at the start");
    check(strstr(report_text(), "aspect from THAWMERE_ASPECT") != NULL, "S5d the report names the setting");
    start_builder("t-a2", &narrow);
    check(get(F_ASPECT) == 1 && sc_aspect_wide(), "S5e THAWMERE_ASPECT 16:9 wins over a stored 4:3");
    unsetenv("THAWMERE_ASPECT");
    start_builder("t-a3", &narrow);
    check(get(F_ASPECT) == 0 && !sc_aspect_wide() && strstr(report_text(), "aspect from IPL.AR") != NULL,
          "S5f a stored 4:3 holds when the setting is unset");
    setenv("THAWMERE_ASPECT", "", 1);
    start_builder("t-a4", &narrow);
    check(get(F_ASPECT) == 0 && !sc_aspect_wide(), "S5g a stored 4:3 holds when the setting is empty");
    setenv("THAWMERE_ASPECT", "5:4", 1);
    const long mark = log_mark();
    start_builder("t-a5", &narrow);
    check(get(F_ASPECT) == 1 && sc_aspect_wide() && logged_since(mark, "THAWMERE_ASPECT \"5:4\" is not 16:9 or 4:3"),
          "S5h an invalid setting gives 16:9 and a report line, whatever is stored");
    unsetenv("THAWMERE_ASPECT");
    start("t-a6", NULL, 0);
    check(get(F_ASPECT) == 1 && sc_aspect_wide(), "S5i no file and no setting give 16:9");
}

/** Builds a file image with one fault and returns its report class by starting the library on it. */
static void expect_invalid(const char* name, const u8* data, size_t length, const char* reason) {
    char want[64];
    snprintf(want, sizeof(want), "SYSCONF invalid (%s)", reason);
    const long mark = log_mark();
    start(name, data, length);
    check(logged_since(mark, want), name);
    check(get(F_LNG) == 1 && get(F_SPKV) == 89, "S6 an invalid file leaves every answer at its default");
}

static void test_invalid(void) {
    Builder b;
    full_file(&b);
    expect_invalid("t-size-short", b.data, FILE_SIZE - 1u, "size");
    u8 longer[FILE_SIZE + 1u];
    memcpy(longer, b.data, FILE_SIZE);
    longer[FILE_SIZE] = 0;
    expect_invalid("t-size-long", longer, FILE_SIZE + 1u, "size");
    expect_invalid("t-size-empty", b.data, 0, "size");

    Builder m = b;
    m.data[0] = 'X';
    expect_invalid("t-magic-head", m.data, FILE_SIZE, "magic");
    m = b;
    m.data[FOOTER + 3] = 'X';
    expect_invalid("t-magic-foot", m.data, FILE_SIZE, "magic");

    m = b;
    put16(m.data + 4, 0x1FFBu);
    expect_invalid("t-table", m.data, FILE_SIZE, "table");
    m = b;
    put16(m.data + 4, 0xFFFFu);
    expect_invalid("t-table-max", m.data, FILE_SIZE, "table");
    m = b;
    put16(m.data + 6, 10);
    expect_invalid("t-offset-inside", m.data, FILE_SIZE, "item");
    m = b;
    put16(m.data + 6, 0);
    expect_invalid("t-offset-zero", m.data, FILE_SIZE, "item");

    b_begin(&m);
    m.position = FOOTER - 3u;
    b_long(&m, "A", 1);
    memcpy(m.data + FOOTER, "SCed", 4);
    expect_invalid("t-cross", m.data, FILE_SIZE, "item");
    b_begin(&m);
    m.position = FOOTER - 4u;
    b_byte(&m, "AB", 1);
    start("t-edge-ok", m.data, FILE_SIZE);
    check(strstr(report_text(), "SYSCONF loaded (1 items)") != NULL,
          "S6a an item whose last byte is just before the footer is valid");

    const u8 pad[1] = {0};
    b_begin(&m);
    b_item(&m, 0, "A", pad, 1);
    expect_invalid("t-type0", m.data, FILE_SIZE, "item");

    b_begin(&m);
    m.position = FOOTER - 10u;
    u8 two[2] = {1, 1};
    b_item(&m, 1, "AB", two, 2);
    put16(m.data + FOOTER - 10 + 3, 0x1000u);
    expect_invalid("t-big-over", m.data, FILE_SIZE, "item");
    b_begin(&m);
    m.position = FOOTER - 10u;
    b_item(&m, 2, "AB", two, 2);
    m.data[FOOTER - 10 + 3] = 0xFF;
    expect_invalid("t-small-over", m.data, FILE_SIZE, "item");

    b_begin(&m);
    b_item(&m, 3, "A", pad, 1);
    m.data[6 + 2 * SLOTS + 2] = 0x00;
    b_byte(&m, "IPL.LNG", 4);
    const long mark = log_mark();
    start("t-bad-first", m.data, FILE_SIZE);
    check(logged_since(mark, "SYSCONF invalid (item)") && get(F_LNG) == 1,
          "S6b a valid item after an invalid one does not count: the whole file is invalid");
}

static void test_duplicates(void) {
    Builder b;
    b_begin(&b);
    b_byte(&b, "IPL.LNG", 3);
    b_byte(&b, "IPL.LNG", 4);
    start_builder("t-dup1", &b);
    check(get(F_LNG) == 3, "S7a the first of two items with one name is used");
    b_begin(&b);
    b_long(&b, "IPL.LNG", 4);
    b_byte(&b, "IPL.LNG", 4);
    start_builder("t-dup2", &b);
    check(get(F_LNG) == 1, "S7b the first item counts even when its type is wrong");
}

static void test_unreadable(void) {
    Builder b;
    full_file(&b);
    char root[1024];
    snprintf(root, sizeof(root), "%s", host("t-dir"));
    mkdir(root, 0700);
    mkdir(host("t-dir/shared2"), 0700);
    mkdir(host("t-dir/shared2/sys"), 0700);
    mkdir(host("t-dir/shared2/sys/SYSCONF"), 0700);
    nand_shutdown();
    setenv("THAWMERE_NAND", root, 1);
    nand_setup("ZZZZ01", false);
    hooks_init(&g_map);
    long mark = log_mark();
    sc_hooks_init(&g_map);
    check(logged_since(mark, "SYSCONF unreadable (NAND result -1)") && get(F_LNG) == 1,
          "S8a a directory in place of the file is unreadable and every answer is a default");
    check(strstr(report_text(), "SYSCONF unreadable (NAND result -1)") != NULL, "S8b the report says unreadable");

    snprintf(root, sizeof(root), "%s", host("t-link"));
    mkdir(root, 0700);
    mkdir(host("t-link/shared2"), 0700);
    mkdir(host("t-link/shared2/sys"), 0700);
    put_bytes(host("t-link-target"), b.data, FILE_SIZE);
    if (symlink(host("t-link-target"), host("t-link/shared2/sys/SYSCONF")) != 0)
        exit(2);
    nand_shutdown();
    setenv("THAWMERE_NAND", root, 1);
    nand_setup("ZZZZ01", false);
    hooks_init(&g_map);
    mark = log_mark();
    sc_hooks_init(&g_map);
    check(logged_since(mark, "SYSCONF unreadable (NAND result -1)") && get(F_LNG) == 1,
          "S8c a symbolic link in place of the file is unreadable");

    nand_shutdown();
    setenv("THAWMERE_NAND", host("t-no-such-root"), 1);
    nand_setup("ZZZZ01", false);
    hooks_init(&g_map);
    mark = log_mark();
    sc_hooks_init(&g_map);
    check(logged_since(mark, "SYSCONF unreadable (NAND result -128)") && get(F_LNG) == 1,
          "S8d an invalid NAND root is unreadable and the run goes on");
}

static void test_guest_buffers(void) {
    Builder b;
    full_file(&b);
    start_builder("t-refuse", &b);
    check(ram(UNMAPPED, 4) == NULL, "S9a the test address is not guest memory");
    u32 buffer = guard_buffer(DINF_SIZE);
    const long mark = log_mark();
    check(call(F_GET_DINF, UNMAPPED, 0, 0) == 0 && call(F_GET_CDIF, UNMAPPED, 0, 0) == 0 &&
              call(F_IDL, UNMAPPED, 0, 0) == 0,
          "S9b a getter whose buffer is refused answers FALSE");
    check(logged_since(mark, "[sc] SCGetBtDeviceInfoArray: guest buffer 7fff0000"), "S9c the refusal is reported");
    check(call(F_SET_DINF, UNMAPPED, 0, 0) == 0 && call(F_SET_CDIF, UNMAPPED, 0, 0) == 0,
          "S9d a setter whose buffer is refused answers FALSE");
    check(call(F_GET_DINF, buffer, 0, 0) == 1 && pattern_equal(DINF_SIZE, 7),
          "S9e a refused setter leaves the stored value unchanged");
    buffer = (u32)0x80000000u + 0x01800000u - (DINF_SIZE - 1u);
    check(ram(buffer, DINF_SIZE) == NULL && call(F_GET_DINF, buffer, 0, 0) == 0,
          "S9f a buffer that runs past the end of memory is refused whole");
}

static void test_setters(void) {
    Builder b;
    full_file(&b);
    start_builder("t-set", &b);
    check(call(F_SET_MOT, 1, 0, 0) == 1 && get(F_MOT) == 1, "S10a the stored value wins over the file");
    check(call(F_SET_SPKV, 100, 0, 0) == 1 && get(F_SPKV) == 100, "S10b a stored speaker volume is read back");
    const long mark = log_mark();
    check(call(F_SET_SPKV, 200, 0, 0) == 1 && get(F_SPKV) == 89 && logged_since(mark, "BT.SPKV: out of range"),
          "S10c a stored value outside its range reads back as the default, with a report line");
    check(call(F_SET_MOT, 0x100, 0, 0) == 1 && get(F_MOT) == 0, "S10d the argument is a byte");

    u8* in = ram(OUT, DINF_SIZE);
    for (u32 i = 0; i < DINF_SIZE; i++)
        in[i] = (u8)(i * 11u + 1u);
    check(call(F_SET_DINF, OUT, 0, 0) == 1, "S10e the device array setter answers TRUE");
    const u32 buffer = guard_buffer(DINF_SIZE);
    check(call(F_GET_DINF, buffer, 0, 0) == 1 && ram(OUT, 1)[0] == 1 &&
              ram(OUT, DINF_SIZE)[DINF_SIZE - 1u] == (u8)((DINF_SIZE - 1u) * 11u + 1u) &&
              guarded(DINF_SIZE, DINF_SIZE + OUT_GUARD),
          "S10f the stored device array is what the getter returns");
    u8* companions = ram(OUT, CDIF_SIZE);
    for (u32 i = 0; i < CDIF_SIZE; i++)
        companions[i] = (u8)(i * 3u + 9u);
    check(call(F_SET_CDIF, OUT, 0, 0) == 1, "S10g the companion array setter answers TRUE");
    guard_buffer(CDIF_SIZE);
    check(call(F_GET_CDIF, OUT, 0, 0) == 1 && ram(OUT, 1)[0] == 9 &&
              ram(OUT, CDIF_SIZE)[CDIF_SIZE - 1u] == (u8)((CDIF_SIZE - 1u) * 3u + 9u),
          "S10h the stored companion array is what the getter returns");

    start("t-set2", NULL, 0);
    check(call(F_SET_SPKV, 7, 0, 0) == 1 && get(F_SPKV) == 7, "S10i a stored value is seen with no file");
    start("t-set3", NULL, 0);
    check(get(F_SPKV) == 89, "S10j the stored values last for one start only");

    u8 before[FILE_SIZE];
    memcpy(before, b.data, FILE_SIZE);
    start_builder("t-set4", &b);
    call(F_SET_MOT, 1, 0, 0);
    call(F_SET_DINF, OUT, 0, 0);
    call(F_FLUSH, 0, 0, 0);
    call(F_FLUSH, CALLBACK_FN, 0, 0);
    deliver();
    FILE* f = fopen(host("t-set4/shared2/sys/SYSCONF"), "rb");
    u8 after[FILE_SIZE + 1u];
    const size_t n = f ? fread(after, 1, sizeof(after), f) : 0;
    if (f)
        fclose(f);
    check(n == FILE_SIZE && memcmp(before, after, FILE_SIZE) == 0, "S10k setters and flush never write the file");
}

static void test_idle(void) {
    Builder b;
    b_begin(&b);
    const u8 idle[2] = {0, 2};
    b_item(&b, 2, "IPL.IDL", idle, 2);
    start_builder("t-idle", &b);
    guard_buffer(2);
    check(call(F_IDL, OUT, 0, 0) == 1 && ram(OUT, 2)[0] == 0 && ram(OUT, 2)[1] == 2 && guarded(2, 2 + OUT_GUARD),
          "S11a idle mode found: TRUE, mode then slot light");
    start("t-idle2", NULL, 0);
    guard_buffer(2);
    check(call(F_IDL, OUT, 0, 0) == 0 && guarded(0, 2 + OUT_GUARD),
          "S11b idle mode missing: FALSE, the struct untouched");
}

static void test_flush(void) {
    start("t-flush", NULL, 0);
    deliver();
    call(F_FLUSH, CALLBACK_FN, 0, 0);
    check(g_delivered == 0, "S12a the callback is not called inside the hook");
    check(deliver() == 1 && g_delivered_fn == CALLBACK_FN && g_delivered_arg == 0,
          "S12b the callback is posted once with result 0");
    check(deliver() == 0, "S12c nothing is posted twice");
    call(F_FLUSH, 0, 0, 0);
    check(deliver() == 0, "S12d a null callback posts nothing");
    const char* text = report_text();
    check(strstr(text, "SCFlushAsync 2") != NULL, "S12e both calls are counted");
}

static u32 nand_create(const char* path) {
    return call(F_NAND_CREATE, str(path), 0x30, 0);
}

static void test_init(void) {
    start_with("t-init", NULL, 0, &g_map, true);
    check(get(F_CHECK) == 0, "S13a SCCheckStatus is OK before SCInit");
    check(nand_create("a") == (u32)FATAL, "S13b a NAND call before SCInit gives FATAL_ERROR");
    check(get(F_INIT) == 0, "S13c SCInit returns 0");
    check(nand_create("a") == 0, "S13d a NAND call after SCInit works");
    const long mark = log_mark();
    check(get(F_INIT) == 0 && get(F_CHECK) == 0, "S13e a second SCInit returns 0 and the status stays OK");
    nand_report();
    char line[96];
    snprintf(line, sizeof(line), "  %-26s %s\n", "init (start-up)", "OK 1");
    check(logged_since(mark, line), "S13f the second SCInit initialises nothing again");
    check(strstr(report_text(), "SCInit 2") != NULL, "S13g both calls are counted");
}

static void test_group_c(void) {
    start("t-c", NULL, 0);
    const long mark = log_mark();
    memset(ram(OUT, 0x100), GUARD, 0x100);
    bool zero = true;
    for (int i = F_C_FIRST; i <= F_C_LAST; i++)
        zero = zero && call(i, OUT, 0x10, 3) == 0;
    check(zero, "S14a each id-based name answers FALSE");
    check(guarded(0, 0x100), "S14b they write no guest memory");
    check(count_since(mark, "unexpected call") == 9u && logged_since(mark, "SCReloadConfFileAsync: unexpected call"),
          "S14c each call is reported with its name");
    for (int i = 0; i < 20; i++)
        call(F_C_FIRST, 0, 0, 0);
    check(count_since(mark, "SCFindByteArrayItem: unexpected call") == 16u,
          "S14d at most sixteen lines are printed per name");
    const char* text = report_text();
    check(strstr(text, "SC unexpected : SCFindByteArrayItem 21,") != NULL && strstr(text, "__SCF1 1") != NULL,
          "S14e the report counts them, all calls");
}

static void test_log(void) {
    Builder b;
    b_begin(&b);
    b_pattern(&b, 1, "BT.DINF", DINF_SIZE, 7);
    memcpy(b.data + b.position - DINF_SIZE + 10, "SECRETNAME", 10);
    start_builder("t-log0", &b);
    long mark = log_mark();
    get(F_LNG);
    guard_buffer(DINF_SIZE);
    call(F_GET_DINF, OUT, 0, 0);
    check(!logged_since(mark, "SCGetLanguage"), "S15a without THAWMERE_SC_LOG a call prints no line");
    setenv("THAWMERE_SC_LOG", "1", 1);
    start_builder("t-log1", &b);
    mark = log_mark();
    get(F_LNG);
    call(F_SET_SPKV, 12, 0, 0);
    call(F_GET_DINF, OUT, 0, 0);
    call(F_SET_DINF, OUT, 0, 0);
    check(logged_since(mark, "[sc] SCGetLanguage() = 1") && logged_since(mark, "[sc] SCSetWpadSpeakerVolume(12) = 1"),
          "S15b THAWMERE_SC_LOG=1 prints one line per call with its arguments and answer");
    check(logged_since(mark, "[sc] SCGetBtDeviceInfoArray(size 1121) = 1") &&
              logged_since(mark, "[sc] SCSetBtDeviceInfoArray(size 1121) = 1"),
          "S15c the array calls log their size and result");
    check(!logged_since(mark, "SECRETNAME"), "S15d the array contents never reach the log");
    setenv("THAWMERE_SC_LOG", "yes", 1);
    mark = log_mark();
    start_builder("t-log2", &b);
    check(logged_since(mark, "THAWMERE_SC_LOG \"yes\" is not 0 or 1") && !logged_since(mark, "[sc] SCGetLanguage"),
          "S15e an invalid value is reported and logging stays off");
    get(F_LNG);
    check(!logged_since(mark, "[sc] SCGetLanguage"), "S15f logging stays off after an invalid value");
    unsetenv("THAWMERE_SC_LOG");
}

static void test_map(void) {
    SymMap partial;
    make_map(&partial, F_LNG);
    const long mark = log_mark();
    start_with("t-map", NULL, 0, &partial, false);
    check(logged_since(mark, "SCGetLanguage not in map") && get(F_LNG) == 0x7FFFFFFFu && get(F_SND) == 1,
          "S16a a name missing from the map is reported and the others still work");
    free(partial.entries);
}

static void test_report(void) {
    Builder b;
    b_begin(&b);
    b_byte(&b, "IPL.LNG", 4);
    start_builder("t-rep", &b);
    get(F_LNG);
    get(F_LNG);
    get(F_SND);
    get(F_DH);
    const char* text = report_text();
    check(strstr(text, "SC calls      : SCGetDisplayOffsetH 1, SCGetLanguage 2, SCGetSoundMode 1\n") != NULL,
          "S17a the report lists the calls per name and leaves out names never called");
    check(strstr(text, "SC defaults   : IPL.SND IPL.DH\n") != NULL, "S17b defaults are listed in first-use order");
    check(strstr(text, "SYSCONF loaded (1 items)") != NULL, "S17c the report counts the loaded items");
    check(strstr(text, g_base) == NULL && strstr(text, "/shared2") == NULL, "S17d the report holds no host path");
    const long mark = log_mark();
    start_builder("t-rep2", &b);
    get(F_SND);
    check(!logged_since(mark, g_base), "S17e no start-up or default line holds a host path");
}

static void test_exports(void) {
    Builder b;
    full_file(&b);
    start_builder("t-exp1", &b);
    check(sc_display_offset_h() == -16 && sc_screen_saver_mode() == 1,
          "S18a the exports give the stored display offset and screen saver mode");
    check(strstr(report_text(), "SC calls      : SCGetDisplayOffsetH 1, SCGetScreenSaverMode 1\n") != NULL,
          "S18b the exports count under the getters' names");
    check((s8)get(F_DH) == sc_display_offset_h() && get(F_SSV) == sc_screen_saver_mode(),
          "S18c the exports and the getters agree");
    check(strstr(report_text(), "SC calls      : SCGetDisplayOffsetH 3, SCGetScreenSaverMode 3\n") != NULL,
          "S18d the calls of both kinds add up");

    b_begin(&b);
    start_builder("t-exp2", &b);
    long mark = log_mark();
    const s8 offset = sc_display_offset_h();
    const u8 saver = sc_screen_saver_mode();
    check(offset == (s8)get(F_DH) && saver == get(F_SSV), "S18e missing items give the getters' defaults");
    check(logged_since(mark, "IPL.DH: missing; the default is answered") &&
              logged_since(mark, "IPL.SSV: missing; the default is answered"),
          "S18f a missing item is reported as the getters report it");
    check(strstr(report_text(), "SC defaults   : IPL.DH IPL.SSV\n") != NULL, "S18g the default lines list both names");

    b_begin(&b);
    b_byte(&b, "IPL.SSV", 7);
    b_byte(&b, "IPL.DH", 0x80);
    start_builder("t-exp3", &b);
    mark = log_mark();
    check(sc_screen_saver_mode() == get(F_SSV), "S18h a rejected screen saver value gives the getter's default");
    check(logged_since(mark, "IPL.SSV: out of range; the default is answered"),
          "S18i a rejected value is reported as the getter reports it");
    check(sc_display_offset_h() == -128, "S18j the display offset is a signed byte");
}

typedef struct {
    const char* variable;
    const char* label;
    const char* item;
    int fn;
    u32 fallback;
    u32 stored;
    const char* list;
    const char* bad[3];
    const char* words[11];
} Variable;

static const Variable g_variables[] = {
    {"THAWMERE_LANGUAGE",
     "language",
     "IPL.LNG",
     F_LNG,
     1,
     5,
     "japanese, english, german, french, spanish, italian, dutch, simplified-chinese, traditional-chinese, korean",
     {"klingon", "French", "french "},
     {"japanese", "english", "german", "french", "spanish", "italian", "dutch", "simplified-chinese",
      "traditional-chinese", "korean", NULL}},
    {"THAWMERE_SOUND",
     "sound",
     "IPL.SND",
     F_SND,
     1,
     2,
     "mono, stereo, surround",
     {"2", "Mono", "mono "},
     {"mono", "stereo", "surround", NULL}},
    {"THAWMERE_SCREENSAVER",
     "screen saver",
     "IPL.SSV",
     F_SSV,
     0,
     1,
     "off, on",
     {"1", "ON", "on "},
     {"off", "on", NULL}},
};

/** Returns true when text says that the variable's setting comes from source. */
static bool source_is(const char* text, const Variable* v, const char* source) {
    char want[96];
    snprintf(want, sizeof(want), "; %s from %s", v->label, source);
    const char* p = strstr(text, want);
    return p && (p[strlen(want)] == ';' || p[strlen(want)] == '\n');
}

/** Checks one variable: its words, its place before the stored item, empty and unknown values, and the notes. */
static void check_variable(const Variable* v, const Builder* stored) {
    char message[160];
#define CHECK_VARIABLE(condition, text)                                                                                \
    do {                                                                                                               \
        snprintf(message, sizeof(message), "%s: %s", v->variable, text);                                               \
        check(condition, message);                                                                                     \
    } while (0)

    for (u32 i = 0; v->words[i]; i++) {
        setenv(v->variable, v->words[i], 1);
        const long mark = log_mark();
        start("t-var-none", NULL, 0);
        CHECK_VARIABLE(get(v->fn) == i, "S19a each accepted value gives its answer without a file");
        CHECK_VARIABLE(!logged_since(mark, v->item) && !strstr(report_text(), v->item),
                       "S19b an item its variable answers is noted nowhere");
        CHECK_VARIABLE(!logged_since(mark, "is not one of"), "S19c an accepted value is not reported");
        CHECK_VARIABLE(source_is(log_text(mark), v, v->variable) && source_is(report_text(), v, v->variable),
                       "S19d the start line and the report name the variable");
        start_builder("t-var-file", stored);
        CHECK_VARIABLE(get(v->fn) == i, "S19e the variable wins over a valid stored item");
    }
    setenv(v->variable, v->words[0], 1);
    start_builder("t-var-file", stored);
    setenv(v->variable, v->words[1], 1);
    CHECK_VARIABLE(get(v->fn) == 0, "S19f the choice is fixed at the start");

    setenv(v->variable, "", 1);
    long mark = log_mark();
    start_builder("t-var-file", stored);
    CHECK_VARIABLE(get(v->fn) == v->stored && source_is(log_text(mark), v, v->item) &&
                       source_is(report_text(), v, v->item),
                   "S19g an empty value leaves the stored item, named as the source");
    start("t-var-none", NULL, 0);
    CHECK_VARIABLE(get(v->fn) == v->fallback && source_is(report_text(), v, "default"),
                   "S19h an empty value without a file gives the default, named as the source");
    CHECK_VARIABLE(!logged_since(mark, v->variable), "S19i an empty value is not reported");

    for (u32 i = 0; i < 3; i++) {
        char line[256];
        snprintf(line, sizeof(line), "[sc] %s \"%s\" is not one of %s; ignored\n", v->variable, v->bad[i], v->list);
        setenv(v->variable, v->bad[i], 1);
        mark = log_mark();
        start_builder("t-var-file", stored);
        CHECK_VARIABLE(get(v->fn) == v->stored && get(v->fn) == v->stored && source_is(report_text(), v, v->item),
                       "S19j a bad value leaves the stored item, named as the source");
        CHECK_VARIABLE(count_since(mark, line) == 1 && count_since(mark, v->variable) == 1,
                       "S19k a bad value is reported once with the accepted values");
        mark = log_mark();
        start("t-var-none", NULL, 0);
        CHECK_VARIABLE(get(v->fn) == v->fallback && source_is(report_text(), v, "default") &&
                           count_since(mark, line) == 1,
                       "S19l a bad value without a file is reported and gives the default");
        CHECK_VARIABLE(logged_since(mark, v->item) && strstr(report_text(), v->item),
                       "S19m the default answered after a bad value is noted");
    }
    unsetenv(v->variable);
    start("t-var-none", NULL, 0);
    CHECK_VARIABLE(get(v->fn) == v->fallback, "S19n an earlier start's choice is forgotten");
#undef CHECK_VARIABLE
}

static void test_variables(void) {
    Builder stored;
    full_file(&stored);
    for (u32 i = 0; i < sizeof(g_variables) / sizeof(g_variables[0]); i++)
        check_variable(&g_variables[i], &stored);

    setenv("THAWMERE_SCREENSAVER", "on", 1);
    start("t-var-none", NULL, 0);
    check(sc_screen_saver_mode() == 1 && get(F_SSV) == 1, "S20a the export gives the variable's screen saver mode");
    setenv("THAWMERE_SCREENSAVER", "off", 1);
    start_builder("t-var-file", &stored);
    check(sc_screen_saver_mode() == 0 && get(F_SSV) == 0, "S20b the export and the hook agree over a stored item");
    unsetenv("THAWMERE_SCREENSAVER");

    setenv("THAWMERE_LANGUAGE", "german", 1);
    setenv("THAWMERE_SOUND", "mono", 1);
    setenv("THAWMERE_SCREENSAVER", "on", 1);
    start("t-var-none", NULL, 0);
    check(get(F_LNG) == 2 && get(F_SND) == 0 && get(F_SSV) == 1 && get(F_ASPECT) == 1,
          "S20c the three variables together each choose their own setting");
    check(strstr(report_text(), "; aspect from default; language from THAWMERE_LANGUAGE; sound from THAWMERE_SOUND; "
                                "screen saver from THAWMERE_SCREENSAVER\n") != NULL,
          "S20d the report names the three sources next to the aspect's");
    unsetenv("THAWMERE_LANGUAGE");
    unsetenv("THAWMERE_SOUND");
    unsetenv("THAWMERE_SCREENSAVER");

    Builder rejected;
    b_begin(&rejected);
    b_byte(&rejected, "IPL.LNG", 10);
    b_long(&rejected, "IPL.SND", 2);
    b_byte(&rejected, "IPL.SSV", 2);
    start_builder("t-var-rejected", &rejected);
    check(strstr(report_text(), "; language from default; sound from default; screen saver from default\n") != NULL,
          "S20e a stored item that is rejected is not named as the source");

    setenv("THAWMERE_LANGUAGE", "german", 1);
    setenv("THAWMERE_SOUND", "mono", 1);
    setenv("THAWMERE_SCREENSAVER", "on", 1);
    const long mark = log_mark();
    start_builder("t-var-rejected", &rejected);
    check(get(F_LNG) == 2 && get(F_SND) == 0 && get(F_SSV) == 1, "S20f the variables win over rejected stored items");
    check(!logged_since(mark, "IPL.LNG") && !logged_since(mark, "IPL.SND") && !logged_since(mark, "IPL.SSV") &&
              strstr(report_text(), "SC rejected") == NULL,
          "S20g a rejected item its variable answers is noted nowhere");
    unsetenv("THAWMERE_LANGUAGE");
    unsetenv("THAWMERE_SOUND");
    unsetenv("THAWMERE_SCREENSAVER");
}

int main(void) {
    snprintf(g_base, sizeof(g_base), "/tmp/thawmere-sc-test-XXXXXX");
    if (!mkdtemp(g_base)) {
        perror("mkdtemp");
        return 2;
    }
    snprintf(g_log_path, sizeof(g_log_path), "%s/stderr.log", g_base);
    snprintf(g_out_path, sizeof(g_out_path), "%s/stdout.txt", g_base);
    fflush(stderr);
    const int saved_stderr = dup(2);
    const int log_fd = open(g_log_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (log_fd < 0 || dup2(log_fd, 2) < 0)
        return 2;
    close(log_fd);
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_fail_stream(stdout);

    if (!cpu_init(&g_cpu))
        return 2;
    if (!g_cpu.exram) {
        g_cpu.exram = (u8*)calloc(1, 0x04000000u);
        if (!g_cpu.exram)
            return 2;
        g_cpu.exram_size = 0x04000000u;
        g_own_mem2 = true;
    }
    events_set_runner(record_call);
    make_map(&g_map, -1);
    unsetenv("THAWMERE_ASPECT");
    unsetenv("THAWMERE_LANGUAGE");
    unsetenv("THAWMERE_SOUND");
    unsetenv("THAWMERE_SCREENSAVER");
    unsetenv("THAWMERE_SC_LOG");
    unsetenv("THAWMERE_NAND_LOG");
    unsetenv("XDG_DATA_HOME");
    setenv("HOME", g_base, 1);

    test_aspect();
    test_defaults();
    test_values();
    test_rejected();
    test_invalid();
    test_duplicates();
    test_unreadable();
    test_guest_buffers();
    test_setters();
    test_idle();
    test_flush();
    test_init();
    test_group_c();
    test_log();
    test_map();
    test_report();
    test_exports();
    test_variables();

    fflush(stderr);
    dup2(saved_stderr, 2);
    close(saved_stderr);
    if (test_failures())
        printf("stderr of the run: %s (kept)\n", g_log_path);
    nand_shutdown();
    free(g_map.entries);
    if (g_own_mem2) {
        free(g_cpu.exram);
        g_cpu.exram = NULL;
        g_cpu.exram_size = 0;
    }
    cpu_free(&g_cpu);
    if (!test_failures()) {
        char command[256];
        snprintf(command, sizeof(command), "rm -rf '%s'", g_base);
        if (system(command) != 0)
            printf("could not remove %s\n", g_base);
    }
    return test_finish("sc test: passed");
}
