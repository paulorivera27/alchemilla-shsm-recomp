// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "ai.h"
#include "audio.h"
#include "events.h"
#include "hooks.h"
#include "rvlax.h"
#include "rvlax_hooks.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"
#include "timers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ARRAY_BASE 0x80400000u
#define STRIDE 0x200u
#define OUT_BASE 0x80410000u
#define STACK 0x80480000u
#define CALLER 0x80100400u
#define START_TB 5000ull
#define PERIOD 182250ull
#define CALLS_MAX 64u

#define FN_AXINIT 0x80101000u
#define FN_AXQUIT 0x80101010u
#define FN_ACQUIRE 0x80101020u
#define FN_FREE 0x80101030u
#define FN_ISINIT 0x80101040u
#define FN_FRAME 0x80101050u
#define FN_PURE 0x80101060u
#define FN_HELPER 0x80101080u
#define FN_RANGE_LAST 0x80101100u
#define FN_RESUME 0x80101120u
#define FN_OUTSIDE 0x80102000u
#define FN_GET_ADDR 0x80102100u
#define FN_AI_REGISTER 0x80100200u
#define FN_AI_INIT 0x80100210u
#define FN_AI_START 0x80100220u
#define FN_AI_STOP 0x80100230u
#define FN_AI_AIINIT 0x80100240u
#define FN_AI_CHECK 0x80100250u
#define FN_AI_LENGTH 0x80100260u
#define FN_AI_LEFT 0x80100270u
#define FN_CALLBACK 0x80300000u

static u32 g_called[CALLS_MAX];
static u32 g_called_arg0[CALLS_MAX];
static u32 g_called_arg1[CALLS_MAX];
static u32 g_called_count;
static char g_layout_path[64];

static int by_address(const void* lhs, const void* rhs) {
    const u32 a = ((const SymMapEntry*)lhs)->address;
    const u32 b = ((const SymMapEntry*)rhs)->address;
    return a < b ? -1 : a > b;
}

/** Builds the made-up map, sorted by address; skip names the entry at that index (or -1 for none). */
static SymMap make_map(int skip) {
    SymMap map = {0};
    map.capacity = 32;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    const struct {
        u32 address;
        const char* name;
    } entries[] = {{FN_AXINIT, "AXInit"},
                   {FN_AXQUIT, "AXQuit"},
                   {FN_ACQUIRE, "AXAcquireVoice"},
                   {FN_FREE, "AXFreeVoice"},
                   {FN_ISINIT, "AXIsInit"},
                   {FN_FRAME, "__AXOutAiCallback"},
                   {FN_PURE, "AXSetVoiceState"},
                   {FN_HELPER, "AXHelper"},
                   {FN_RANGE_LAST, "AXLastFunction"},
                   {FN_OUTSIDE, "OutsideFunction"},
                   {FN_AI_REGISTER, "AIRegisterDMACallback"},
                   {FN_AI_INIT, "AIInitDMA"},
                   {FN_AI_START, "AIStartDMA"},
                   {FN_AI_STOP, "AIStopDMA"},
                   {FN_AI_AIINIT, "AIInit"},
                   {FN_RESUME, "__AXDSPResumeCallback"},
                   {FN_GET_ADDR, "AIGetDMAStartAddr"},
                   {FN_AI_CHECK, "AICheckInit"},
                   {FN_AI_LENGTH, "AIGetDMALength"},
                   {FN_AI_LEFT, "AIGetDMABytesLeft"}};
    for (int i = 0; i < (int)(sizeof(entries) / sizeof(entries[0])); i++)
        if (i != skip)
            test_sym_add(&map, entries[i].address, 0x10, entries[i].name);
    qsort(map.entries, map.count, sizeof(map.entries[0]), by_address);
    return map;
}

/** Writes the descriptor text to the temporary file and returns its path. */
static const char* write_layout(const char* verified, const char* range_first, const char* extra) {
    FILE* f = fopen(g_layout_path, "w");
    if (!f) {
        fprintf(stderr, "cannot write %s\n", g_layout_path);
        exit(2);
    }
    fprintf(f,
            "voice_array_base = 0x80400000\nvoice_stride = 0x200\nvoice_count = 8\nindex_word = 0x04\n"
            "context_word = 0x08\npriority_word = 0x24\ncallback_word = 0x2C\nflag_word = 0x30\nparam_area = 0x40\n"
            "param_variant = L3\nrange_first = %s\nrange_last = AXLastFunction\nverified_names = %s\n"
            "pure_names = AXSetVoiceState\n%s",
            range_first, verified, extra);
    fclose(f);
    return g_layout_path;
}

static const char* const FULL =
    "AXInit AXQuit AXAcquireVoice AXFreeVoice AXIsInit __AXOutAiCallback __AXDSPResumeCallback";

/** Runs a guest function as the runner would, dispatching it so that observers fire, and records it. */
static bool run_guest(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    if (g_called_count < CALLS_MAX) {
        g_called[g_called_count] = fn;
        g_called_arg0[g_called_count] = argc > 0 ? args[0] : 0;
        g_called_arg1[g_called_count] = argc > 1 ? args[1] : 0;
    }
    g_called_count++;
    for (u32 i = 0; i < argc && i < 4u; i++)
        cpu->gpr[3u + i] = args[i];
    cpu->lr = CALLER;
    hooks_dispatch(cpu, fn);
    return true;
}

/** Calls a hooked function as guest code would and returns whether a replacement handled it. */
static bool call(CPUState* cpu, u32 address, u32 a0, u32 a1, u32 a2) {
    cpu->lr = CALLER;
    cpu->pc = address;
    cpu->gpr[1] = STACK;
    cpu->gpr[3] = a0;
    cpu->gpr[4] = a1;
    cpu->gpr[5] = a2;
    return hooks_dispatch(cpu, address);
}

/** Returns the size of a file in bytes, or -1. */
static long wav_bytes(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fclose(f);
    return n;
}

static u32 count_calls(u32 fn) {
    u32 n = 0;
    for (u32 i = 0; i < g_called_count && i < CALLS_MAX; i++)
        n += g_called[i] == fn;
    return n;
}

/**
 * Moves the timebase to the next deadline and polls the timers with external interrupts on; returns how many frame
 * callbacks the period queued, after dropping them (the test calls the frame function itself).
 */
static u32 next_period(CPUState* cpu) {
    cpu->timebase = g_timers_due;
    cpu->msr |= PPC_MSR_EE;
    timers_poll(cpu);
    return events_cancel_owned(EVENTS_OWNER_AI);
}

/** Tries to start the library and the native AI library with the given map and layout; true when both came on. */
static bool start(CPUState* cpu, SymMap* map, const char* layout_path) {
    hooks_init(map);
    timers_hooks_init(map);
    return rvlax_hooks_init_at(cpu, map, layout_path, OUT_BASE) && ai_hooks_init(map);
}

#define FN_SETTER_BASE 0x80101200u
#define FN_SETTER_END 0x80101400u
#define SETTER_VOICE 0x80420000u
#define SETTER_SOURCE 0x80421000u
#define SETTER_OUT 0x80421800u
#define SETTER_SPAN 0x200u

static const char* const SETTERS[RVLAX_SETTER_COUNT] = {
    "AXSetVoiceState",    "AXSetVoiceType",      "AXSetVoiceSrcType",     "AXSetVoiceAddr",     "AXSetVoiceCurrentAddr",
    "AXSetVoiceAdpcm",    "AXSetVoiceAdpcmLoop", "AXSetVoiceSrc",         "AXSetVoiceSrcRatio", "AXSetVoiceLpf",
    "AXSetVoiceLpfCoefs", "AXSetVoiceBiquad",    "AXSetVoiceBiquadCoefs", "AXSetVoiceRmtOn",    "AXGetLpfCoefs"};

static u32 setter_fn(u32 setter) {
    return FN_SETTER_BASE + 0x10u * setter;
}

/** The made-up map with every setter at an address of its own inside the library range; skip leaves one out. */
static SymMap make_setter_map(int skip) {
    SymMap base = make_map(-1);
    SymMap map = {0};
    map.capacity = 64;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    for (u32 i = 0; i < base.count; i++)
        if (strcmp(base.entries[i].name, SETTERS[0]) != 0)
            test_sym_add(&map, base.entries[i].address, 0x10, base.entries[i].name);
    free(base.entries);
    for (u32 i = 0; i < RVLAX_SETTER_COUNT; i++)
        if ((int)i != skip)
            test_sym_add(&map, setter_fn(i), 0x10, SETTERS[i]);
    test_sym_add(&map, FN_SETTER_END, 0x10, "AXSetterRangeEnd");
    qsort(map.entries, map.count, sizeof(map.entries[0]), by_address);
    return map;
}

/** Appends the setter names to text, leaving out the one with index skip. */
static void append_setters(char* text, size_t size, int skip) {
    for (u32 i = 0; i < RVLAX_SETTER_COUNT; i++) {
        if ((int)i == skip)
            continue;
        const size_t used = strlen(text);
        snprintf(text + used, size - used, " %s", SETTERS[i]);
    }
}

/**
 * Writes the setter descriptor: all setters pure, masks 1 << index (made up), stop-pending word 0x34, the names of the
 * list native (when listed) and extra lines last. unverified leaves one setter out of the verified list.
 */
static const char* setter_layout(bool listed, int unverified, const char* extra) {
    char verified[1024];
    char names[1024] = "";
    char body[4096];
    snprintf(verified, sizeof(verified), "%s", FULL);
    append_setters(verified, sizeof(verified), unverified);
    append_setters(names, sizeof(names), -1);
    int used = snprintf(body, sizeof(body), "range_last = AXSetterRangeEnd\npure_names =%s\nstop_pending_word = 0x34\n",
                        names);
    for (u32 i = 0; i + 1u < RVLAX_SETTER_COUNT; i++)
        used += snprintf(body + used, sizeof(body) - (size_t)used, "setter_flag.%s = 0x%x\n", SETTERS[i], 1u << i);
    if (listed)
        used += snprintf(body + used, sizeof(body) - (size_t)used, "native_setters =%s\n", names);
    snprintf(body + used, sizeof(body) - (size_t)used, "%s", extra);
    return write_layout(verified, "AXInit", body);
}

/** Zeroes the test voice and output words and fills the source with halfwords 0x1100, 0x1101 and so on. */
static void setter_memory(CPUState* cpu) {
    for (u32 i = 0; i < SETTER_SPAN; i += 4u)
        mem_write32(cpu, SETTER_VOICE + i, 0);
    for (u32 i = 0; i < 32u; i++)
        mem_write16(cpu, SETTER_SOURCE + 2u * i, (u16)(0x1100u + i));
    mem_write32(cpu, SETTER_OUT, 0);
}

/** Calls setter with all six integer argument registers and the float register set. */
static bool call_setter(CPUState* cpu, u32 setter, const u32 args[6], double ratio) {
    cpu->lr = CALLER;
    cpu->pc = setter_fn(setter);
    cpu->gpr[1] = STACK;
    for (u32 i = 0; i < 6u; i++)
        cpu->gpr[3u + i] = args[i];
    cpu->fpr[1] = ratio;
    return hooks_dispatch(cpu, setter_fn(setter));
}

/** True when the voice holds exactly these halfwords at parameter offsets from first on, plus the flag word. */
static bool voice_holds(CPUState* cpu, u32 first, const u16* words, u32 count, u32 flag) {
    bool good = true;
    for (u32 i = 0; i < SETTER_SPAN; i += 2u) {
        u16 expected = 0;
        if (i == 0x30u)
            expected = (u16)(flag >> 16);
        else if (i == 0x32u)
            expected = (u16)flag;
        else if (i >= 0x40u + first && i < 0x40u + first + 2u * count)
            expected = words[(i - 0x40u - first) / 2u];
        good = good && mem_read16(cpu, SETTER_VOICE + i) == expected;
    }
    return good;
}

/**
 * Every replaced function, called as guest code would, with its arguments in the registers. The coefficients expected
 * at 333 Hz are computed from the helper's single-precision arithmetic.
 */
static void check_handlers(CPUState* cpu) {
    static const u16 source[20] = {0x1100, 0x1101, 0x1102, 0x1103, 0x1104, 0x1105, 0x1106, 0x1107, 0x1108, 0x1109,
                                   0x110A, 0x110B, 0x110C, 0x110D, 0x110E, 0x110F, 0x1110, 0x1111, 0x1112, 0x1113};
    static const u16 type[1] = {0x0009};
    static const u16 converter[2] = {0, 2};
    static const u16 current[2] = {0x1234, 0x5678};
    static const u16 ratio[2] = {0x0002, 0x8000};
    static const u16 lowpass[2] = {0x0AAA, 0x0BBB};
    static const u16 biquad[5] = {0x0101, 0x0202, 0x0303, 0x0404, 0x0505};
    static const u16 state[1] = {5};
    static const u16 remote[1] = {3};
    const struct {
        u32 setter;
        u32 args[6];
        u32 first;
        const u16* words;
        u32 count;
    } cases[] = {
        {RVLAX_SETTER_STATE, {SETTER_VOICE, 5, 0, 0, 0, 0}, 0x10, state, 1},
        {RVLAX_SETTER_TYPE, {SETTER_VOICE, 0x70009, 0, 0, 0, 0}, 0x12, type, 1},
        {RVLAX_SETTER_SRC_TYPE, {SETTER_VOICE, 4, 0, 0, 0, 0}, 0x08, converter, 2},
        {RVLAX_SETTER_ADDR, {SETTER_VOICE, SETTER_SOURCE, 0, 0, 0, 0}, 0x6E, source, 8},
        {RVLAX_SETTER_CURRENT_ADDR, {SETTER_VOICE, 0x12345678, 0, 0, 0, 0}, 0x7A, current, 2},
        {RVLAX_SETTER_ADPCM, {SETTER_VOICE, SETTER_SOURCE, 0, 0, 0, 0}, 0x7E, source, 20},
        {RVLAX_SETTER_ADPCM_LOOP, {SETTER_VOICE, SETTER_SOURCE, 0, 0, 0, 0}, 0xB4, source, 3},
        {RVLAX_SETTER_SRC, {SETTER_VOICE, SETTER_SOURCE, 0, 0, 0, 0}, 0xA6, source, 7},
        {RVLAX_SETTER_SRC_RATIO, {SETTER_VOICE, 0xDEAD, 0, 0, 0, 0}, 0xA6, ratio, 2},
        {RVLAX_SETTER_LPF, {SETTER_VOICE, SETTER_SOURCE, 0, 0, 0, 0}, 0xBA, source, 4},
        {RVLAX_SETTER_LPF_COEFS, {SETTER_VOICE, 0x10AAA, 0x20BBB, 0, 0, 0}, 0xBE, lowpass, 2},
        {RVLAX_SETTER_BIQUAD, {SETTER_VOICE, SETTER_SOURCE, 0, 0, 0, 0}, 0xC2, source, 10},
        {RVLAX_SETTER_BIQUAD_COEFS, {SETTER_VOICE, 0x70101, 0x0202, 0x0303, 0x0404, 0x90505}, 0xCC, biquad, 5},
        {RVLAX_SETTER_RMT_ON, {SETTER_VOICE, 0x10003, 0, 0, 0, 0}, 0xD6, remote, 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        setter_memory(cpu);
        const bool handled = call_setter(cpu, cases[i].setter, cases[i].args, 2.5);
        char what[96];
        snprintf(what, sizeof(what), "G44 %s is replaced and uses its arguments", SETTERS[cases[i].setter]);
        check(handled && cpu->pc == CALLER &&
                  voice_holds(cpu, cases[i].first, cases[i].words, cases[i].count, 1u << cases[i].setter),
              what);
    }
    setter_memory(cpu);
    const u32 stop[6] = {SETTER_VOICE, 0, 0, 0, 0, 0};
    mem_write16(cpu, SETTER_VOICE + 0x50u, 1);
    call_setter(cpu, RVLAX_SETTER_STATE, stop, 0);
    check(mem_read32(cpu, SETTER_VOICE + 0x34u) == 1u && mem_read16(cpu, SETTER_VOICE + 0x50u) == 0,
          "G45 a stop reaches the stop-pending word of the descriptor");

    setter_memory(cpu);
    const u32 wide_state[6] = {SETTER_VOICE, 0x00010000u, 0, 0, 0, 0};
    mem_write32(cpu, SETTER_VOICE + 0x34u, 0x0BADF00Du);
    call_setter(cpu, RVLAX_SETTER_STATE, wide_state, 0);
    check(mem_read32(cpu, SETTER_VOICE + 0x30u) == 1u << RVLAX_SETTER_STATE &&
              mem_read16(cpu, SETTER_VOICE + 0x50u) == 0 && mem_read32(cpu, SETTER_VOICE + 0x34u) == 0x0BADF00Du,
          "G45b the state setter gets the whole register: no skip, field 0 and no stop");

    setter_memory(cpu);
    static const u16 untouched[2] = {0x5A5A, 0xA5A5};
    const u32 wide_type[6] = {SETTER_VOICE, 0x00010002u, 0, 0, 0, 0};
    mem_write16(cpu, SETTER_VOICE + 0x48u, untouched[0]);
    mem_write16(cpu, SETTER_VOICE + 0x4Au, untouched[1]);
    call_setter(cpu, RVLAX_SETTER_SRC_TYPE, wide_type, 0);
    check(voice_holds(cpu, 0x08, untouched, 2, 1u << RVLAX_SETTER_SRC_TYPE),
          "G45c the converter type setter gets the whole register: the flag alone");

    setter_memory(cpu);
    const u32 narrow[6] = {SETTER_VOICE, 0, 0, 0, 0, 0};
    call_setter(cpu, RVLAX_SETTER_SRC_RATIO, narrow, 1.0 - 0x1p-40);
    check(mem_read32(cpu, SETTER_VOICE + 0xE6u) == 0x10000u,
          "G46 the float register is rounded to single precision before the conversion");

    setter_memory(cpu);
    const u32 lpf[6] = {0x1014D, SETTER_OUT, SETTER_OUT + 2u, 0, 0, 0};
    check(call_setter(cpu, RVLAX_SETTER_GET_LPF_COEFS, lpf, 0) && cpu->pc == CALLER &&
              mem_read16(cpu, SETTER_OUT) == 0x0819 && mem_read16(cpu, SETTER_OUT + 2u) == 0x77E6 &&
              voice_holds(cpu, 0, NULL, 0, 0),
          "G47 AXGetLpfCoefs is replaced, takes the low half of the frequency and touches no voice");
}

/** Runs the end-of-run report with one of its output streams sent to a file and returns that text. */
static const char* report_stream(int fd) {
    static char text[8192];
    fflush(NULL);
    const int saved = dup(fd);
    FILE* file = tmpfile();
    if (saved < 0 || !file)
        exit(2);
    dup2(fileno(file), fd);
    rvlax_hooks_report();
    fflush(NULL);
    dup2(saved, fd);
    close(saved);
    rewind(file);
    const size_t n = fread(text, 1, sizeof(text) - 1u, file);
    text[n] = '\0';
    fclose(file);
    return text;
}

/** Returns what the end-of-run report prints to stdout. */
static const char* report_text(void) {
    return report_stream(1);
}

/** Returns a mask of the setters the dispatcher treats as replaced when called on the test voice. */
static u32 replaced_mask(CPUState* cpu) {
    const u32 args[6] = {SETTER_VOICE, SETTER_SOURCE, SETTER_OUT, 0, 0, 0};
    u32 mask = 0;
    for (u32 i = 0; i < RVLAX_SETTER_COUNT; i++) {
        if (i == RVLAX_SETTER_GET_LPF_COEFS) {
            const u32 lpf[6] = {100, SETTER_OUT, SETTER_OUT + 2u, 0, 0, 0};
            mask |= (u32)call_setter(cpu, i, lpf, 0) << i;
        } else {
            mask |= (u32)call_setter(cpu, i, args, 1.0) << i;
        }
        hooks_drop_returns(0);
    }
    return mask;
}

static u32 g_other_calls;

/** A filter someone else registered: counts the call and lets the function run. */
static bool other_hook(CPUState* cpu) {
    (void)cpu;
    g_other_calls++;
    return false;
}

static void test_native_setters(CPUState* cpu) {
    const u32 all = (1u << RVLAX_SETTER_COUNT) - 1u;
    u64 calls = 0;
    u64 violations = 0;
    u64 calls_before = 0;
    SymMap map = make_setter_map(-1);

    setter_memory(cpu);
    check(start(cpu, &map, setter_layout(false, -1, "")), "G40 starts with setter masks and no native_setters key");
    rvlax_hooks_guard_counts(&calls_before, &violations);
    const u32 none = replaced_mask(cpu);
    rvlax_hooks_guard_counts(&calls, &violations);
    check(none == 0 && calls == calls_before + RVLAX_SETTER_COUNT && voice_holds(cpu, 0, NULL, 0, 0),
          "G40b without the key every function stays guarded game code");
    check(!strstr(report_text(), "rvlax setters"), "G40c and the report has no setter line");
    check(!strstr(report_text(), "rvlax depop"), "G40d without THAWMERE_RVLAX_DUMP the report has no state dump");
    setenv("THAWMERE_RVLAX_DUMP", "yes", 1);
    check(!strstr(report_text(), "rvlax depop"), "G40e an unknown THAWMERE_RVLAX_DUMP value dumps nothing");
    check(strstr(report_stream(2), "[rvlax] THAWMERE_RVLAX_DUMP=yes ignored (0 or 1)\n"), "G40g and is reported");
    setenv("THAWMERE_RVLAX_DUMP", "1", 1);
    check(strstr(report_text(), "rvlax depop   : main and aux"), "G40f THAWMERE_RVLAX_DUMP=1 appends the state dump");
    unsetenv("THAWMERE_RVLAX_DUMP");

    check(!start(cpu, &map, "no-such-layout-file"), "G41 a missing descriptor keeps the setters from starting");
    bool hooked = false;
    for (u32 i = 0; i < RVLAX_SETTER_COUNT; i++)
        hooked = hooked || hooks_has_handler(setter_fn(i));
    check(!hooked, "G41b and no setter is hooked");

    char pure_address[64];
    snprintf(pure_address, sizeof(pure_address), "pure_addresses = 0x%x\n", setter_fn(3));
    check(start(cpu, &map, setter_layout(true, -1, pure_address)),
          "G42 starts with every function native, a pure address on one of them included");
    rvlax_hooks_guard_counts(&calls_before, &violations);
    const u64 trips = rvlax_hooks_tripwire_count();
    check_handlers(cpu);
    rvlax_hooks_guard_counts(&calls, &violations);
    check(calls == calls_before && rvlax_hooks_tripwire_count() == trips,
          "G43 a replaced setter is neither guarded nor a tripwire report");
    check(strstr(report_text(), "rvlax setters : 15 functions native, 19 calls, 0 refused for an unreadable pointer\n"),
          "G48 the report counts the native calls");
    const u32 bad[6] = {0xCC001000u, 1, 0, 0, 0, 0};
    setter_memory(cpu);
    check(call_setter(cpu, RVLAX_SETTER_TYPE, bad, 0) && cpu->pc == CALLER, "G49 a bad voice pointer still returns");
    const u32 bad_source[6] = {SETTER_VOICE, 0xCC001000u, 0, 0, 0, 0};
    call_setter(cpu, RVLAX_SETTER_SRC, bad_source, 0);
    const u32 straddle[6] = {SETTER_VOICE, 0x80000000u + 0x01800000u - 2u, 0, 0, 0, 0};
    call_setter(cpu, RVLAX_SETTER_SRC, straddle, 0);
    check(voice_holds(cpu, 0, NULL, 0, 0), "G49b and an unreadable source stores nothing");
    check(strstr(report_text(), "rvlax setters : 15 functions native, 22 calls, 3 refused for an unreadable pointer\n"),
          "G49c refused calls are counted");

    char spoiled[256];
    snprintf(spoiled, sizeof(spoiled),
             "setter_flag.AXSetVoiceType = 0\nsetter_clear.AXSetVoiceAddr = 0x%x\nsetter_flag.AXSetVoiceSrc = junk\n"
             "native_setters = AXSetVoiceState AXSetVoiceType AXSetVoiceAddr AXSetVoiceSrc AXSetVoiceRmtOn NoSuch\n",
             1u << RVLAX_SETTER_ADDR);
    check(start(cpu, &map, setter_layout(true, -1, spoiled)), "G50 bad entries do not stop the start");
    rvlax_hooks_guard_counts(&calls_before, &violations);
    const u32 some = replaced_mask(cpu);
    rvlax_hooks_guard_counts(&calls, &violations);
    check(some == ((1u << RVLAX_SETTER_STATE) | (1u << RVLAX_SETTER_RMT_ON)),
          "G50b zero, overlapping and unreadable masks leave only those functions as game code");
    check(calls == calls_before + RVLAX_SETTER_COUNT - 2u, "G50c which run under the purity guard");
    check(strstr(report_text(), "rvlax setters : 2 functions native"), "G50d the report counts the replaced ones");

    check(start(cpu, &map, setter_layout(true, -1, "stop_pending_word = junk\n")) &&
              replaced_mask(cpu) == (all & ~(1u << RVLAX_SETTER_STATE)),
          "G51 without a stop-pending word only the state setter stays game code");

    check(!start(cpu, &map, setter_layout(true, RVLAX_SETTER_RMT_ON, "")),
          "G52 does not start when a function to be replaced is not listed as verified");
    check(!hooks_has_handler(setter_fn(0)) && !hooks_has_handler(FN_AXINIT), "G52b with nothing hooked");
    check(start(cpu, &map, setter_layout(true, RVLAX_SETTER_RMT_ON, "setter_flag.AXSetVoiceRmtOn = 0\n")) &&
              replaced_mask(cpu) == (all & ~(1u << RVLAX_SETTER_RMT_ON)),
          "G52c a function left as game code needs no verification");

    SymMap partial = make_setter_map(RVLAX_SETTER_ADPCM);
    check(start(cpu, &partial, setter_layout(true, RVLAX_SETTER_ADPCM, "")) &&
              replaced_mask(cpu) == (all & ~(1u << RVLAX_SETTER_ADPCM)),
          "G53 a name that is not in the map does not stop the others");
    check(start(cpu, &partial, setter_layout(true, -1, "")) &&
              replaced_mask(cpu) == (all & ~(1u << RVLAX_SETTER_ADPCM)),
          "G53b nor does a listed function that is verified and not in the map");
    check(strstr(report_text(), "rvlax setters : 14 functions native"), "G53c and the others are replaced");
    check(!start(cpu, &partial, setter_layout(false, -1, "")),
          "G53d does not start when a verified name that is not in native_setters is not in the map");
    free(partial.entries);

    SymMap shared = make_setter_map(-1);
    for (u32 i = 0; i < shared.count; i++) {
        if (strcmp(shared.entries[i].name, SETTERS[RVLAX_SETTER_LPF]) == 0)
            shared.entries[i].address = FN_AXQUIT;
        if (strcmp(shared.entries[i].name, SETTERS[RVLAX_SETTER_BIQUAD]) == 0)
            shared.entries[i].address = setter_fn(RVLAX_SETTER_TYPE);
    }
    qsort(shared.entries, shared.count, sizeof(shared.entries[0]), by_address);
    char shared_pure[64];
    snprintf(shared_pure, sizeof(shared_pure), "pure_addresses = 0x%x\n", FN_AXQUIT);
    check(start(cpu, &shared, setter_layout(true, -1, shared_pure)),
          "G55 a function at the address of a replaced one does not stop the start");
    check(strstr(report_text(), "rvlax setters : 13 functions native") && hooks_replaced(FN_AXQUIT) &&
              hooks_replaced(setter_fn(RVLAX_SETTER_TYPE)),
          "G55b it is not replaced and the other function keeps its replacement");
    free(shared.entries);

    check(start(cpu, &map, setter_layout(false, -1, "pure_names = AXInit AXSetVoiceType\n")) &&
              hooks_replaced(FN_AXINIT),
          "G56 a pure name of a replaced function does not stop the start and the replacement stays");
    rvlax_hooks_guard_counts(&calls_before, &violations);
    replaced_mask(cpu);
    rvlax_hooks_guard_counts(&calls, &violations);
    check(calls == calls_before + 1u, "G56b the other pure name is still guarded");

    char pure_replaced[96];
    snprintf(pure_replaced, sizeof(pure_replaced), "pure_names = AXSetVoiceType\npure_addresses = 0x%x 0x%x\n",
             FN_AXQUIT, setter_fn(RVLAX_SETTER_SRC));
    check(start(cpu, &map, setter_layout(false, -1, pure_replaced)) && hooks_replaced(FN_AXQUIT),
          "G57 a pure address of a replaced function does not stop the start and the replacement stays");
    rvlax_hooks_guard_counts(&calls_before, &violations);
    replaced_mask(cpu);
    rvlax_hooks_guard_counts(&calls, &violations);
    check(calls == calls_before + 2u, "G57b the other pure entries are still guarded");

    char repeated[160];
    snprintf(repeated, sizeof(repeated), "pure_names = AXSetVoiceType AXSetVoiceType\npure_addresses = 0x%x 0x%x\n",
             setter_fn(RVLAX_SETTER_TYPE), setter_fn(RVLAX_SETTER_TYPE));
    check(start(cpu, &map, setter_layout(false, -1, repeated)),
          "G58 a function listed as pure by name and by address does not stop the start");
    rvlax_hooks_guard_counts(&calls_before, &violations);
    replaced_mask(cpu);
    rvlax_hooks_guard_counts(&calls, &violations);
    check(calls == calls_before + 1u, "G58b and is guarded once");

    hooks_init(&map);
    hooks_filter_at(setter_fn(RVLAX_SETTER_TYPE), "someone else", other_hook);
    hooks_filter_at(setter_fn(RVLAX_SETTER_SRC), "someone else", other_hook);
    char taken[96];
    snprintf(taken, sizeof(taken), "pure_names = AXSetVoiceType\npure_addresses = 0x%x\n", setter_fn(RVLAX_SETTER_SRC));
    check(rvlax_hooks_init_at(cpu, &map, setter_layout(false, -1, taken), OUT_BASE),
          "G59 pure entries on addresses hooked before the library do not stop the start");
    rvlax_hooks_guard_counts(&calls_before, &violations);
    g_other_calls = 0;
    replaced_mask(cpu);
    rvlax_hooks_guard_counts(&calls, &violations);
    check(calls == calls_before && g_other_calls == 2u, "G59b the earlier hooks stay and no guard is added");

    hooks_init(&map);
    hooks_filter_at(setter_fn(RVLAX_SETTER_LPF), "someone else", NULL);
    check(!rvlax_hooks_init_at(cpu, &map, setter_layout(true, -1, ""), OUT_BASE),
          "G54 does not start when a function to be replaced already has a handler");
    free(map.entries);
}

#define STATE_AT_VERSION 16u
#define STATE_AT_VALUES 24u

/** Loads size bytes of a saved state and returns whether they were accepted. */
static bool state_loads(const uint8_t* data, size_t size) {
    StateIo io;
    state_io_load(&io, data, size);
    rvlax_hooks_state(&io);
    return state_ok(&io);
}

/** Saves the state into io and returns whether that worked. */
static bool state_saves(StateIo* io) {
    state_io_save(io);
    rvlax_hooks_state(io);
    return state_ok(io);
}

/** Returns whether the saved state is refused with value added to the byte at offset. */
static bool state_refused_with(StateIo* saved, size_t offset, uint8_t value) {
    saved->data[offset] = (uint8_t)(saved->data[offset] + value);
    const bool refused = !state_loads(saved->data, saved->size);
    saved->data[offset] = (uint8_t)(saved->data[offset] - value);
    return refused;
}

/** Checks that a truncated state and one of another version are refused. */
static void check_state_refusals(StateIo* saved) {
    check(!state_loads(saved->data, saved->size - 1u) && !state_loads(saved->data, STATE_AT_VALUES + 2u) &&
              !state_loads(saved->data, 0),
          "a truncated state is refused");
    check(state_refused_with(saved, STATE_AT_VERSION, 1), "a state of another version is refused");
}

/** Saves, changes and loads the state of the running library, whose voice 0 is owned. */
static void test_state(CPUState* cpu) {
    check(!rvlax_hooks_busy(), "G50 the library is idle between calls");
    call(cpu, FN_PURE, ARRAY_BASE, 0, 0);
    check(rvlax_hooks_busy(), "G51 a guarded call in progress is busy");
    cpu->pc = HOOKS_RETURN_TRAP;
    hooks_return(cpu);
    check(!rvlax_hooks_busy(), "G52 and no longer after its return");
    u64 calls = 0;
    u64 violations = 0;
    rvlax_hooks_guard_counts(&calls, &violations);
    StateIo saved;
    check(state_saves(&saved), "G53 a state is saved");
    call(cpu, FN_ACQUIRE, 5, 0, 0);
    check(cpu->gpr[3] == ARRAY_BASE + STRIDE, "G54 the run goes on: the second voice is taken");
    call(cpu, FN_PURE, ARRAY_BASE, 0, 0);
    cpu->pc = HOOKS_RETURN_TRAP;
    hooks_return(cpu);
    check(state_loads(saved.data, saved.size), "G55 the state is loaded");
    u64 calls_now = 0;
    rvlax_hooks_guard_counts(&calls_now, &violations);
    check(calls_now == calls, "G56 the counts are those of the saved moment");
    call(cpu, FN_ACQUIRE, 5, 0, 0);
    check(cpu->gpr[3] == ARRAY_BASE + STRIDE, "G57 the second voice is free again");
    check_state_refusals(&saved);
    check(state_refused_with(&saved, STATE_AT_VALUES, 32), "G58 a state with other output buffers is refused");
    check(state_loads(saved.data, saved.size), "G59 the unchanged state is still accepted");
    state_io_free(&saved);
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    snprintf(g_layout_path, sizeof(g_layout_path), "rvlax_glue_layout.%d.tmp", (int)getpid());
    events_set_runner(run_guest);
    cpu.gpr[1] = STACK;

    SymMap map = make_map(-1);
    check(start(&cpu, &map, write_layout(FULL, "AXInit", "")) && rvlax_active(), "G1 starts with no switch set");
    setenv("THAWMERE_RVLAX", "0", 1);
    check(start(&cpu, &map, write_layout(FULL, "AXInit", "")) && rvlax_active(),
          "G3 a leftover THAWMERE_RVLAX=0 does not keep it from starting");
    unsetenv("THAWMERE_RVLAX");

    check(!start(&cpu, &map, "no-such-layout-file"), "G4 a missing descriptor keeps it from starting");
    check(!call(&cpu, FN_AXINIT, 0, 0, 0) && !rvlax_active(), "G4b nothing is hooked when it cannot start");
    check(!start(&cpu, &map, write_layout(FULL, "AXInit", "voice_count = nope\n")),
          "G5 a bad descriptor keeps it from starting");
    check(!start(&cpu, &map,
                 write_layout("AXInit AXQuit AXAcquireVoice AXFreeVoice __AXOutAiCallback __AXDSPResumeCallback",
                              "AXInit", "")),
          "G6 does not start when a table name that is in the map is not listed as verified");
    check(!start(&cpu, &map,
                 write_layout("AXInit AXQuit AXAcquireVoice AXIsInit __AXOutAiCallback __AXDSPResumeCallback", "AXInit",
                              "")),
          "G6b does not start when the minimum set is not listed");
    check(
        !start(
            &cpu, &map,
            write_layout(
                "AXInit AXQuit AXAcquireVoice AXFreeVoice AXIsInit __AXOutAiCallback __AXDSPResumeCallback AXNotInMap",
                "AXInit", "")),
        "G7 does not start when a verified name is not in the map");
    check(!start(&cpu, &map, write_layout(FULL, "NoSuchName", "")),
          "G8 does not start when a range name is not in the map");
    check(!start(&cpu, &map, write_layout(FULL, "AXLastFunction", "range_last = AXInit\n")),
          "G9 does not start when the range names are in the wrong order");
    {
        SymMap no_free = make_map(3);
        check(!start(&cpu, &no_free,
                     write_layout("AXInit AXQuit AXAcquireVoice AXIsInit __AXOutAiCallback __AXDSPResumeCallback",
                                  "AXInit", "")),
              "G6c does not start when a function of the minimum set is not in the map");
        free(no_free.entries);
    }
    check(!call(&cpu, FN_AXINIT, 0, 0, 0), "G10 a refused start hooks nothing");
    for (int skipped = 10; skipped < 14; skipped++) {
        SymMap partial = make_map(skipped);
        check(!start(&cpu, &partial, write_layout(FULL, "AXInit", "")),
              "G11 does not start when an AI DMA function is not in the map");
        free(partial.entries);
    }
    {
        SymMap no_ai_init = make_map(14);
        hooks_init(&no_ai_init);
        check(!ai_hooks_init(&no_ai_init),
              "G13 the native AI library does not start when one of its names is not in the map");
        check(!call(&cpu, FN_AI_START, 0, 0, 0) && !call(&cpu, FN_AI_CHECK, 0, 0, 0),
              "G14 and it hooks none of its names");
        free(no_ai_init.entries);
    }
    {
        SymMap taken_ai = make_map(-1);
        hooks_init(&taken_ai);
        hooks_filter_at(FN_AI_LEFT, "someone else", NULL);
        check(!ai_hooks_init(&taken_ai) && !call(&cpu, FN_AI_START, 0, 0, 0),
              "G14a a name that already has a handler keeps the native AI library off, with nothing hooked");
        free(taken_ai.entries);
    }
    {
        SymMap taken = make_map(-1);
        hooks_init(&taken);
        hooks_filter_at(FN_AXINIT, "someone else", NULL);
        const bool on = rvlax_hooks_init_at(&cpu, &taken, write_layout(FULL, "AXInit", ""), OUT_BASE);
        check(!on, "G14b does not start when a name already has a handler");
        free(taken.entries);
    }

    {
        const u32 saved_size = cpu.ram_size;
        static const u32 short_sizes[] = {0u, 0x200u, 0xFFFu, 0x400000u, 0x400800u, 0x401000u - 1u};
        for (size_t i = 0; i < sizeof(short_sizes) / sizeof(short_sizes[0]); i++) {
            cpu.ram_size = short_sizes[i];
            SymMap cut = make_map(-1);
            hooks_init(&cut);
            const bool on = rvlax_hooks_init_at(&cpu, &cut, write_layout(FULL, "AXInit", ""), OUT_BASE);
            check(!on && !hooks_has_handler(FN_AXINIT),
                  "G14e does not start when the voice array does not lie wholly in one mapping of guest RAM");
            free(cut.entries);
        }
        cpu.ram_size = saved_size;
    }
    {
        static const u32 bad_bases[] = {0x90000000u,
                                        0x90410000u,
                                        0x10000000u,
                                        0x80000000u + 0x01800000u - 0x1000u,
                                        0x80000000u + 0x01800000u,
                                        0xFFFFFFE0u,
                                        0x00400000u,
                                        0x40400000u,
                                        0xD0000000u};
        for (size_t i = 0; i < sizeof(bad_bases) / sizeof(bad_bases[0]); i++) {
            SymMap placed = make_map(-1);
            hooks_init(&placed);
            const bool on = rvlax_hooks_init_at(&cpu, &placed, write_layout(FULL, "AXInit", ""), bad_bases[i]);
            check(!on && !rvlax_active() && !hooks_has_handler(FN_AXINIT),
                  "G14c off, with nothing hooked, when the output buffers are not wholly in MEM1");
            free(placed.entries);
        }
        const u32 limit = 0x80000000u + 0x01800000u - RVLAX_RESERVE_BYTES;
        SymMap placed = make_map(-1);
        hooks_init(&placed);
        check(rvlax_hooks_init_at(&cpu, &placed, write_layout(FULL, "AXInit", ""), limit & ~0x1Fu) && rvlax_active(),
              "G14d the last reservation that fits in MEM1 is accepted");
        free(placed.entries);
        SymMap uncached = make_map(-1);
        hooks_init(&uncached);
        check(rvlax_hooks_init_at(&cpu, &uncached, write_layout(FULL, "AXInit", ""),
                                  0xC0000000u + (limit & ~0x1Fu) - 0x80000000u) &&
                  rvlax_active(),
              "G14f the last reservation that fits in the uncached MEM1 window is accepted");
        free(uncached.entries);
    }

    hooks_init(&map);
    g_called_count = 0;
    check(start(&cpu, &map, write_layout(FULL, "AXInit", "")) && rvlax_active(), "G15 starts with a good descriptor");
    check(call(&cpu, FN_ISINIT, 0, 0, 0), "G16 a verified name in the map is hooked");
    check(!call(&cpu, FN_OUTSIDE, 0, 0, 0), "G17 a function outside the list is not hooked");

    char capture[64];
    snprintf(capture, sizeof(capture), "rvlax_glue_capture.%d.tmp.wav", (int)getpid());
    check(audio_sink_to_wav(".", capture), "G17b the capture opens inside the allowed directory");
    check(!audio_sink_to_wav(".", "/tmp/rvlax_glue_capture_outside.wav"), "G17c a capture outside it is refused");
    cpu.timebase = START_TB;
    check(call(&cpu, FN_AXINIT, 0, 0, 0) && cpu.pc == CALLER, "G18 AXInit is replaced and returns to its caller");
    check(g_called[0] == FN_AI_REGISTER && g_called_arg0[0] == FN_FRAME && count_calls(FN_AI_INIT) == 1 &&
              count_calls(FN_AI_START) == 1,
          "G19 init registers the frame function, arms one buffer and starts the DMA through the AI functions");
    check(g_called_arg0[1] == OUT_BASE && g_called_arg1[1] == 0x180u, "G20 the first buffer is the reserved block");
    check(g_timers_due == START_TB + PERIOD, "G21 the native AI library took the calls: a period lasts 3 ms");

    check(call(&cpu, FN_ACQUIRE, 5, FN_CALLBACK, 0x1234) && cpu.gpr[3] == ARRAY_BASE,
          "G22 AXAcquireVoice returns the first voice");
    check(mem_read32(&cpu, ARRAY_BASE + 0x24) == 5 && mem_read32(&cpu, ARRAY_BASE + 0x2C) == FN_CALLBACK &&
              mem_read32(&cpu, ARRAY_BASE + 0x08) == 0x1234,
          "G23 the arguments reach the voice structure in guest memory");
    check(call(&cpu, FN_FREE, ARRAY_BASE, 0, 0) && cpu.pc == CALLER, "G24 AXFreeVoice is replaced");
    check(call(&cpu, FN_ACQUIRE, 5, 0, 0) && cpu.gpr[3] == ARRAY_BASE, "G25 the freed voice is acquired again");

    g_called_count = 0;
    check(call(&cpu, FN_FRAME, 0, 0, 0) && cpu.pc == CALLER, "G26 the frame function is replaced");
    check(g_called_count == 1 && g_called[0] == FN_AI_INIT && g_called_arg0[0] == OUT_BASE + 0x180u &&
              g_called_arg1[0] == 0x180u,
          "G27 a frame arms the next buffer through AIInitDMA");

    check(call(&cpu, FN_RESUME, 0, 0, 0) && cpu.pc == CALLER && !events_pending(),
          "G27b the DSP resume callback is replaced and starts no period");
    check(next_period(&cpu) == 1u, "G27c a due period queues the registered frame function once");
    check(wav_bytes(capture) == 44 + 384, "G27d the buffer armed last (the frame's, not init's) reaches the sink once");
    next_period(&cpu);
    check(wav_bytes(capture) == 44 + 384, "G27e a period with no new buffer sends nothing");
    call(&cpu, FN_FRAME, 0, 0, 0);
    next_period(&cpu);
    check(wav_bytes(capture) == 44 + 2 * 384, "G27f the next frame's buffer is the next period's");

    call(&cpu, FN_FRAME, 0, 0, 0);
    check(call(&cpu, FN_GET_ADDR, 0, 0, 0) && cpu.gpr[3] == (OUT_BASE & 0x3FFFFFE0u),
          "G27g AIGetDMAStartAddr returns the physical address of the buffer armed last, not the one playing");
    next_period(&cpu);
    check(call(&cpu, FN_GET_ADDR, 0, 0, 0) && cpu.gpr[3] == (OUT_BASE & 0x3FFFFFE0u),
          "G27h and it stays after a period consumed that buffer");

    const u64 trips = rvlax_hooks_tripwire_count();
    u64 guard_calls = 0;
    u64 guard_violations = 0;
    rvlax_hooks_guard_counts(&guard_calls, &guard_violations);
    call(&cpu, FN_PURE, ARRAY_BASE + 2u * STRIDE, 0, 0);
    mem_write32(&cpu, ARRAY_BASE + 2u * STRIDE + 0x60, 0x11223344u);
    cpu.pc = HOOKS_RETURN_TRAP;
    check(hooks_return(&cpu) && cpu.pc == CALLER, "G28a a pure function runs under a guard that returns to the caller");
    u64 calls_now = 0;
    u64 violations_now = 0;
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    check(rvlax_hooks_tripwire_count() == trips, "G28 a function listed as pure is not a tripwire report");
    check(calls_now == guard_calls + 1u && violations_now == guard_violations,
          "G28b a write inside the voice passed in is no violation and the call is counted");
    call(&cpu, FN_PURE, ARRAY_BASE + 2u * STRIDE, 0, 0);
    mem_write32(&cpu, ARRAY_BASE + 3u * STRIDE + 0x60, 0x55667788u);
    cpu.pc = HOOKS_RETURN_TRAP;
    hooks_return(&cpu);
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    check(violations_now == guard_violations + 1u && rvlax_hooks_guard_last_function() == FN_PURE,
          "G28c a write into another voice is a violation, reported against the pure function");
    call(&cpu, FN_PURE, 0x1234, 0, 0);
    mem_write32(&cpu, ARRAY_BASE + 3u * STRIDE + 0x60, 0x99AABBCCu);
    cpu.pc = HOOKS_RETURN_TRAP;
    hooks_return(&cpu);
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    check(violations_now == guard_violations + 2u,
          "G28d with no voice passed in any write to the array is a violation");
    call(&cpu, FN_PURE, ARRAY_BASE + 2u * STRIDE, 0, 0);
    cpu.pc = HOOKS_RETURN_TRAP;
    hooks_return(&cpu);
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    check(violations_now == guard_violations + 2u, "G28e a pure call that writes nothing is clean");
    for (int leak = 0; leak < 5; leak++)
        call(&cpu, FN_PURE, ARRAY_BASE, 0, 0);
    hooks_drop_returns(0);
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    const u64 before_leak = violations_now;
    call(&cpu, FN_PURE, 0x1234, 0, 0);
    mem_write32(&cpu, ARRAY_BASE + 5u * STRIDE + 0x60, 0x0BADF00Du);
    cpu.pc = HOOKS_RETURN_TRAP;
    hooks_return(&cpu);
    rvlax_hooks_guard_counts(&calls_now, &violations_now);
    check(violations_now == before_leak + 1u,
          "G28f returns that were dropped do not leave the guard permanently skipping calls");
    {
        const u32 saved_size = cpu.ram_size;
        rvlax_hooks_guard_counts(&calls_now, &violations_now);
        const u64 violations_base = violations_now;
        u64 skipped = rvlax_hooks_guard_skipped();
        cpu.ram_size = 0x400800u;
        call(&cpu, FN_PURE, ARRAY_BASE, 0, 0);
        cpu.ram_size = saved_size;
        mem_write32(&cpu, ARRAY_BASE + 3u * STRIDE + 0x60, 0x13572468u);
        cpu.pc = HOOKS_RETURN_TRAP;
        hooks_return(&cpu);
        rvlax_hooks_guard_counts(&calls_now, &violations_now);
        check(violations_now == violations_base && rvlax_hooks_guard_skipped() == skipped + 1u,
              "G28g a voice array that is only partly mapped at entry is skipped without a copy");
        skipped = rvlax_hooks_guard_skipped();
        call(&cpu, FN_PURE, ARRAY_BASE, 0, 0);
        mem_write32(&cpu, ARRAY_BASE + 3u * STRIDE + 0x60, 0x24681357u);
        cpu.ram_size = 0x400800u;
        cpu.pc = HOOKS_RETURN_TRAP;
        hooks_return(&cpu);
        cpu.ram_size = saved_size;
        rvlax_hooks_guard_counts(&calls_now, &violations_now);
        check(violations_now == violations_base && cpu.pc == CALLER && rvlax_hooks_guard_skipped() == skipped + 1u,
              "G28h a voice array that is only partly mapped at return is skipped without a comparison");
        skipped = rvlax_hooks_guard_skipped();
        cpu.ram_size = STRIDE;
        call(&cpu, FN_PURE, ARRAY_BASE, 0, 0);
        cpu.ram_size = saved_size;
        check(rvlax_hooks_guard_skipped() == skipped + 1u,
              "G28j a RAM region smaller than the voice array is refused before the mapping lookup");
        call(&cpu, FN_PURE, 0x1234, 0, 0);
        mem_write32(&cpu, ARRAY_BASE + 5u * STRIDE + 0x60, 0x0A0B0C0Du);
        cpu.pc = HOOKS_RETURN_TRAP;
        hooks_return(&cpu);
        rvlax_hooks_guard_counts(&calls_now, &violations_now);
        check(violations_now == violations_base + 1u, "G28i the guard works again once the array is mapped");
    }
    call(&cpu, FN_AXINIT, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips, "G29 a replaced function is not a tripwire report");
    call(&cpu, FN_OUTSIDE, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips, "G30 a call outside the range is not a tripwire report");
    call(&cpu, FN_HELPER, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips + 1u, "G31 an unreplaced, unlisted call inside the range is reported");
    call(&cpu, FN_HELPER, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips + 2u, "G32 every such call is counted (each target is printed once)");
    call(&cpu, FN_RANGE_LAST, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips + 3u, "G33 the last function of the range is inside the range");
    call(&cpu, FN_RANGE_LAST + 0x10, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips + 3u, "G34 the first address after the last function is outside");
    hooks_mark_boundary();
    call(&cpu, FN_HELPER + 4u, 0, 0, 0);
    check(rvlax_hooks_tripwire_count() == trips + 3u, "G35 a resumption in the middle of a function is not a call");

    for (u32 j = 0; j < 96u; j++)
        mem_write16(&cpu, 0x80300000u + 2u * j, (u16)(100u * j));
    const u32 area = ARRAY_BASE + 0x40u;
    mem_write16(&cpu, area + 0x08u, 2);
    mem_write32(&cpu, area + 0x0Cu, 1);
    mem_write16(&cpu, area + 0x10u, 1);
    mem_write16(&cpu, area + 0x14u, 0x4000);
    mem_write16(&cpu, area + 0x6Au, 0x8000);
    mem_write16(&cpu, area + 0x70u, 0x000A);
    mem_write16(&cpu, area + 0x9Eu, 0x0800);
    mem_write32(&cpu, area + 0x76u, 0x180000u + 199u);
    mem_write32(&cpu, area + 0x7Au, 0x180000u);
    mem_write32(&cpu, ARRAY_BASE + 0x30u, 1);
    g_called_count = 0;
    call(&cpu, FN_FRAME, 0, 0, 0);
    const u32 sounded = g_called_count ? g_called_arg0[g_called_count - 1u] : 0;
    bool voiced = g_called_count == 1 && g_called[0] == FN_AI_INIT;
    for (u32 j = 0; j < 96u; j++)
        voiced =
            voiced && mem_read16(&cpu, sounded + 4u * j + 2u) == 50u * j && mem_read16(&cpu, sounded + 4u * j) == 0;
    check(voiced && mem_read32(&cpu, area + 0x7Au) == 0x180000u + 96u && mem_read32(&cpu, ARRAY_BASE + 0x30u) == 0,
          "G35b a frame through the hooks plays an owned voice from guest memory and writes its address back");
    call(&cpu, FN_FRAME, 0, 0, 0);
    test_state(&cpu);
    check(call(&cpu, FN_AXQUIT, 0, 0, 0), "G36 AXQuit is replaced");
    check(g_timers_due == TIMERS_NO_DEADLINE, "G37 quit stops the DMA through the AI function and the clock stops");
    check(call(&cpu, FN_ACQUIRE, 5, 0, 0) && cpu.gpr[3] == 0, "G38 acquire returns 0 after quit");

    call(&cpu, FN_RESUME, 0, 0, 0);
    cpu.timebase += 4u * PERIOD;
    timers_poll(&cpu);
    audio_sink_finish();
    check(wav_bytes(capture) == 44 + 3 * 384, "G39 after quit nothing more is sent, and the capture is closed");
    unlink(capture);
    free(map.entries);
    test_native_setters(&cpu);
    unlink(g_layout_path);
    cpu_free(&cpu);
    return test_finish("rvlax glue test: all checks passed");
}
