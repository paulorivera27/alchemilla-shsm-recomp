// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "rvlax.h"
#include "rvlax_dsp.h"
#include "rvlax_layout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define IMAGE_BASE 0x80000000u
#define IMAGE_SIZE 0x40000u
#define ARRAY_BASE 0x80010000u
#define STRIDE 0x200u
#define OUT_BASE 0x80020000u
#define SCRATCH 0x80024000u
#define FN_REGISTER 0x80200000u
#define FN_INIT_DMA 0x80200010u
#define FN_START 0x80200020u
#define FN_STOP 0x80200030u
#define FN_FRAME 0x80200040u
#define FN_AUX_A 0x80200050u
#define FN_AUX_B 0x80200060u
#define FN_AUX_C 0x80200070u
#define FN_FRAME_CB 0x80200080u
#define AUX_STEP 0x10u
#define PARAM 0x40u
#define CALLS_MAX 512u

#define P_TYPE 0x08u
#define P_SET 0x0Au
#define P_CONTROL 0x0Cu
#define P_RUNNING 0x10u
#define P_STREAM 0x12u
#define P_SLOT0 0x14u
#define P_LASTOUT 0x52u
#define P_ENV_LEVEL 0x6Au
#define P_ENV_STEP 0x6Cu
#define P_LOOP_FLAG 0x6Eu
#define P_FORMAT 0x70u
#define P_LOOP 0x72u
#define P_END 0x76u
#define P_CUR 0x7Au
#define P_COEF 0x7Eu
#define P_GAIN 0x9Eu
#define P_PRED 0xA0u
#define P_H1 0xA2u
#define P_H2 0xA4u
#define P_RATIO 0xA6u
#define P_FRAC 0xAAu
#define P_INPUTS 0xACu
#define P_LOOP_PRED 0xB4u
#define P_DELAY 0x44u
#define P_LP_ON 0xBAu
#define P_LP_HIST 0xBCu
#define P_LP_A0 0xBEu
#define P_LP_B0 0xC0u
#define P_BQ_ON 0xC2u
#define P_BQ_X1 0xC4u
#define P_BQ_X2 0xC6u
#define P_BQ_Y1 0xC8u
#define P_BQ_Y2 0xCAu
#define P_BQ_B0 0xCCu
#define P_BQ_B1 0xCEu
#define P_BQ_B2 0xD0u
#define P_BQ_A1 0xD2u
#define P_BQ_A2 0xD4u
#define P_REMOTE_ON 0xD6u
#define P_REMOTE_CONTROL 0xD8u
#define P_REMOTE_SLOTS 0xDAu
#define P_REMOTE_LASTOUT 0xFAu
#define P_REMOTE_FRAC 0x10Au
#define P_REMOTE_INPUTS 0x10Cu
#define P_REMOTE_FILTER 0x114u

static const char* const TD_TEXT = "# made-up layout\n"
                                   "voice_array_base = 0x80010000\n"
                                   "voice_stride = 0x200\n"
                                   "voice_count = 8\n"
                                   "index_word = 0x04\n"
                                   "context_word = 0x08\n"
                                   "priority_word = 0x24\n"
                                   "callback_word = 0x2C\n"
                                   "flag_word = 0x30\n"
                                   "param_area = 0x40\n"
                                   "param_variant = L3\n"
                                   "change_map = 0x1@0x10+2 0x2@0x14+48 0x4@0x6E+16 0x8@0x6A+4 0x10@0x3E+4\n";

typedef struct Call {
    uint32_t function;
    uint32_t args[4];
    uint32_t argc;
} Call;

static int g_failures;
static uint8_t g_image[IMAGE_SIZE];
static Call g_calls[CALLS_MAX];
static uint32_t g_call_count;
static uint32_t g_last_arm;
static bool g_use_block;
static uint32_t g_out_of_range;
static Rvlax g_rx;

typedef enum AuxAction {
    AUX_LEAVE,
    AUX_DOUBLE,
    AUX_NEGATE,
    AUX_UNREGISTER,
    AUX_QUIT,
    AUX_FAIL,
    AUX_REPLACE_FAIL,
    AUX_HUGE,
    AUX_TINY,
    AUX_REENTER,
} AuxAction;

static AuxAction g_aux_action[3];
static uint32_t g_aux_calls_seen[3];
static uint32_t g_aux_pointer[3][3];
static uint32_t g_aux_context[3];
static int32_t g_aux_first[3][3];
static int32_t g_aux_last[3][3];

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

static uint32_t at(uint32_t address, uint32_t size) {
    if (address < IMAGE_BASE || address - IMAGE_BASE > IMAGE_SIZE - size) {
        g_out_of_range++;
        return IMAGE_SIZE;
    }
    return address - IMAGE_BASE;
}

static uint16_t host_read16(void* user, uint32_t address) {
    (void)user;
    const uint32_t o = at(address, 2);
    return o == IMAGE_SIZE ? 0 : (uint16_t)((g_image[o] << 8) | g_image[o + 1]);
}

static uint32_t host_read32(void* user, uint32_t address) {
    return ((uint32_t)host_read16(user, address) << 16) | host_read16(user, address + 2u);
}

static void host_write16(void* user, uint32_t address, uint16_t value) {
    (void)user;
    const uint32_t o = at(address, 2);
    if (o == IMAGE_SIZE)
        return;
    g_image[o] = (uint8_t)(value >> 8);
    g_image[o + 1] = (uint8_t)value;
}

static void host_write32(void* user, uint32_t address, uint32_t value) {
    host_write16(user, address, (uint16_t)(value >> 16));
    host_write16(user, address + 2u, (uint16_t)value);
}

static bool host_block(void* user, uint32_t address, uint16_t* out, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        out[i] = host_read16(user, address + 2u * i);
    return true;
}

static void aux_double(uint32_t bus, const uint32_t* args) {
    g_aux_calls_seen[bus]++;
    g_aux_context[bus] = args[1];
    for (uint32_t channel = 0; channel < 3u; channel++) {
        const uint32_t pointer = host_read32(NULL, args[0] + 4u * channel);
        g_aux_pointer[bus][channel] = pointer;
        g_aux_first[bus][channel] = (int32_t)host_read32(NULL, pointer);
        g_aux_last[bus][channel] = (int32_t)host_read32(NULL, pointer + 4u * 95u);
        for (uint32_t j = 0; j < 96u; j++) {
            const int32_t value = (int32_t)host_read32(NULL, pointer + 4u * j);
            if (g_aux_action[bus] == AUX_DOUBLE)
                host_write32(NULL, pointer + 4u * j, (uint32_t)(2 * value));
            else if (g_aux_action[bus] == AUX_NEGATE)
                host_write32(NULL, pointer + 4u * j, (uint32_t)(-value));
            else if (g_aux_action[bus] == AUX_HUGE)
                host_write32(NULL, pointer + 4u * j, 0x7FFFFFFFu);
            else if (g_aux_action[bus] == AUX_TINY)
                host_write32(NULL, pointer + 4u * j, 0x80000000u);
        }
    }
}

static bool host_call(void* user, uint32_t function, const uint32_t* args, uint32_t argc, uint32_t* result) {
    (void)user;
    (void)result;
    Call call = {function, {0, 0, 0, 0}, argc};
    for (uint32_t i = 0; i < argc && i < 4u; i++)
        call.args[i] = args[i];
    if (g_call_count < CALLS_MAX)
        g_calls[g_call_count] = call;
    g_call_count++;
    if (function == FN_INIT_DMA)
        g_last_arm = args[0];
    if (function >= FN_AUX_A && function <= FN_AUX_C && (function - FN_AUX_A) % AUX_STEP == 0) {
        const uint32_t bus = (function - FN_AUX_A) / AUX_STEP;
        aux_double(bus, args);
        if (g_aux_action[bus] == AUX_UNREGISTER)
            rvlax_register_aux(&g_rx, bus, 0, 0);
        if (g_aux_action[bus] == AUX_QUIT)
            rvlax_quit(&g_rx);
        if (g_aux_action[bus] == AUX_REENTER)
            rvlax_frame(&g_rx);
        if (g_aux_action[bus] == AUX_FAIL)
            return false;
        if (g_aux_action[bus] == AUX_REPLACE_FAIL) {
            rvlax_register_aux(&g_rx, bus, FN_FRAME_CB, 9);
            return false;
        }
    }
    return true;
}

static uint32_t r32(uint32_t address) {
    return host_read32(NULL, address);
}

static uint16_t r16(uint32_t address) {
    return host_read16(NULL, address);
}

static void w16(uint32_t address, uint32_t value) {
    host_write16(NULL, address, (uint16_t)value);
}

static void w32(uint32_t address, uint32_t value) {
    host_write32(NULL, address, value);
}

static uint32_t voice(uint32_t k) {
    return ARRAY_BASE + k * STRIDE;
}

static uint32_t pa(uint32_t v, uint32_t offset) {
    return v + PARAM + offset;
}

static void set_flag(uint32_t v, uint32_t bits) {
    w32(v + 0x30, r32(v + 0x30) | bits);
}

static void fresh(void) {
    memset(g_image, 0, sizeof(g_image));
    g_call_count = 0;
    g_last_arm = 0;
    g_out_of_range = 0;
    memset(g_aux_action, 0, sizeof(g_aux_action));
    memset(g_aux_calls_seen, 0, sizeof(g_aux_calls_seen));
    memset(g_aux_pointer, 0, sizeof(g_aux_pointer));
    memset(g_aux_context, 0, sizeof(g_aux_context));
    memset(g_aux_first, 0, sizeof(g_aux_first));
    memset(g_aux_last, 0, sizeof(g_aux_last));
    RvlaxLayout layout;
    char error[160] = "";
    const bool ok = rvlax_layout_parse(TD_TEXT, &layout, error, sizeof(error));
    if (!ok)
        fprintf(stderr, "descriptor error: %s\n", error);
    check(ok, "the made-up descriptor parses");
    const RvlaxGuest guest = {
        NULL, host_call, host_write16, host_write32, host_read16, host_read32, g_use_block ? host_block : NULL, NULL};
    const RvlaxWiring wiring = {FN_REGISTER, FN_INIT_DMA, FN_START, FN_STOP, FN_FRAME, OUT_BASE};
    rvlax_attach(&g_rx, &guest, &layout, &wiring);
    rvlax_init(&g_rx);
}

static uint32_t start_voice(uint32_t priority) {
    const uint32_t v = rvlax_acquire(&g_rx, priority, 0, 0);
    check(v != 0, "a voice was acquired");
    return v;
}

static int32_t s16(uint16_t value) {
    return (int16_t)value;
}

static int32_t out_l(uint32_t j) {
    return s16(r16(g_last_arm + 4u * j + 2u));
}

static int32_t out_r(uint32_t j) {
    return s16(r16(g_last_arm + 4u * j));
}

static void frame(void) {
    rvlax_frame(&g_rx);
}

static void pcm16_word(uint32_t word_address, int32_t value) {
    w16(IMAGE_BASE + word_address * 2u, (uint32_t)value);
}

static void byte_at(uint32_t physical, uint32_t value) {
    g_image[physical] = (uint8_t)value;
}

/** Writes the parameter-area defaults of the specification's preamble and the common PCM16 data fields. */
static void defaults(uint32_t v) {
    w16(pa(v, P_TYPE), 2);
    w32(pa(v, P_CONTROL), 1);
    w16(pa(v, P_RUNNING), 1);
    w16(pa(v, P_ENV_LEVEL), 0x8000);
    w16(pa(v, P_FORMAT), 0x000A);
    w16(pa(v, P_GAIN), 0x0800);
    w16(pa(v, P_SLOT0), 0x8000);
}

static void set_addresses(uint32_t v, uint32_t current, uint32_t end, uint32_t loop) {
    w32(pa(v, P_CUR), current);
    w32(pa(v, P_END), end);
    w32(pa(v, P_LOOP), loop);
}

static void ramp_data(uint32_t first_word, uint32_t count, int32_t scale) {
    for (uint32_t j = 0; j < count; j++)
        pcm16_word(first_word + j, scale * (int32_t)j);
}

static void const_data(uint32_t first_word, uint32_t count, int32_t value) {
    for (uint32_t j = 0; j < count; j++)
        pcm16_word(first_word + j, value);
}

static uint32_t dev16(uint32_t index, uint32_t offset) {
    return rvlax_device_get16(rvlax_device(&g_rx, index), offset);
}

static uint32_t dev32(uint32_t index, uint32_t offset) {
    return rvlax_device_get32(rvlax_device(&g_rx, index), offset);
}

/** Sets up V8: a PCM16 ramp 100 j, end 0x100 + 199, main L level 0x4000. */
static uint32_t setup_v8(void) {
    const uint32_t v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    w16(pa(v, P_SLOT0), 0x4000);
    set_flag(v, 1);
    return v;
}

static void test_v8_hv8(void) {
    fresh();
    const uint32_t v = setup_v8();
    uint8_t before[STRIDE];
    memcpy(before, &g_image[v - IMAGE_BASE], STRIDE);
    uint16_t expected[RVLAX_DEVICE_WORDS];
    for (uint32_t i = 0; i < RVLAX_DEVICE_WORDS; i++)
        expected[i] = r16(v + PARAM + 2u * i);
    frame();
    bool l_ok = true;
    for (uint32_t j = 0; j < 96; j++)
        l_ok = l_ok && out_l(j) == (int32_t)(50 * j) && out_r(j) == 0;
    check(l_ok, "V8a L j = 50 j and R is silent");
    check(g_rx.counters.output_peak == 4750 && g_rx.counters.sounding_frames == 1,
          "V8h the output peak and sounding frames are counted");
    check(dev32(0, P_CUR) == 0x160, "V8b device current address");
    check(s16(dev16(0, P_LASTOUT)) == 4750, "V8c last output main L");
    check(s16(dev16(0, P_INPUTS)) == 9200 && s16(dev16(0, P_INPUTS + 2)) == 9300 &&
              s16(dev16(0, P_INPUTS + 4)) == 9400 && s16(dev16(0, P_INPUTS + 6)) == 9500,
          "V8d last input samples");
    check(s16(dev16(0, P_H1)) == 9500 && s16(dev16(0, P_H2)) == 9400 && dev16(0, P_RUNNING) == 1,
          "V8e histories and running");
    expected[P_CUR / 2] = 0;
    expected[P_CUR / 2 + 1] = 0x160;
    expected[P_LASTOUT / 2] = 4750;
    for (uint32_t i = 0; i < 4; i++)
        expected[P_INPUTS / 2 + i] = (uint16_t)(9200 + 100 * i);
    expected[P_H1 / 2] = 9500;
    expected[P_H2 / 2] = 9400;
    bool same = true;
    for (uint32_t i = 0; i < RVLAX_DEVICE_WORDS; i++)
        same = same && rvlax_device(&g_rx, 0)->w[i] == expected[i];
    check(same, "V8f every other field of the device record is unchanged");
    check(r32(pa(v, P_CUR)) == 0x160 && r16(pa(v, P_RUNNING)) == 1 && r32(v + 0x30) == 0, "HV8a guest words");
    uint8_t after[STRIDE];
    memcpy(after, &g_image[v - IMAGE_BASE], STRIDE);
    uint32_t differing = 0;
    for (uint32_t i = 0; i < STRIDE; i++)
        if (before[i] != after[i] && !(i >= PARAM + P_CUR && i < PARAM + P_CUR + 4u) && !(i >= 0x30 && i < 0x34))
            differing++;
    check(differing == 0, "HV8b no other byte of the voice structure changed");
    check(g_out_of_range == 0, "V8g no access outside the image");

    frame();
    bool cont = true;
    for (uint32_t j = 0; j < 96; j++)
        cont = cont && out_l(j) == (int32_t)(50 * (96 + j));
    check(cont, "HV9 a second frame with no client write continues");
}

static void test_hv8_block_path(void) {
    g_use_block = true;
    fresh();
    setup_v8();
    frame();
    bool l_ok = true;
    for (uint32_t j = 0; j < 96; j++)
        l_ok = l_ok && out_l(j) == (int32_t)(50 * j);
    check(l_ok, "HV8c the block reader gives the same frame");
    g_use_block = false;
}

/** Returns true when each bit of unmapped was seen in one voice-frame, each of taken in one take-all, none else. */
static bool unmapped_tally(uint32_t unmapped, uint32_t taken) {
    bool ok = true;
    for (uint32_t bit = 0; bit < RVLAX_FLAG_BITS; bit++)
        ok = ok && g_rx.counters.unmapped_bit_voice_frames[bit] == ((unmapped >> bit) & 1u) &&
             g_rx.counters.take_all_bit_events[bit] == ((taken >> bit) & 1u);
    return ok;
}

/** Runs rvlax_report or rvlax_dump with stdout sent to a temporary file and returns its text. */
static const char* printed_text(void (*print)(const Rvlax*)) {
    static char text[65536];
    fflush(stdout);
    const int saved = dup(1);
    FILE* file = tmpfile();
    if (saved < 0 || !file) {
        fprintf(stderr, "FAIL: no temporary file for the printed text\n");
        exit(2);
    }
    dup2(fileno(file), 1);
    print(&g_rx);
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    rewind(file);
    const size_t n = fread(text, 1, sizeof(text) - 1u, file);
    text[n] = '\0';
    fclose(file);
    return text;
}

/** Returns the text of rvlax_report. */
static const char* report_text(void) {
    return printed_text(rvlax_report);
}

static void test_hv10_to_hv12(void) {
    fresh();
    uint32_t v = setup_v8();
    frame();
    w32(pa(v, P_CUR), 0x100);
    set_flag(v, 4);
    frame();
    bool restart = true;
    for (uint32_t j = 0; j < 96; j++)
        restart = restart && out_l(j) == (int32_t)(50 * j);
    check(restart, "HV10 a client restart with a mapped bit plays from the new address");

    fresh();
    v = setup_v8();
    frame();
    w16(pa(v, P_SLOT0), 0x2000);
    frame();
    bool changed = true;
    for (uint32_t j = 0; j < 96; j++)
        changed = changed && out_l(j) == (int32_t)(25 * (96 + j));
    check(changed, "HV11 a client change with no bit is seen through the byte difference");

    fresh();
    v = setup_v8();
    frame();
    set_flag(v, 0x100);
    frame();
    bool kept = true;
    for (uint32_t j = 0; j < 96; j++)
        kept = kept && out_l(j) == (int32_t)(50 * (96 + j));
    check(kept, "HV12a an unmapped bit on a running voice changes nothing");
    check(g_rx.counters.unmapped_bit_events == 1 && g_rx.counters.take_all_events == 0,
          "HV12b one unmapped-bit event and no take-all");
    check(r32(v + 0x30) == 0, "HV12c the flag word is cleared");
    check(unmapped_tally(0x100, 0), "HV12j the running voice's unmapped bit is tallied, with no take-all");
}

/** Sets up the restart vector: linear conversion at ratio 1, data 100 j, unity levels. */
static uint32_t setup_restart(void) {
    const uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), 1);
    w32(pa(v, P_RATIO), 0x10000);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    set_flag(v, 1);
    return v;
}

/** Checks the dump of one owned voice: depop rows, its record's rows and nothing for the free voices. */
static void test_dump(void) {
    fresh();
    const uint32_t v = setup_restart();
    frame();
    const char* text = printed_text(rvlax_dump);
    char row[64];
    snprintf(row, sizeof(row), "rvlax device  : voice %u +0x000 ", (unsigned)((v - ARRAY_BASE) / STRIDE));
    check(strstr(text, "rvlax depop   : main and aux 0 0 0 0 0 0 0 0 0 0 0 0\n") &&
              strstr(text, "rvlax depop   : Remote 0 0 0 0 0 0 0 0\n"),
          "D1 the dump starts with the depop values");
    check(strstr(text, row) != NULL, "D2 and holds the owned voice's record");
    uint32_t lines = 0;
    for (const char* p = text; (p = strstr(p, "rvlax device  : ")) != NULL; p++)
        lines++;
    check(lines == (RVLAX_DEVICE_WORDS + 15u) / 16u, "D3 one row per sixteen words, for the owned voice only");
    char last[64];
    snprintf(last, sizeof(last), "+0x%03x", 2u * 16u * (lines - 1u));
    check(strstr(text, last) != NULL, "D4 the last row is labelled with its offset");
}

static void test_hv12_restart(void) {
    fresh();
    uint32_t v = setup_restart();
    frame();
    check(out_l(0) == 0 && out_l(5) == 200 && out_l(95) == 9200, "HV12d linear first frame");
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    for (uint32_t i = 0; i < 5; i++)
        frame();
    w16(pa(v, P_RUNNING), 1);
    set_flag(v, 0x100);
    frame();
    check(g_rx.counters.take_all_events == 1, "HV12e starting with an unmapped bit takes every field (counted)");
    check(out_l(0) == 0, "HV12f the guest's history words are used, not the device's stale ones");
    check(unmapped_tally(0x100, 0x100), "HV12k the take-all is tallied against the unmapped bit that was set");

    fresh();
    v = setup_restart();
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    frame();
    w16(pa(v, P_RUNNING), 1);
    set_flag(v, 0x80000301u);
    frame();
    check(unmapped_tally(0x80000300u, 0x80000300u), "HV12l each unmapped bit is tallied, the mapped one is not");
    set_flag(v, 0x200);
    frame();
    check(g_rx.counters.unmapped_bit_voice_frames[9] == 2 && g_rx.counters.take_all_bit_events[9] == 1 &&
              g_rx.counters.unmapped_bit_voice_frames[8] == 1,
          "HV12m tallies add up over frames");
    char expected[256];
    snprintf(expected, sizeof(expected),
             "rvlax unmapped: 0x00000100 1 voice-frames (1 take-all), 0x00000200 2 voice-frames (1 take-all), "
             "0x%08x 1 voice-frames (1 take-all)\n",
             1u << 31);
    check(strstr(report_text(), expected), "HV12n the report names each unmapped bit");

    fresh();
    v = setup_restart();
    frame();
    check(strstr(report_text(), "rvlax unmapped: none\n"), "HV12o with mapped bits only the report says none");

    fresh();
    v = setup_restart();
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    for (uint32_t i = 0; i < 5; i++)
        frame();
    w16(pa(v, P_RUNNING), 1);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.take_all_events == 0, "HV12g a start with only mapped bits takes nothing extra");
    check(out_l(0) == 9300, "HV12h and the device keeps its own history");
}

static void test_one_shot_hv13(void) {
    fresh();
    const uint32_t v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0x100, 0x100 + 9, 0x400);
    w16(pa(v, P_SLOT0), 0x4000);
    set_flag(v, 1);
    frame();
    bool ok = true;
    for (uint32_t j = 0; j < 96; j++)
        ok = ok && out_l(j) == (j <= 9 ? (int32_t)(50 * j) : 0);
    check(ok, "V9a one-shot plays to its end then zeros");
    check(dev16(0, P_RUNNING) == 0 && dev32(0, P_CUR) == 0x400 && s16(dev16(0, P_LASTOUT)) == 0,
          "V9b device running 0, current address the loop address, last output 0");
    check(r16(pa(v, P_RUNNING)) == 0 && r32(pa(v, P_CUR)) == 0x400, "HV13a the guest sees the end");
    frame();
    bool quiet = true;
    for (uint32_t j = 0; j < 96; j++)
        quiet = quiet && out_l(j) == 0;
    check(quiet && rvlax_depop_value(&g_rx, 0) == 0, "HV13b a voice that ends by itself adds no depop");
}

static void test_loop_formats(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    const int32_t four[4] = {10, 20, 30, 40};
    for (uint32_t i = 0; i < 4; i++)
        pcm16_word(0x100 + i, four[i]);
    set_addresses(v, 0x100, 0x103, 0x100);
    w16(pa(v, P_LOOP_FLAG), 1);
    set_flag(v, 1);
    frame();
    bool ok = true;
    for (uint32_t j = 0; j < 96; j++)
        ok = ok && out_l(j) == four[j % 4];
    check(ok && dev32(0, P_CUR) == 0x100 && dev16(0, P_RUNNING) == 1,
          "V10 loop repeats, current address back at the loop");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0019);
    w16(pa(v, P_GAIN), 0x0100);
    byte_at(0x200, 0x01);
    byte_at(0x201, 0x7F);
    byte_at(0x202, 0x80);
    byte_at(0x203, 0xFF);
    set_addresses(v, 0x200, 0x203, 0);
    set_flag(v, 1);
    frame();
    bool tail = true;
    for (uint32_t j = 4; j < 96; j++)
        tail = tail && out_l(j) == 0;
    check(out_l(0) == 256 && out_l(1) == 32512 && out_l(2) == -32768 && out_l(3) == -256 && tail, "V11 PCM8");
}

/** Writes an ADPCM frame (header byte then seven data bytes) at a physical byte address. */
static void adpcm_frame(uint32_t physical, uint32_t header, const uint8_t data[7]) {
    byte_at(physical, header);
    for (uint32_t i = 0; i < 7; i++)
        byte_at(physical + 1u + i, data[i]);
}

static const uint8_t V12_DATA[7] = {0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE};

static uint32_t setup_adpcm(uint32_t loop_flag, uint32_t loop_address) {
    const uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0000);
    w16(pa(v, P_COEF), 0x0800);
    adpcm_frame(0x208, 0x00, V12_DATA);
    byte_at(0x210, 0x00);
    set_addresses(v, 0x412, 0x41F, loop_address);
    w16(pa(v, P_LOOP_FLAG), loop_flag);
    set_flag(v, 1);
    return v;
}

static void test_adpcm(void) {
    static const int32_t expected[14] = {1, 3, 6, 10, 15, 21, 28, 20, 13, 7, 2, -2, -5, -7};
    fresh();
    setup_adpcm(0, 0x500);
    frame();
    bool ok = true;
    for (uint32_t j = 0; j < 96; j++)
        ok = ok && out_l(j) == (j < 14 ? expected[j] : 0);
    check(ok, "V12a ADPCM values");
    check(dev16(0, P_RUNNING) == 0 && dev32(0, P_CUR) == 0x500, "V12b ended, current address the loop address");

    fresh();
    uint32_t v = setup_adpcm(0, 0x500);
    byte_at(0x210, 0x02);
    byte_at(0x211, 0x10);
    w32(pa(v, P_END), 0x42F);
    frame();
    check(out_l(13) == -7 && out_l(14) == -3 && out_l(15) == -3, "V13 header crossing and scale");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0000);
    w16(pa(v, P_PRED), 0x000C);
    byte_at(0x209, 0x87);
    set_addresses(v, 0x412, 0x41F, 0x500);
    set_flag(v, 1);
    frame();
    check(out_l(0) == -32767 && out_l(1) == 28672, "V14 ADPCM clamp");
}

static void test_adpcm_loops(void) {
    static const int32_t expected[14] = {1, 3, 6, 10, 15, 21, 28, 20, 13, 7, 2, -2, -5, -7};
    fresh();
    uint32_t v = setup_adpcm(1, 0x412);
    frame();
    bool ok = true;
    for (uint32_t j = 0; j < 96; j++)
        ok = ok && out_l(j) == expected[j % 14];
    check(ok, "V15a loop with the history reset repeats the values");
    fresh();
    v = setup_adpcm(1, 0x412);
    w16(pa(v, P_STREAM), 1);
    frame();
    check(out_l(13) == -7 && out_l(14) == -6, "V15b a stream keeps its running history across the loop");
}

static void test_adpcm_edges(void) {
    fresh();
    uint32_t v = setup_adpcm(0, 0x500);
    w32(pa(v, P_END), 0x420);
    frame();
    check(dev32(0, P_CUR) == 0x55D && dev16(0, P_RUNNING) == 1,
          "E1 an end address ending in 0 jumps to the loop address + 1");
    fresh();
    v = setup_adpcm(0, 0x500);
    w32(pa(v, P_END), 0x421);
    frame();
    check(dev32(0, P_CUR) == 0x55C && dev16(0, P_RUNNING) == 1,
          "E2 an end address ending in 1 jumps to the loop address");
}

static void test_linear(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), 1);
    w32(pa(v, P_RATIO), 0x8000);
    for (uint32_t j = 0; j < 300; j++)
        pcm16_word(0x100 + j, 100 * (int32_t)(j + 1));
    set_addresses(v, 0x100, 0x100 + 299, 0);
    set_flag(v, 1);
    frame();
    bool ok = true;
    for (uint32_t m = 0; m < 96; m++)
        ok = ok && out_l(m) == (m <= 5 ? 0 : (int32_t)(50 * (m - 5)));
    check(ok, "V16a linear at ratio 0.5");
    check(dev32(0, P_CUR) == 0x100 + 48 && dev16(0, P_FRAC) == 0 && s16(dev16(0, P_INPUTS)) == 4500 &&
              s16(dev16(0, P_INPUTS + 2)) == 4600 && s16(dev16(0, P_INPUTS + 4)) == 4700 &&
              s16(dev16(0, P_INPUTS + 6)) == 4800,
          "V16b address, fraction and held samples");
    frame();
    bool cont = true;
    for (uint32_t m = 96; m < 192; m++)
        cont = cont && out_l(m - 96) == (int32_t)(50 * (m - 5));
    check(cont, "V16c the next frame continues the same series");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), 1);
    w32(pa(v, P_RATIO), 0x20000);
    for (uint32_t j = 0; j < 300; j++)
        pcm16_word(0x100 + j, 100 * (int32_t)(j + 1));
    set_addresses(v, 0x100, 0x100 + 299, 0);
    set_flag(v, 1);
    frame();
    bool two = out_l(0) == 0 && out_l(1) == 100;
    for (uint32_t m = 2; m < 96; m++)
        two = two && out_l(m) == (int32_t)(100 * (2 * m - 1));
    check(two && dev32(0, P_CUR) == 0x100 + 192, "V17 linear at ratio 2");
}

static int32_t tap_sum(uint32_t set, uint32_t phase) {
    int32_t sum = 0;
    for (uint32_t k = 0; k < RVLAX_TAPS; k++)
        sum += g_rx.taps[set][phase][k];
    return sum;
}

/** Returns the magnitude of a tap row's frequency response at kilohertz for a 32 kHz input rate. */
static double response(uint32_t set, uint32_t phase, double kilohertz) {
    const double w = 3.14159265358979 * kilohertz / 16.0;
    double re = 0.0;
    double im = 0.0;
    for (uint32_t k = 0; k < RVLAX_TAPS; k++) {
        re += g_rx.taps[set][phase][k] * cos(w * (double)k);
        im -= g_rx.taps[set][phase][k] * sin(w * (double)k);
    }
    return sqrt(re * re + im * im) / 32768.0;
}

static void run_four_tap(uint32_t set, uint32_t ratio, int32_t value, bool* constant) {
    fresh();
    const uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), 0);
    w16(pa(v, P_SET), (uint16_t)set);
    w32(pa(v, P_RATIO), ratio);
    for (uint32_t i = 0; i < 4; i++)
        w16(pa(v, P_INPUTS + 2u * i), (uint16_t)value);
    const_data(0x100, 300, value);
    set_addresses(v, 0x100, 0x100 + 299, 0);
    set_flag(v, 1);
    frame();
    for (uint32_t j = 0; j < 96; j++)
        *constant = *constant && abs(out_l(j) - value) <= 2;
}

static void test_four_tap(void) {
    bool constant = true;
    static const uint32_t ratios[3] = {0x8000, 0x10000, 0x18000};
    for (uint32_t set = 0; set < 3; set++)
        for (uint32_t r = 0; r < 3; r++)
            run_four_tap(set, ratios[r], 12000, &constant);
    check(constant, "V18a constant input stays within 2 for every set and ratio");
    bool sums = true;
    for (uint32_t set = 0; set < 3; set++)
        for (uint32_t phase = 0; phase < RVLAX_TAP_PHASES; phase++)
            sums = sums && tap_sum(set, phase) == 32768;
    check(sums, "V18b every row sums to 32768");
    check(g_rx.taps[2][0][1] >= 32766 && abs(g_rx.taps[2][0][0]) <= 2 && abs(g_rx.taps[2][0][2]) <= 2,
          "V18c phase 0 of the widest set is the second input sample");
    check(g_rx.taps[2][16][1] > g_rx.taps[2][16][2] && g_rx.taps[2][112][2] > g_rx.taps[2][112][1] &&
              g_rx.taps[2][127][2] > g_rx.taps[2][127][1],
          "V18d the instant moves from the second towards the third input sample");
    bool ordered = true;
    for (uint32_t phase = 0; phase < RVLAX_TAP_PHASES; phase += 16u)
        for (uint32_t kilohertz = 10; kilohertz <= 14; kilohertz += 2u)
            ordered = ordered && response(0, phase, kilohertz) < response(1, phase, kilohertz) &&
                      response(1, phase, kilohertz) < response(2, phase, kilohertz);
    check(ordered, "V18e between 10 and 14 kHz the sets are ordered narrow to wide at every sixteenth phase");

    fresh();
    const uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), 0);
    w16(pa(v, P_SET), 2);
    w32(pa(v, P_RATIO), 0x10000);
    for (uint32_t j = 0; j < 300; j++)
        pcm16_word(0x100 + j, (int32_t)(10000.0 * sin(2.0 * 3.14159265358979 * (double)j / 32.0)));
    set_addresses(v, 0x100, 0x100 + 299, 0);
    set_flag(v, 1);
    frame();
    double error = 0.0;
    double power = 0.0;
    for (uint32_t j = 4; j < 96; j++) {
        const double ideal = 10000.0 * sin(2.0 * 3.14159265358979 * ((double)j - 2.0) / 32.0);
        error += (out_l(j) - ideal) * (out_l(j) - ideal);
        power += ideal * ideal;
    }
    check(sqrt(error / power) < 0.02, "V18f a 1 kHz sine through the widest set is delayed, not distorted");
}

static void test_continuation(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0000);
    w16(pa(v, P_COEF), 0x0800);
    static const int32_t pattern[14] = {1, 2, -1, 0, 3, -2, 1, 1, -3, 2, 0, -1, 4, -4};
    int32_t sum[14 * 16];
    uint32_t n = 0;
    int32_t running = 0;
    for (uint32_t f = 0; f < 16; f++) {
        byte_at(0x208 + 8 * f, 0);
        for (uint32_t k = 0; k < 7; k++) {
            const int32_t a = pattern[2 * k];
            const int32_t b = pattern[2 * k + 1];
            byte_at(0x209 + 8 * f + k, (uint32_t)(((a & 15) << 4) | (b & 15)));
        }
        for (uint32_t k = 0; k < 14; k++) {
            running += pattern[k];
            sum[n++] = running;
        }
    }
    set_addresses(v, 0x412, 0x412 + 16 * 16 - 3, 0);
    set_flag(v, 1);
    bool ok = true;
    for (uint32_t fr = 0; fr < 2; fr++) {
        frame();
        for (uint32_t j = 0; j < 96; j++)
            ok = ok && out_l(j) == sum[fr * 96 + j];
    }
    check(ok, "C1 two ADPCM frames equal one 192-sample series");
}

static void test_envelope_mix(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    const_data(0x100, 200, 0x4000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    w16(pa(v, P_ENV_LEVEL), 0);
    w16(pa(v, P_ENV_STEP), 0x0100);
    set_flag(v, 1);
    frame();
    bool ok = true;
    for (uint32_t j = 0; j < 96; j++)
        ok = ok && out_l(j) == (int32_t)(128 * j);
    check(ok && dev16(0, P_ENV_LEVEL) == 0x6000 && r16(pa(v, P_ENV_LEVEL)) == 0x6000, "V19 envelope");

    fresh();
    v = start_voice(5);
    defaults(v);
    const_data(0x100, 200, 0x4000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    w32(pa(v, P_CONTROL), 4);
    w16(pa(v, P_SLOT0), 0);
    w16(pa(v, P_SLOT0 + 2), 0x0040);
    w16(pa(v, P_SLOT0 + 4), 0x8000);
    w16(pa(v, P_SLOT0 + 6), 0xFFC0);
    set_flag(v, 1);
    frame();
    bool ramp = true;
    for (uint32_t j = 0; j < 96; j++)
        ramp = ramp && out_l(j) == (int32_t)(32 * j) && out_r(j) == 16384 - (int32_t)(32 * j);
    check(ramp, "V20a ramped levels");
    check(dev16(0, P_SLOT0) == 0x1800 && dev16(0, P_SLOT0 + 4) == 0x6800 && s16(dev16(0, P_LASTOUT)) == 3040 &&
              s16(dev16(0, P_LASTOUT + 8)) == 13344,
          "V20b levels and last outputs after the frame");

    fresh();
    v = start_voice(5);
    defaults(v);
    const_data(0x100, 200, 0x4000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    w32(pa(v, P_CONTROL), 3);
    w16(pa(v, P_SLOT0), 0);
    w16(pa(v, P_SLOT0 + 2), 0x0040);
    w16(pa(v, P_SLOT0 + 4), 0x8000);
    w16(pa(v, P_SLOT0 + 6), 0xFFC0);
    set_flag(v, 1);
    frame();
    bool flat = true;
    for (uint32_t j = 0; j < 96; j++)
        flat = flat && out_l(j) == 0 && out_r(j) == 16384;
    check(flat && dev16(0, P_SLOT0) == 0 && dev16(0, P_SLOT0 + 4) == 0x8000, "V21 without a ramp bit the levels hold");
}

static uint32_t setup_ramp(void) {
    const uint32_t v = start_voice(5);
    defaults(v);
    const_data(0x100, 600, 0x4000);
    set_addresses(v, 0x100, 0x100 + 599, 0);
    w32(pa(v, P_CONTROL), 4);
    w16(pa(v, P_SLOT0), 0);
    w16(pa(v, P_SLOT0 + 2), 0x0040);
    set_flag(v, 1);
    return v;
}

static void test_mapped_bit_restart(void) {
    fresh();
    uint32_t v = setup_ramp();
    frame();
    set_flag(v, 2);
    frame();
    bool restart = true;
    for (uint32_t j = 0; j < 96; j++)
        restart = restart && out_l(j) == (int32_t)(32 * j);
    check(restart, "HV10b a mapped bit retakes its row even when the bytes are identical");
    fresh();
    v = setup_ramp();
    frame();
    frame();
    bool cont = true;
    for (uint32_t j = 0; j < 96; j++)
        cont = cont && out_l(j) == (int32_t)(32 * (96 + j));
    check(cont, "HV10c without the bit the ramp goes on");
}

static void test_all_destinations(void) {
    fresh();
    const uint32_t v = start_voice(5);
    defaults(v);
    const_data(0x100, 200, 0x4000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    w32(pa(v, P_CONTROL), 0x1 | 0x2 | 0x8 | 0x10000 | 0x20000 | 0x80000 | 0x200000 | 0x400000 | 0x1000000 | 0x4000000 |
                              0x8000000 | 0x20000000);
    for (uint32_t k = 0; k < 12; k++) {
        w16(pa(v, P_SLOT0 + 4u * k), 0x0800u * (k + 1u));
        w16(pa(v, P_SLOT0 + 4u * k + 2u), 0x0010);
    }
    set_flag(v, 1);
    frame();
    bool ok = true;
    for (uint32_t k = 0; k < 12; k++) {
        const uint32_t channel = k < 8 ? (k & 1u) : 2u;
        const uint32_t bus = k < 8 ? (k >> 1) : k - 8u;
        const int32_t want = (int32_t)(1024 * (k + 1));
        for (uint32_t j = 0; j < 96; j++)
            ok = ok && rvlax_accumulator(&g_rx, bus, channel, j) == want;
        static const uint32_t last_word[12] = {0, 4, 1, 5, 2, 6, 3, 7, 8, 9, 10, 11};
        ok = ok && s16(dev16(0, P_LASTOUT + 2u * last_word[k])) == want;
        ok = ok && rvlax_acc_index(bus, channel) == last_word[k];
    }
    check(ok, "V22 all twelve destinations");
    bool held = true;
    for (uint32_t k = 0; k < 12; k++)
        held = held && dev16(0, P_SLOT0 + 4u * k) == 0x0800u * (k + 1u);
    check(held, "V22b plain bits never move a level");

    fresh();
    const uint32_t w = start_voice(5);
    defaults(w);
    const_data(0x100, 200, 0x4000);
    set_addresses(w, 0x100, 0x100 + 199, 0);
    w32(pa(w, P_CONTROL), 0x4 | 0x10 | 0x40000 | 0x100000 | 0x800000 | 0x2000000 | 0x10000000 | 0x40000000);
    for (uint32_t k = 0; k < 12; k++) {
        w16(pa(w, P_SLOT0 + 4u * k), 0x0800u * (k + 1u));
        w16(pa(w, P_SLOT0 + 4u * k + 2u), 0x0010);
    }
    set_flag(w, 1);
    frame();
    bool moved = true;
    for (uint32_t k = 0; k < 12; k++)
        moved = moved && dev16(0, P_SLOT0 + 4u * k) == 0x0800u * (k + 1u) + 96u * 0x10u;
    check(moved, "V22c every ramp bit enables and moves its destinations");
}

static void test_two_voices_and_idle(void) {
    fresh();
    const uint32_t a = start_voice(5);
    const uint32_t b = start_voice(5);
    for (uint32_t i = 0; i < 2; i++) {
        const uint32_t v = i ? b : a;
        defaults(v);
        set_addresses(v, 0x100, 0x100 + 199, 0);
        w16(pa(v, P_SLOT0), i ? 0x2000 : 0x4000);
        set_flag(v, 1);
    }
    ramp_data(0x100, 200, 100);
    frame();
    bool ok = true;
    for (uint32_t j = 0; j < 96; j++)
        ok = ok && out_l(j) == (int32_t)(75 * j);
    check(ok, "V23 two voices add");

    for (uint32_t running = 0; running < 3; running += 2) {
        fresh();
        const uint32_t v = start_voice(5);
        defaults(v);
        w16(pa(v, P_RUNNING), (uint16_t)running);
        ramp_data(0x100, 200, 100);
        set_addresses(v, 0x100, 0x100 + 199, 0);
        w32(v + 0x30, 0);
        uint8_t before[STRIDE];
        memcpy(before, &g_image[v - IMAGE_BASE], STRIDE);
        frame();
        check(memcmp(before, &g_image[v - IMAGE_BASE], STRIDE) == 0 && out_l(5) == 0,
              "V24 a block that is not running is left alone");
    }
}

static void silent_after_stop(uint32_t* nonzero, bool* monotone, bool* never_negative, int32_t first_expected) {
    int32_t previous = first_expected;
    *nonzero = 0;
    *monotone = true;
    *never_negative = true;
    for (uint32_t f = 0; f < 120; f++) {
        frame();
        for (uint32_t j = 0; j < 96; j++) {
            const int32_t value = out_l(j);
            *monotone = *monotone && value <= previous;
            *never_negative = *never_negative && value >= 0;
            previous = value;
            if (value)
                (*nonzero)++;
        }
    }
}

static uint32_t setup_steady(void) {
    const uint32_t v = start_voice(5);
    defaults(v);
    const_data(0x100, 4000, 0x4000);
    set_addresses(v, 0x100, 0x100 + 3999, 0);
    w16(pa(v, P_SLOT0), 0x4000);
    set_flag(v, 1);
    return v;
}

static void test_depop(void) {
    uint32_t nonzero;
    bool monotone;
    bool never_negative;
    fresh();
    uint32_t v = setup_steady();
    frame();
    check(out_l(0) == 8192 && out_l(95) == 8192, "HV14a steady level");
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    silent_after_stop(&nonzero, &monotone, &never_negative, 8192);
    check(monotone && never_negative && nonzero >= 96 && nonzero <= 3200,
          "HV14b a stop fades out monotonically within 3 to 100 ms");
    check(rvlax_depop_value(&g_rx, 0) == 0 && out_l(95) == 0, "HV14c and ends at exactly zero");

    fresh();
    v = setup_steady();
    frame();
    rvlax_free(&g_rx, v);
    silent_after_stop(&nonzero, &monotone, &never_negative, 8192);
    check(monotone && never_negative && nonzero >= 96 && nonzero <= 3200, "HV14d a free fades out too");

    fresh();
    for (uint32_t k = 0; k < 8; k++)
        rvlax_acquire(&g_rx, 5, 0, 0);
    v = voice(0);
    defaults(v);
    const_data(0x100, 4000, 0x4000);
    set_addresses(v, 0x100, 0x100 + 3999, 0);
    w16(pa(v, P_SLOT0), 0x4000);
    set_flag(v, 1);
    frame();
    check(rvlax_acquire(&g_rx, 6, 0, 0) == v, "HV14e a higher priority takes the running voice");
    silent_after_stop(&nonzero, &monotone, &never_negative, 8192);
    check(monotone && never_negative && nonzero >= 96 && nonzero <= 3200, "HV14f a steal fades out too");

    fresh();
    v = setup_steady();
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    frame();
    rvlax_free(&g_rx, v);
    const int32_t carried = rvlax_depop_value(&g_rx, 0);
    check(carried == 8192 - 96 * RVLAX_DEPOP_SLOPE, "HV14g a stopped voice adds nothing when it is freed later");
}

static void test_second_stop(void) {
    fresh();
    const uint32_t v = setup_steady();
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    for (uint32_t i = 0; i < 12; i++)
        frame();
    check(out_l(95) == 0 && rvlax_depop_value(&g_rx, 0) == 0, "HV14h the first fade has ended");
    w32(pa(v, P_CONTROL), 2);
    w16(pa(v, P_SLOT0 + 4), 0x8000);
    w16(pa(v, P_RUNNING), 1);
    set_flag(v, 1);
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    frame();
    bool quiet = true;
    for (uint32_t i = 0; i < 12; i++) {
        frame();
        for (uint32_t j = 0; j < 96; j++)
            quiet = quiet && out_l(j) == 0;
    }
    check(quiet, "HV14i a second stop fades only what the voice last played");
}

static void test_adpcm_prediction(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0000);
    w16(pa(v, P_COEF), 0x0400);
    byte_at(0x209, 0x30);
    set_addresses(v, 0x412, 0x41F, 0x500);
    set_flag(v, 1);
    frame();
    check(out_l(0) == 3 && out_l(1) == 2, "E3 the ADPCM prediction rounds before the shift");

    fresh();
    v = setup_adpcm(1, 0x412);
    w16(pa(v, P_COEF), 0);
    w16(pa(v, P_LOOP_PRED), 0x0001);
    frame();
    check(out_l(0) == 1 && out_l(1) == 2 && out_l(14) == 2 && out_l(15) == 4,
          "E4 a loop reloads the predictor and scale from the loop copy");
}

static void test_pcm_signs(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0019);
    w16(pa(v, P_GAIN), 0x0080);
    byte_at(0x200, 0xFF);
    byte_at(0x201, 0x01);
    set_addresses(v, 0x200, 0x201, 0);
    set_flag(v, 1);
    frame();
    check(out_l(0) == 0xFF * 0x80 && out_l(1) == 0x80, "E5 PCM8 bytes are unsigned");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_GAIN), 0x0400);
    pcm16_word(0x100, -2);
    pcm16_word(0x101, 2);
    set_addresses(v, 0x100, 0x101, 0);
    set_flag(v, 1);
    frame();
    check(out_l(0) == -1 && out_l(1) == 1, "E6 PCM16 words are signed");
}

static void reference_convert(uint32_t type, uint32_t set, uint32_t ratio, uint32_t count, int32_t* out) {
    int32_t h[4] = {0, 0, 0, 0};
    uint64_t position = 0;
    uint32_t next = 0;
    for (uint32_t m = 0; m < count; m++) {
        position += ratio;
        for (uint64_t whole = position >> 16; whole > 0; whole--) {
            h[0] = h[1];
            h[1] = h[2];
            h[2] = h[3];
            h[3] = 100 * (int32_t)(next + 1u);
            next++;
        }
        position &= 0xFFFF;
        if (type == 1) {
            out[m] =
                position == 0
                    ? h[0]
                    : (int32_t)(((int64_t)h[0] * (0x10000 - (int64_t)position) + (int64_t)h[1] * (int64_t)position) >>
                                16);
        } else {
            int64_t sum = 0;
            for (uint32_t k = 0; k < 4; k++)
                sum += (int64_t)h[k] * g_rx.taps[set][position >> 9][k];
            out[m] = (int32_t)(sum >> 15);
        }
    }
}

static void test_conversion_continuation(void) {
    for (uint32_t type = 0; type < 2; type++) {
        fresh();
        const uint32_t v = start_voice(5);
        defaults(v);
        w16(pa(v, P_TYPE), (uint16_t)type);
        w16(pa(v, P_SET), 1);
        w32(pa(v, P_RATIO), 0x5555);
        for (uint32_t j = 0; j < 300; j++)
            pcm16_word(0x100 + j, 100 * (int32_t)(j + 1));
        set_addresses(v, 0x100, 0x100 + 299, 0);
        set_flag(v, 1);
        int32_t want[192];
        reference_convert(type == 0 ? 0 : 1, 1, 0x5555, 192, want);
        bool ok = true;
        for (uint32_t f = 0; f < 2; f++) {
            frame();
            for (uint32_t j = 0; j < 96; j++)
                ok = ok && out_l(j) == want[f * 96 + j];
        }
        check(ok, type == 0 ? "C2 four-tap conversion continues across frames"
                            : "C3 linear conversion continues across frames");
    }

    fresh();
    const uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), 0);
    w16(pa(v, P_SET), 2);
    w32(pa(v, P_RATIO), 0x4000);
    for (uint32_t j = 0; j < 300; j++)
        pcm16_word(0x100 + j, 100 * (int32_t)(j + 1));
    set_addresses(v, 0x100, 0x100 + 299, 0);
    set_flag(v, 1);
    frame();
    bool near = true;
    for (uint32_t m = 20; m < 96; m++) {
        const double position = 100.0 * ((double)(m + 1) * 0.25 - 2.0);
        near = near && fabs((double)out_l(m) - position) <= 8.0;
    }
    check(near, "C4 a ramp through the widest four-tap set is interpolated at the right instant");
}

static void test_clamp_and_snapshot(void) {
    for (int sign = 1; sign >= -1; sign -= 2) {
        fresh();
        for (uint32_t i = 0; i < 2; i++) {
            const uint32_t v = start_voice(5);
            defaults(v);
            const_data(0x100, 200, sign * 0x7000);
            set_addresses(v, 0x100, 0x100 + 199, 0);
            set_flag(v, 1);
        }
        frame();
        check(out_l(10) == (sign > 0 ? 32767 : -32768) && out_r(10) == 0, "O3 the output is clamped to 16 bits");
    }

    fresh();
    uint32_t v = start_voice(5);
    rvlax_free(&g_rx, v);
    w32(pa(v, P_CONTROL), 1);
    w16(pa(v, P_SLOT0), 0x8000);
    const uint32_t again = start_voice(5);
    check(again == v, "HV3h the freed voice is acquired again");
    frame();
    check(dev32(0, P_CONTROL) == 1 && dev16(0, P_SLOT0) == 0x8000,
          "HV3i words written while it was free are taken as the new owner's first changes");
}

static void test_voice_counts(void) {
    fresh();
    const uint32_t a = start_voice(5);
    start_voice(5);
    start_voice(5);
    rvlax_free(&g_rx, a);
    check(rvlax_owned_count(&g_rx) == 2 && g_rx.counters.owned_peak == 3 && g_rx.counters.voices_acquired == 3 &&
              g_rx.counters.voices_freed == 1,
          "R1 the owned, peak, acquired and freed counts");
    rvlax_free(&g_rx, a);
    check(g_rx.counters.voices_freed == 1, "R2 a second free is not counted as a free");
}

static void test_pcm_terms(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_COEF), 0x0400);
    w16(pa(v, P_COEF + 2), 0x0200);
    w16(pa(v, P_H1), 101);
    w16(pa(v, P_H2), 51);
    const_data(0x100, 200, 1000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    set_flag(v, 1);
    frame();
    check(out_l(0) == 1062 && out_l(1) == 1556, "E7 each PCM prediction term is shifted on its own");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x002A);
    w16(pa(v, P_GAIN), 0x8000);
    const_data(0x100, 200, 1000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    set_flag(v, 1);
    frame();
    check(out_l(0) == 500, "E8 the 65536 divisor shifts by 16");
    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x001A);
    w16(pa(v, P_GAIN), 1);
    const_data(0x100, 200, 1000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    set_flag(v, 1);
    frame();
    check(out_l(0) == 1000, "E9 the divisor 1 does not shift");
    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x003A);
    const_data(0x100, 200, 1000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.unsupported_format == 1 && out_l(0) == 0,
          "E10 a PCM divisor field of 3 is silent and counted");
    fresh();
    v = setup_adpcm(0, 0x500);
    w16(pa(v, P_FORMAT), 0x0030);
    frame();
    check(g_rx.counters.dsp.unsupported_format == 0 && out_l(0) == 1, "E11 the divisor field does not matter to ADPCM");
    fresh();
    v = setup_adpcm(0, 0x500);
    w16(pa(v, P_FORMAT), 0x0001);
    frame();
    check(g_rx.counters.dsp.unsupported_format == 1, "E12 8-bit ADPCM is unsupported and counted");
}

static void test_address_limits(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0x40000100u, 0x100 + 199, 0);
    set_flag(v, 1);
    frame();
    check(out_l(95) == 9500 && dev32(0, P_CUR) == 0x160u && r32(pa(v, P_CUR)) == 0x160u,
          "A1 bit 30 of the current address is ignored and dropped on write-back");

    fresh();
    v = start_voice(5);
    defaults(v);
    set_addresses(v, 0x00BFFFFFu, 0x00BFFFFFu, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.bad_sample_address == 0, "A2 the last word of MEM1 is readable");
    fresh();
    v = start_voice(5);
    defaults(v);
    set_addresses(v, 0x00C00000u, 0x00C00000u, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.bad_sample_address == 1, "A3 the first word past MEM1 is not");
    fresh();
    v = start_voice(5);
    defaults(v);
    set_addresses(v, 0x08000000u, 0x08000000u, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.bad_sample_address == 0, "A4 the start of MEM2 is readable");
    fresh();
    v = start_voice(5);
    defaults(v);
    set_addresses(v, 0x0A000000u, 0x0A000000u, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.bad_sample_address == 1, "A5 the first word past MEM2 is not");
    fresh();
    v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0x100, 0xC0000000u | (0x100 + 5), 0);
    set_flag(v, 1);
    frame();
    check(dev16(0, P_RUNNING) == 0 && out_l(5) == 500 && out_l(6) == 0, "A6 the end address uses 30 bits");
    fresh();
    v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0x100, 0x100 + 3, 0xC0000100u);
    w16(pa(v, P_LOOP_FLAG), 1);
    set_flag(v, 1);
    frame();
    check(dev32(0, P_CUR) == 0x100 && g_rx.counters.dsp.bad_sample_address == 0, "A7 the loop address uses 30 bits");
}

static void test_stream_and_clamps(void) {
    fresh();
    uint32_t v = setup_adpcm(1, 0x412);
    w16(pa(v, P_STREAM), 2);
    frame();
    check(out_l(14) == 1, "E13 only a stream flag of 1 keeps the history");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), 7);
    w32(pa(v, P_RATIO), 0x8000);
    for (uint32_t j = 0; j < 300; j++)
        pcm16_word(0x100 + j, 100 * (int32_t)(j + 1));
    set_addresses(v, 0x100, 0x100 + 299, 0);
    set_flag(v, 1);
    frame();
    bool linear = true;
    for (uint32_t m = 0; m < 96; m++)
        linear = linear && out_l(m) == (m <= 5 ? 0 : (int32_t)(50 * (m - 5)));
    check(linear && g_rx.counters.dsp.unknown_converter == 1 && g_rx.counters.dsp.unknown_coef_set == 0,
          "E14 an unknown converter type plays as linear");
    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), 0);
    w16(pa(v, P_SET), 5);
    w32(pa(v, P_RATIO), 0x10000);
    const_data(0x100, 200, 100);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.unknown_coef_set == 1 && g_rx.counters.dsp.unknown_converter == 0,
          "E15 an unknown coefficient set is counted on its own");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), 0);
    w16(pa(v, P_SET), 2);
    w32(pa(v, P_RATIO), 0x8000);
    for (uint32_t i = 0; i < 4; i++)
        w16(pa(v, P_INPUTS + 2u * i), (uint16_t)((i == 0 || i == 3) ? -32768 : 32767));
    w16(pa(v, P_ENV_LEVEL), 0x4000);
    const_data(0x100, 200, 0);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    set_flag(v, 1);
    frame();
    check(rvlax_accumulator(&g_rx, 0, 0, 0) == 16383, "E16 the four-tap output is clamped");
    fresh();
    v = start_voice(5);
    defaults(v);
    const_data(0x100, 200, 0x7000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    w16(pa(v, P_ENV_LEVEL), 0xFFFF);
    w16(pa(v, P_SLOT0), 0x4000);
    set_flag(v, 1);
    frame();
    check(rvlax_accumulator(&g_rx, 0, 0, 0) == 16383, "E17 the envelope output is clamped");
    fresh();
    v = start_voice(5);
    defaults(v);
    const_data(0x100, 200, 0x7000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    w16(pa(v, P_SLOT0), 0xFFFF);
    set_flag(v, 1);
    frame();
    check(rvlax_accumulator(&g_rx, 0, 0, 0) == 32767, "E18 the mixed value is clamped");
}

/** Plays 2000 ramp words through a converter type at a ratio for one frame and copies the 96 left outputs. */
static void ratio_run(uint32_t type, uint32_t ratio, int32_t out[96]) {
    fresh();
    const uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), type);
    w16(pa(v, P_SET), 1);
    w32(pa(v, P_RATIO), ratio);
    ramp_data(0x100, 2000, 10);
    set_addresses(v, 0x100, 0x100 + 1999, 0);
    set_flag(v, 1);
    frame();
    for (uint32_t j = 0; j < 96; j++)
        out[j] = out_l(j);
}

static void test_ratio_limit(void) {
    int32_t base[96];
    int32_t other[96];
    for (uint32_t type = 0; type < 2; type++) {
        ratio_run(type, 0x100000, base);
        check(g_rx.counters.dsp.ratio_clamped == 0, "R1 a ratio of exactly 16.0 is not clamped");
        check(base[95] != 0 && base[95] != base[94], "R1b the capped ratio still moves through the data");
        ratio_run(type, 0x100001, other);
        check(g_rx.counters.dsp.ratio_clamped == 1 && memcmp(base, other, sizeof(base)) == 0,
              "R2 a ratio just above the limit plays as the limit and is counted once");
        ratio_run(type, 0xFFFFFFFFu, other);
        check(g_rx.counters.dsp.ratio_clamped == 1 && memcmp(base, other, sizeof(base)) == 0,
              "R3 the largest ratio plays as the limit and is counted once");
        frame();
        check(g_rx.counters.dsp.ratio_clamped == 2 && g_rx.counters.dsp.voices == 2, "R4 the count is per voice-frame");
    }
    ratio_run(1, 0xFFFFFFFFu, base);
    ratio_run(7, 0xFFFFFFFFu, other);
    check(g_rx.counters.dsp.ratio_clamped == 1 && g_rx.counters.dsp.unknown_converter == 1 &&
              memcmp(base, other, sizeof(base)) == 0,
          "R5 an unknown converter type is limited as linear");
    ratio_run(2, 0xFFFFFFFFu, other);
    check(g_rx.counters.dsp.ratio_clamped == 0 && other[0] == 0 && other[1] == 10 && other[95] == 950,
          "R6 the none converter ignores the ratio and is not counted");
}

static void test_counters_and_depop_slots(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, 0xBA), 1);
    w16(pa(v, 0xC2), 1);
    w16(pa(v, 0xD6), 1);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.lowpass_voices == 1 && g_rx.counters.dsp.biquad_voices == 1 &&
              g_rx.counters.dsp.remote_voices == 1,
          "F4 the filter stages and the Remote path are counted when they run");

    fresh();
    v = start_voice(5);
    defaults(v);
    const_data(0x100, 4000, 0x4000);
    set_addresses(v, 0x100, 0x100 + 3999, 0);
    w32(pa(v, P_CONTROL), 0x1 | 0x2 | 0x8 | 0x10000 | 0x20000 | 0x80000 | 0x200000 | 0x400000 | 0x1000000 | 0x4000000 |
                              0x8000000 | 0x20000000);
    for (uint32_t k = 0; k < 12; k++)
        w16(pa(v, P_SLOT0 + 4u * k), 0x0800u * (k + 1u));
    set_flag(v, 1);
    frame();
    rvlax_free(&g_rx, v);
    static const uint32_t slot_of[12] = {0, 4, 1, 5, 2, 6, 3, 7, 8, 9, 10, 11};
    bool ok = true;
    for (uint32_t k = 0; k < 12; k++)
        ok = ok && rvlax_depop_value(&g_rx, slot_of[k]) == (int32_t)(1024 * (k + 1));
    check(ok, "HV14j a free adds every destination's last output to its own depop slot");

    fresh();
    v = setup_restart();
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    for (uint32_t i = 0; i < 5; i++)
        frame();
    const uint32_t before = dev16(0, P_INPUTS);
    set_flag(v, 0x100);
    frame();
    check(before != 0 && dev16(0, P_INPUTS) == before && g_rx.counters.take_all_events == 0,
          "HV12i an unmapped bit on a voice that does not start takes nothing extra");
}

static void test_reacquire(void) {
    fresh();
    uint32_t v = setup_v8();
    frame();
    rvlax_free(&g_rx, v);
    for (uint32_t i = 0; i < 20; i++)
        frame();
    const uint32_t again = start_voice(5);
    check(again == v, "HV3j the freed voice is acquired again");
    defaults(again);
    w16(pa(again, P_SLOT0), 0x4000);
    set_addresses(again, 0x100, 0x100 + 199, 0);
    set_flag(again, 1);
    frame();
    bool ok = true;
    for (uint32_t j = 0; j < 96; j++)
        ok = ok && out_l(j) == (int32_t)(50 * j);
    check(ok && g_rx.counters.dsp.pcm_gain_zero == 0, "HV3k a new owner that writes the old owner's values is heard");
}

static void test_changed_words_only(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, P_TYPE), 1);
    w32(pa(v, P_RATIO), 0x8000);
    for (uint32_t j = 0; j < 300; j++)
        pcm16_word(0x100 + j, 100 * (int32_t)(j + 1));
    set_addresses(v, 0x100, 0x100 + 299, 0);
    set_flag(v, 1);
    frame();
    w32(pa(v, P_RATIO), 0x8001);
    frame();
    check(out_l(0) > 4000, "W1 a ratio change keeps the converter state");
}

static void test_range_edges(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    const_data(0x100, 600, 0x4000);
    set_addresses(v, 0x100, 0x100 + 599, 0);
    w32(pa(v, P_CONTROL), 0x40000000);
    w16(pa(v, P_SLOT0 + 4u * 11u), 0);
    w16(pa(v, P_SLOT0 + 4u * 11u + 2u), 0x0040);
    set_flag(v, 1);
    frame();
    check(rvlax_accumulator(&g_rx, 3, 2, 95) == 3040, "W2a the surround ramp of aux C builds up");
    set_flag(v, 0x10);
    frame();
    check(rvlax_accumulator(&g_rx, 3, 2, 0) == 0 && rvlax_accumulator(&g_rx, 3, 2, 95) == 3040,
          "W2b the last word of a mapped range is retaken");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, 0), 0x1234);
    w16(pa(v, 2), 0x5678);
    w16(pa(v, 4), 0x9ABC);
    w16(pa(v, 6), 0xDEF0);
    set_flag(v, 1);
    frame();
    check(dev16(0, 0) == 0 && dev16(0, 2) == 0 && dev16(0, 4) == 0 && dev16(0, 6) == 0,
          "W3 the link words of the parameter area are never taken");
}

static void test_steal_reacquire(void) {
    fresh();
    for (uint32_t k = 0; k < 8; k++)
        rvlax_acquire(&g_rx, 5, 0, 0);
    const uint32_t v = voice(0);
    defaults(v);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    w16(pa(v, P_SLOT0), 0x4000);
    set_flag(v, 1);
    frame();
    check(rvlax_acquire(&g_rx, 6, 0, 0) == v, "HV3l the lowest-index voice is stolen");
    defaults(v);
    w16(pa(v, P_SLOT0), 0x4000);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    set_flag(v, 1);
    for (uint32_t i = 0; i < 12; i++)
        frame();
    check(dev16(0, P_SLOT0) == 0x4000 && dev32(0, P_CONTROL) == 1,
          "HV3m a new owner that writes the old owner's values is heard after a steal");
}

static void test_tap_response(void) {
    fresh();
    bool passband = true;
    bool cutoff = true;
    bool stopband = true;
    for (uint32_t phase = 0; phase < RVLAX_TAP_PHASES; phase += 8u) {
        for (uint32_t set = 0; set < RVLAX_TAP_SETS; set++)
            passband = passband && response(set, phase, 1) > 0.95 && response(set, phase, 1) < 1.05;
        cutoff = cutoff && response(0, phase, 8) >= 0.35 && response(0, phase, 8) <= 0.7 &&
                 response(1, phase, 12) >= 0.35 && response(1, phase, 12) <= 0.7;
        stopband = stopband && response(0, phase, 14) < 0.12 && response(0, phase, 16) < 0.2 &&
                   response(1, phase, 14) < 0.4 && response(1, phase, 16) < 0.2;
    }
    static const double cutoff_khz[RVLAX_TAP_SETS] = {8.0, 12.0, 16.0};
    bool peaking = true;
    bool in_range = true;
    for (uint32_t set = 0; set < RVLAX_TAP_SETS; set++) {
        const double top = cutoff_khz[set] < 10.0 ? cutoff_khz[set] : 10.0;
        for (uint32_t phase = 0; phase < RVLAX_TAP_PHASES; phase++) {
            for (double kilohertz = 4.0; kilohertz <= top; kilohertz += 0.5)
                peaking = peaking && response(set, phase, kilohertz) <= 1.25;
            for (uint32_t k = 0; k < RVLAX_TAPS; k++)
                in_range = in_range && abs(g_rx.taps[set][phase][k]) <= 33000;
        }
    }
    bool wide_flat = true;
    for (uint32_t phase = 0; phase < RVLAX_TAP_PHASES; phase++)
        for (double kilohertz = 4.0; kilohertz <= 10.0; kilohertz += 0.5)
            wide_flat = wide_flat && response(2, phase, kilohertz) >= 0.95;
    check(wide_flat, "V18m the widest set has gain at least 0.95 from 4 to 10 kHz");
    check(response(2, 32, 16.0) > 0.6 && response(2, 32, 16.0) < 0.655,
          "V18n the widest set is the full-band design: its gain at 16 kHz at phase 32 is between 0.6 and 0.655");
    check(peaking, "V18k every set has gain at most 1.25 from 4 kHz to the lower of its cut-off and 10 kHz");
    check(in_range, "V18l every tap has magnitude at most 33000");
    check(passband, "V18h every set is flat to within 5 percent at 1 kHz");
    check(cutoff, "V18i the narrow and middle sets pass between half and 70 percent at their cut-off");
    check(stopband, "V18j the narrow and middle sets attenuate near the top of the band");
}

static void test_tap_symmetry(void) {
    fresh();
    bool ok = true;
    for (uint32_t set = 0; set < RVLAX_TAP_SETS; set++)
        for (uint32_t phase = 1; phase < RVLAX_TAP_PHASES; phase++)
            for (uint32_t k = 0; k < RVLAX_TAPS; k++)
                ok = ok &&
                     abs(g_rx.taps[set][phase][k] - g_rx.taps[set][RVLAX_TAP_PHASES - phase][RVLAX_TAPS - 1u - k]) <= 1;
    check(ok, "V18g the rows are mirror images of each other to within one unit");
}

static void test_stop_depop_slots_and_bit31(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    const_data(0x100, 4000, 0x4000);
    set_addresses(v, 0x100, 0x100 + 3999, 0);
    w32(pa(v, P_CONTROL), 0x1 | 0x2 | 0x8 | 0x10000 | 0x20000 | 0x80000 | 0x200000 | 0x400000 | 0x1000000 | 0x4000000 |
                              0x8000000 | 0x20000000);
    for (uint32_t k = 0; k < 12; k++)
        w16(pa(v, P_SLOT0 + 4u * k), 0x0800u * (k + 1u));
    set_flag(v, 1);
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    frame();
    static const uint32_t slot_of[12] = {0, 4, 1, 5, 2, 6, 3, 7, 8, 9, 10, 11};
    bool ok = true;
    for (uint32_t k = 0; k < 12; k++) {
        const int32_t start = (int32_t)(1024 * (k + 1));
        const int32_t left = start - 96 * RVLAX_DEPOP_SLOPE;
        ok = ok && rvlax_depop_value(&g_rx, slot_of[k]) == (left > 0 ? left : 0);
    }
    check(ok, "HV14k a client stop fades every destination's last output from its own slot");

    fresh();
    v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0x80000100u, 0x100 + 199, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.bad_sample_address == 0 && out_l(95) == 9500 && dev32(0, P_CUR) == 0x80000160u &&
              r32(pa(v, P_CUR)) == 0x80000160u,
          "A8a PCM16 with bit 31 plays from the byte address that wraps modulo 2^32, bit 31 kept");
    frame();
    frame();
    check(dev16(0, P_RUNNING) == 1 && dev32(0, P_CUR) == 0x80000220u && r16(pa(v, P_RUNNING)) == 1,
          "A8b PCM16 with bit 31 never reaches the end address and keeps running");

    fresh();
    v = setup_adpcm(0, 0x500);
    w32(pa(v, P_CUR), 0x80000412u);
    frame();
    bool silent = true;
    for (uint32_t j = 0; j < 96; j++)
        silent = silent && out_l(j) == 0;
    check(silent && g_rx.counters.dsp.bad_sample_address == 1 && dev16(0, P_RUNNING) == 1,
          "A8c ADPCM with bit 31 reads outside memory, which is silence");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0019);
    w16(pa(v, P_GAIN), 0x0100);
    byte_at(0x100, 0x01);
    byte_at(0x101, 0x7F);
    byte_at(0x102, 0x80);
    byte_at(0x103, 0xFF);
    set_addresses(v, 0x80000100u, 0x103, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.bad_sample_address == 0 && out_l(0) == 256 && out_l(1) == 32512 && out_l(2) == -32768 &&
              out_l(3) == -256 && dev32(0, P_CUR) == 0x80000160u && dev16(0, P_RUNNING) == 1,
          "A8d PCM8 with the 0x80000000 form reads MEM1 and never ends");

    fresh();
    v = setup_adpcm(0, 0x500);
    w32(pa(v, P_CUR), 0x40000412u);
    frame();
    check(out_l(0) == 1 && out_l(13) == -7 && dev16(0, P_RUNNING) == 0 && dev32(0, P_CUR) == 0x500u &&
              g_rx.counters.dsp.bad_sample_address == 0,
          "A8e ADPCM with bit 30 set plays as without it");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0019);
    w16(pa(v, P_GAIN), 0x0100);
    byte_at(0x100, 0x01);
    set_addresses(v, 0x40000100u, 0x103, 0);
    set_flag(v, 1);
    frame();
    check(out_l(0) == 256 && g_rx.counters.dsp.bad_sample_address == 0,
          "A8f PCM8 with bit 30 set reads the same byte as without it");

    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0019);
    set_addresses(v, 0x91800000u, 0x103, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.bad_sample_address == 0, "A8g PCM8 with the 0x90000000 form reads MEM2");
    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0019);
    set_addresses(v, 0x93FFFFC0u, 0x103, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.bad_sample_address == 1,
          "A8h PCM8 with the 0x90000000 form crossing the end of MEM2 reads outside");
    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0019);
    set_addresses(v, 0x81800000u, 0x103, 0);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.bad_sample_address == 1,
          "A8i PCM8 with the 0x80000000 form starting past the end of MEM1 is outside");

    fresh();
    v = setup_adpcm(0, 0x3FFFFFFFu);
    w32(pa(v, P_CUR), 0x414u);
    w32(pa(v, P_END), 0x480u);
    frame();
    check(dev16(0, P_RUNNING) == 1 && dev32(0, P_CUR) == 0u && r32(pa(v, P_CUR)) == 0u,
          "A8j an address set to loop address + 1 has bit 30 cleared like any advance");

    fresh();
    v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0xC0000100u, 0x100 + 5, 0);
    set_flag(v, 1);
    frame();
    check(out_l(95) == 9500 && dev32(0, P_CUR) == 0x80000160u && r32(pa(v, P_CUR)) == 0x80000160u &&
              dev16(0, P_RUNNING) == 1,
          "A9 a client's bit 30 is dropped on write-back and bit 31 stays");

    fresh();
    v = start_voice(5);
    defaults(v);
    set_addresses(v, 0x3FFFFFFFu, 0x3FFFFFFFu, 0);
    w16(pa(v, P_LOOP_FLAG), 0);
    set_flag(v, 1);
    frame();
    check(dev32(0, P_CUR) == 0x5Fu && dev16(0, P_RUNNING) == 1,
          "A10 an end address of 0x3FFFFFFF is never met, the address wraps past bit 30 and the voice keeps running");

    fresh();
    v = start_voice(5);
    defaults(v);
    set_addresses(v, 0xBFFFFFFFu, 0x3FFFFFFFu, 0);
    set_flag(v, 1);
    frame();
    check(dev32(0, P_CUR) == 0x8000005Fu, "A11 the carry out of bit 29 clears bit 30 and keeps bit 31");
}

static void test_gain_zero_and_faults(void) {
    fresh();
    uint32_t v = setup_v8();
    w16(pa(v, P_GAIN), 0);
    frame();
    bool zero = true;
    for (uint32_t j = 0; j < 96; j++)
        zero = zero && out_l(j) == 0;
    check(zero && g_rx.counters.dsp.pcm_gain_zero == 1, "HV15a PCM with a zero gain is silent and counted");
    frame();
    check(g_rx.counters.dsp.pcm_gain_zero == 2, "HV15b counted once per frame");
    fresh();
    setup_v8();
    frame();
    check(g_rx.counters.dsp.pcm_gain_zero == 0, "HV15c a loaded gain is not counted");

    fresh();
    v = start_voice(5);
    defaults(v);
    set_addresses(v, 0x04000000u, 0x04000010u, 0);
    w16(pa(v, P_FORMAT), 0x0000);
    w16(pa(v, P_DELAY), 1);
    w16(pa(v, P_TYPE), 7);
    w32(pa(v, P_RATIO), 0x10000);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.bad_sample_address == 1 && g_rx.counters.dsp.delay_on == 1 &&
              g_rx.counters.dsp.unknown_converter == 1 && out_l(0) == 0,
          "F1 a bad sample address, an unknown converter and an initial delay are counted");
    fresh();
    v = start_voice(5);
    defaults(v);
    w16(pa(v, P_FORMAT), 0x0004);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.unsupported_format == 1 && out_l(0) == 0, "F2 a register-fed format is silent and counted");
    check(g_out_of_range == 0, "F3 no access outside the image");
}

static void test_output(void) {
    fresh();
    const uint32_t v = start_voice(5);
    defaults(v);
    const_data(0x100, 4000, 0x4000);
    set_addresses(v, 0x100, 0x100 + 3999, 0);
    w16(pa(v, P_SLOT0), 0x4000);
    set_flag(v, 1);
    frame();
    check(r16(g_last_arm) == 0 && r16(g_last_arm + 2) == 8192,
          "O1 each pair holds the right sample first, then the left");
    check(g_last_arm >= OUT_BASE && g_last_arm < OUT_BASE + 3 * 0x180 && (g_last_arm % 32) == 0,
          "O2 armed inside the reserved buffers");
    rvlax_set_master_volume(&g_rx, 0x4000);
    frame();
    bool ramp = out_l(0) <= 8192 && out_l(95) == 4096;
    for (uint32_t j = 1; j < 96; j++)
        ramp = ramp && out_l(j) <= out_l(j - 1);
    check(ramp, "HV17a the master volume ramps over one frame");
    frame();
    bool steady = true;
    for (uint32_t j = 0; j < 96; j++)
        steady = steady && out_l(j) == 4096;
    check(steady, "HV17b and then holds");
}

static bool all_l(int32_t value) {
    bool ok = true;
    for (uint32_t j = 0; j < 96; j++)
        ok = ok && out_l(j) == value;
    return ok;
}

static bool all_r(int32_t value) {
    bool ok = true;
    for (uint32_t j = 0; j < 96; j++)
        ok = ok && out_r(j) == value;
    return ok;
}

static bool non_increasing_l(void) {
    bool ok = true;
    for (uint32_t j = 1; j < 96; j++)
        ok = ok && out_l(j) <= out_l(j - 1);
    return ok;
}

static bool non_decreasing_l(void) {
    bool ok = true;
    for (uint32_t j = 1; j < 96; j++)
        ok = ok && out_l(j) >= out_l(j - 1);
    return ok;
}

/** Returns how many recorded guest calls went to function. */
static uint32_t calls_to(uint32_t function) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_call_count && i < CALLS_MAX; i++)
        n += g_calls[i].function == function;
    return n;
}

/** Returns the index of the first recorded call to function at or after from, or -1. */
static int call_index(uint32_t function, uint32_t from) {
    for (uint32_t i = from; i < g_call_count && i < CALLS_MAX; i++)
        if (g_calls[i].function == function)
            return (int)i;
    return -1;
}

/** Returns the index of the last recorded call to function, or -1. */
static int last_call_index(uint32_t function) {
    int found = -1;
    for (uint32_t i = 0; i < g_call_count && i < CALLS_MAX; i++)
        if (g_calls[i].function == function)
            found = (int)i;
    return found;
}

/** Starts a voice playing constant PCM16 data with the given mixer control and one mix slot level set. */
static uint32_t const_voice(uint32_t control, uint32_t slot, uint32_t level, int32_t value) {
    const uint32_t v = start_voice(5);
    defaults(v);
    const_data(0x100, 4000, value);
    set_addresses(v, 0x100, 0x100 + 3999, 0);
    w32(pa(v, P_CONTROL), control);
    w16(pa(v, P_SLOT0 + 4u * slot), level);
    set_flag(v, 1);
    return v;
}

static void lowpass_on(uint32_t v, uint32_t a0, uint32_t b0) {
    w16(pa(v, P_LP_ON), 1);
    w16(pa(v, P_LP_A0), a0);
    w16(pa(v, P_LP_B0), b0);
}

static void biquad_on(uint32_t v, uint32_t b0, uint32_t b1, uint32_t b2, uint32_t a1, uint32_t a2) {
    w16(pa(v, P_BQ_ON), 1);
    w16(pa(v, P_BQ_B0), b0);
    w16(pa(v, P_BQ_B1), b1);
    w16(pa(v, P_BQ_B2), b2);
    w16(pa(v, P_BQ_A1), a1);
    w16(pa(v, P_BQ_A2), a2);
}

static void test_v25_lowpass(void) {
    fresh();
    uint32_t v = const_voice(1, 0, 0x8000, 8000);
    lowpass_on(v, 0x4000, 0x4000);
    frame();
    static const int32_t expected[8] = {4000, 6000, 7000, 7500, 7750, 7875, 7937, 7968};
    bool head = true;
    for (uint32_t j = 0; j < 8; j++)
        head = head && out_l(j) == expected[j];
    check(head, "V25a the low-pass output starts 4000 6000 7000 7500 7750 7875 7937 7968");
    check(out_l(95) == 7999, "V25b it settles at 7999");
    check(s16(dev16(0, P_LP_HIST)) == out_l(95), "V25c the history after the frame is the last output");
    frame();
    check(out_l(0) == 7999 && g_rx.counters.dsp.lowpass_voices == 2, "V25d the next frame continues from the history");

    fresh();
    v = const_voice(1, 0, 0x4000, 8000);
    lowpass_on(v, 0x4000, 0x4000);
    frame();
    check(out_l(0) == 2000 && out_l(1) == 3000 && s16(dev16(0, P_LP_HIST)) == 7999,
          "V25e the mix level applies after the filter and the history keeps the unmixed value");

    fresh();
    v = const_voice(1, 0, 0x8000, 1000);
    lowpass_on(v, 0x8000, 0xE000);
    w16(pa(v, P_LP_ON), 2);
    frame();
    check(out_l(0) == 1000 && out_l(1) == 750 && out_l(2) == 812,
          "V25f a0 is unsigned, b0 is signed and any non-zero on word enables the stage");

    fresh();
    v = const_voice(1, 0, 0x8000, 30000);
    lowpass_on(v, 0xFFFF, 0);
    frame();
    check(all_l(32767) && s16(dev16(0, P_LP_HIST)) == 32767, "V25g the output is clamped");

    fresh();
    v = const_voice(1, 0, 0x8000, 8000);
    w16(pa(v, P_LP_A0), 0x4000);
    w16(pa(v, P_LP_B0), 0x4000);
    w16(pa(v, P_LP_HIST), 1234);
    frame();
    check(all_l(8000) && s16(dev16(0, P_LP_HIST)) == 1234 && g_rx.counters.dsp.lowpass_voices == 0,
          "V25h a stage whose on word is 0 changes nothing and keeps its history");

    fresh();
    v = const_voice(1, 0, 0x8000, 8000);
    lowpass_on(v, 0x4000, 0x4000);
    w16(pa(v, P_RUNNING), 0);
    frame();
    check(s16(dev16(0, P_LP_HIST)) == 0 && g_rx.counters.dsp.lowpass_voices == 0,
          "V25i a stopped voice does not run its filter");

    fresh();
    v = const_voice(1, 0, 0x8000, 8000);
    lowpass_on(v, 0x4000, 0x4000);
    frame();
    w16(pa(v, P_LP_HIST), 5000);
    frame();
    check(out_l(0) == 6500, "V25j a client write of the history word is taken by the byte difference");

    fresh();
    v = const_voice(1, 0, 0x8000, 8000);
    w16(pa(v, P_ENV_LEVEL), 0);
    w16(pa(v, P_ENV_STEP), 0x0100);
    lowpass_on(v, 0x4000, 0x4000);
    frame();
    bool order = true;
    int32_t level = 0;
    int32_t previous = 0;
    for (uint32_t j = 0; j < 96; j++) {
        const int32_t x = (8000 * level) >> 15;
        previous = (0x4000 * x + 0x4000 * previous) >> 15;
        order = order && out_l(j) == previous;
        level += 0x100;
    }
    check(order && out_l(1) == 31, "V25k the filter runs after the envelope");
}

static void test_v26_biquad(void) {
    fresh();
    uint32_t v = const_voice(1, 0, 0x8000, 1234);
    biquad_on(v, 0x4000, 0, 0, 0, 0);
    frame();
    check(all_l(1234) && g_rx.counters.dsp.biquad_voices == 1, "V26a b0 0x4000 passes the signal");
    fresh();
    v = const_voice(1, 0, 0x8000, 1234);
    biquad_on(v, 0x2000, 0, 0, 0, 0);
    frame();
    check(all_l(617), "V26b b0 0x2000 halves it");

    static const int32_t inputs[4] = {8192, 16384, 24576, 8193};
    static const int32_t rounded[4] = {0, 1, 2, 1};
    bool ties = true;
    for (uint32_t i = 0; i < 4; i++) {
        fresh();
        v = const_voice(1, 0, 0x8000, inputs[i]);
        biquad_on(v, 1, 0, 0, 0, 0);
        frame();
        ties = ties && all_l(rounded[i]);
    }
    check(ties, "V26c exact halves round to even and other values to nearest");

    fresh();
    v = const_voice(1, 0, 0x8000, 1000);
    biquad_on(v, 0xC000, 0, 0, 0, 0);
    frame();
    check(all_l(-1000), "V26d the coefficients are signed");
    fresh();
    v = const_voice(1, 0, 0x8000, 30000);
    biquad_on(v, 0x7FFF, 0, 0, 0, 0);
    frame();
    check(all_l(32767) && s16(dev16(0, P_BQ_Y1)) == 32767,
          "V26e the output clamps high and the history holds the clamped value");
    fresh();
    v = const_voice(1, 0, 0x8000, -30000);
    biquad_on(v, 0x7FFF, 0, 0, 0, 0);
    frame();
    check(all_l(-32768) && s16(dev16(0, P_BQ_Y1)) == -32768 && s16(dev16(0, P_BQ_Y2)) == -32768,
          "V26f the output clamps low and the history holds the clamped value");

    fresh();
    v = const_voice(1, 0, 0x8000, 1234);
    biquad_on(v, 0x4000, 0, 0, 0, 0);
    w16(pa(v, P_BQ_ON), 2);
    frame();
    check(all_l(1234) && g_rx.counters.dsp.biquad_voices == 1, "V26g any non-zero on word enables the biquad");
}

/** Runs the biquad of the specification on n inputs: state is x1, x2, y1, y2; coef is b0, b1, b2, a1, a2. */
static void biquad_reference(const int32_t* in, uint32_t n, const int32_t coef[5], int64_t state[4], int32_t* out,
                             uint32_t* ties, uint32_t* clamps) {
    for (uint32_t j = 0; j < n; j++) {
        const int64_t x = in[j];
        const int64_t sum =
            coef[0] * x + coef[1] * state[0] + coef[2] * state[1] + coef[3] * state[2] + coef[4] * state[3];
        const int64_t t = sum * 4;
        const int64_t r = ((t >> 16) & 1) ? 0x8000 : 0x7FFF;
        int64_t y = (t + r) >> 16;
        if ((t & 0xFFFF) == 0x8000)
            (*ties)++;
        if (y > 32767 || y < -32768) {
            (*clamps)++;
            y = y > 32767 ? 32767 : -32768;
        }
        state[1] = state[0];
        state[0] = x;
        state[3] = state[2];
        state[2] = y;
        out[j] = (int32_t)y;
    }
}

/** Writes 192 inputs for two frames at the voice's sample address. */
static void biquad_inputs(const int32_t* in) {
    for (uint32_t j = 0; j < 192; j++)
        pcm16_word(0x100 + j, in[j]);
}

/** Runs two frames of a made-up input through the biquad alone and compares every output and the history words. */
static bool biquad_matches(const int32_t* in, const int32_t coef[5], uint32_t* ties, uint32_t* clamps) {
    fresh();
    const uint32_t v = const_voice(1, 0, 0x8000, 0);
    biquad_inputs(in);
    biquad_on(v, (uint32_t)coef[0], (uint32_t)coef[1], (uint32_t)coef[2], (uint32_t)coef[3], (uint32_t)coef[4]);
    int64_t state[4] = {0, 0, 0, 0};
    int32_t expected[192];
    biquad_reference(in, 192, coef, state, expected, ties, clamps);
    bool same = true;
    frame();
    for (uint32_t j = 0; j < 96; j++)
        same = same && out_l(j) == expected[j];
    same = same && s16(dev16(0, P_BQ_Y1)) == expected[95] && s16(dev16(0, P_BQ_Y2)) == expected[94] &&
           s16(dev16(0, P_BQ_X1)) == in[95] && s16(dev16(0, P_BQ_X2)) == in[94];
    frame();
    for (uint32_t j = 0; j < 96; j++)
        same = same && out_l(j) == expected[96 + j];
    same = same && s16(dev16(0, P_BQ_Y1)) == expected[191] && s16(dev16(0, P_BQ_Y2)) == expected[190] &&
           s16(dev16(0, P_BQ_X1)) == in[191] && s16(dev16(0, P_BQ_X2)) == in[190];
    return same && g_rx.counters.dsp.biquad_voices == 2;
}

static void test_biquad_arithmetic(void) {
    int32_t noise[192];
    uint32_t state = 12345;
    for (uint32_t j = 0; j < 192; j++) {
        state = state * 1103515245u + 12345u;
        noise[j] = (int32_t)((state >> 16) % 24001u) - 12000;
    }
    static const int32_t mixed[5] = {0x2C00, 0x1234, (int16_t)0xF321, 0x0E10, (int16_t)0xF100};
    uint32_t ties = 0;
    uint32_t clamps = 0;
    check(biquad_matches(noise, mixed, &ties, &clamps),
          "V35a all five coefficients and the history match the reference");
    check(clamps == 0, "V35b the made-up case never clamps, so the arithmetic is what is compared");

    static const int32_t single[5] = {0x1000, 0x1000, (int16_t)0xE800, 0x1800, (int16_t)0xE400};
    bool each = true;
    for (uint32_t k = 0; k < 5; k++) {
        int32_t coef[5] = {k == 0 ? 0 : 0x2000, 0, 0, 0, 0};
        coef[k] = single[k];
        each = each && biquad_matches(noise, coef, &ties, &clamps);
    }
    check(each && clamps == 0, "V35c every coefficient on its own, with a plain b0 beside it, matches the reference");

    static const int32_t tie_pattern[8] = {8192, 16384, -16384, -8192, 16384, -16384, 8192, -16384};
    int32_t tie_input[192];
    for (uint32_t j = 0; j < 192; j++)
        tie_input[j] = tie_pattern[j % 8u];
    static const int32_t sum_pair[5] = {1, 1, 0, 0, 0};
    ties = 0;
    clamps = 0;
    check(biquad_matches(tie_input, sum_pair, &ties, &clamps), "V35d exact halves round as the reference says");
    check(ties >= 128 && clamps == 0, "V35e the made-up input produces many exact halves of both signs");

    fresh();
    const uint32_t v = const_voice(1, 0, 0x8000, 0);
    biquad_inputs(noise);
    biquad_on(v, 0x2C00, 0x1234, 0xF321, 0x0E10, 0xF100);
    w16(pa(v, P_BQ_ON), 0);
    w16(pa(v, P_BQ_X1), 111);
    w16(pa(v, P_BQ_Y2), 222);
    frame();
    bool same = true;
    for (uint32_t j = 0; j < 96; j++)
        same = same && out_l(j) == noise[j];
    check(same && g_rx.counters.dsp.biquad_voices == 0 && s16(dev16(0, P_BQ_X1)) == 111 &&
              s16(dev16(0, P_BQ_Y2)) == 222 && s16(dev16(0, P_BQ_X2)) == 0 && s16(dev16(0, P_BQ_Y1)) == 0,
          "V35f with the on word clear the samples and the history words are untouched whatever the coefficients");
}

static void test_v27_biquad_history(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    biquad_on(v, 0, 0x4000, 0, 0, 0);
    set_flag(v, 1);
    frame();
    bool delay = out_l(0) == 0;
    for (uint32_t j = 1; j < 96; j++)
        delay = delay && out_l(j) == (int32_t)(100 * (j - 1));
    check(delay, "V27a b1 delays by one sample");
    check(s16(dev16(0, P_BQ_X1)) == 9500 && s16(dev16(0, P_BQ_X2)) == 9400, "V27b x1 and x2 hold the last two inputs");
    frame();
    check(out_l(0) == 9500 && out_l(1) == 9600, "V27c the next frame continues from the history");

    fresh();
    v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 200, 100);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    biquad_on(v, 0, 0, 0x4000, 0, 0);
    set_flag(v, 1);
    frame();
    check(out_l(0) == 0 && out_l(1) == 0 && out_l(2) == 0 && out_l(3) == 100 && out_l(95) == 9300,
          "V27d b2 delays by two samples");
    frame();
    check(out_l(0) == 9400 && out_l(1) == 9500 && out_l(2) == 9600, "V27d2 x2 and x1 carry over to the next frame");

    fresh();
    v = const_voice(1, 0, 0x8000, 1000);
    biquad_on(v, 0x4000, 0, 0, 0x2000, 0);
    frame();
    check(out_l(0) == 1000 && out_l(1) == 1500 && out_l(2) == 1750 && s16(dev16(0, P_BQ_Y1)) == out_l(95) &&
              s16(dev16(0, P_BQ_Y2)) == out_l(94),
          "V27e a1 feeds back the last output and y1 and y2 are kept");
    frame();
    check(out_l(0) == 2000, "V27e2 y1 carries over to the next frame");

    fresh();
    v = const_voice(1, 0, 0x8000, 1000);
    biquad_on(v, 0x4000, 0, 0, 0, 0x4000);
    frame();
    check(out_l(0) == 1000 && out_l(1) == 1000 && out_l(2) == 2000 && out_l(3) == 2000 && out_l(4) == 3000,
          "V27f a2 feeds back the output before last");

    fresh();
    v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 200, 1);
    set_addresses(v, 0x100, 0x100 + 199, 0);
    biquad_on(v, 0x4000, 0, 0, 0x4000, 0);
    set_flag(v, 1);
    frame();
    check(out_l(94) == 4465 && out_l(95) == 4560, "V27i a running sum builds from the ramp");
    frame();
    check(out_l(0) == 4656, "V27j the next frame starts from y1, the last output, and not from y2");

    fresh();
    v = const_voice(1, 0, 0x8000, 100);
    biquad_on(v, 0x4000, 0, 0, 0, 0x4000);
    frame();
    check(out_l(94) == 4800 && out_l(95) == 4800, "V27f2 the second feedback grows by one input every two samples");
    frame();
    check(out_l(0) == 4900 && out_l(1) == 4900, "V27f3 y1 and y2 carry over to the next frame");

    fresh();
    v = const_voice(1, 0, 0x8000, 1000);
    biquad_on(v, 0x4000, 0, 0, 0xE000, 0);
    frame();
    check(out_l(0) == 1000 && out_l(1) == 500 && out_l(2) == 750, "V27f4 a1 is signed");
    fresh();
    v = const_voice(1, 0, 0x8000, 1000);
    biquad_on(v, 0x4000, 0, 0, 0, 0xC000);
    frame();
    check(out_l(0) == 1000 && out_l(1) == 1000 && out_l(2) == 0 && out_l(3) == 0 && out_l(4) == 1000,
          "V27f5 a2 is signed");

    fresh();
    v = const_voice(1, 0, 0x8000, 20000);
    lowpass_on(v, 0xFFFF, 0);
    biquad_on(v, 0x2000, 0, 0, 0, 0);
    frame();
    check(all_l(16384) && g_rx.counters.dsp.lowpass_voices == 1 && g_rx.counters.dsp.biquad_voices == 1,
          "V27g the biquad runs after the low-pass");
}

/** Registers the three aux test doubles with distinct contexts. */
static void register_aux_all(void) {
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 0x1234);
    rvlax_register_aux(&g_rx, 1, FN_AUX_B, 0x5678);
    rvlax_register_aux(&g_rx, 2, FN_AUX_C, 0x9ABC);
}

static void test_hv16_aux(void) {
    fresh();
    rvlax_register_callback(&g_rx, FN_FRAME_CB);
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 0x1234);
    g_aux_action[0] = AUX_DOUBLE;
    const_voice(0x00010000, 2, 0x4000, 0x4000);
    frame();
    check(g_aux_calls_seen[0] == 1 && g_aux_context[0] == 0x1234, "HV16a aux A is called once with its context");
    check(g_aux_first[0][0] == 8192 && g_aux_last[0][0] == 8192 && g_aux_first[0][1] == 0 && g_aux_first[0][2] == 0,
          "HV16b the first buffer holds 8192 and the other two are silent");
    const uint32_t lowest = OUT_BASE + 3u * 0x180u + 32u;
    check(g_aux_pointer[0][0] >= lowest && g_aux_pointer[0][1] == g_aux_pointer[0][0] + 96u * 4u &&
              g_aux_pointer[0][2] == g_aux_pointer[0][1] + 96u * 4u &&
              g_aux_pointer[0][2] + 96u * 4u <= OUT_BASE + RVLAX_RESERVE_BYTES,
          "HV16c three pointers, 96 x 4 bytes apart, inside the reserved block after the output buffers");
    check((g_aux_pointer[0][0] & 31u) == 0 && (g_aux_pointer[0][1] & 31u) == 0 && (g_aux_pointer[0][2] & 31u) == 0,
          "HV16ca every aux channel buffer is 32-byte aligned");
    check(all_l(16384) && all_r(0), "HV16d the doubled samples return at unity: L = 16384");
    check(g_aux_calls_seen[1] == 0 && g_aux_calls_seen[2] == 0 && g_rx.counters.aux_calls[0] == 1 &&
              g_rx.counters.aux_calls[1] == 0 && calls_to(FN_AUX_A) == 1 && calls_to(FN_AUX_B) == 0 &&
              calls_to(FN_AUX_C) == 0,
          "HV16e the other buses are not called");
    const int callback = call_index(FN_FRAME_CB, 0);
    const int aux = call_index(FN_AUX_A, 0);
    const int arm = last_call_index(FN_INIT_DMA);
    check(callback >= 0 && aux > callback && arm > aux,
          "HV16f the frame callback runs, then aux, then the buffer is armed");

    rvlax_set_aux_volume(&g_rx, 0, 0x4000);
    frame();
    check(non_increasing_l() && out_l(0) < 16384 && out_l(0) > 8192 && out_l(95) == 8192,
          "HV16g the return volume ramps over the frame");
    frame();
    check(all_l(8192), "HV16h and holds: L = 8192");
    rvlax_register_aux(&g_rx, 0, 0, 0);
    frame();
    check(all_l(0) && g_aux_calls_seen[0] == 3, "HV16i after unregistering there is no call and no return");
}

static void test_aux_buses(void) {
    fresh();
    register_aux_all();
    g_aux_action[0] = AUX_DOUBLE;
    g_aux_action[1] = AUX_LEAVE;
    g_aux_action[2] = AUX_NEGATE;
    const uint32_t v = const_voice(0x00010000 | 0x00200000 | 0x04000000, 2, 0x2000, 0x4000);
    w16(pa(v, P_SLOT0 + 4u * 4u), 0x4000);
    w16(pa(v, P_SLOT0 + 4u * 6u), 0x6000);
    frame();
    check(g_aux_first[0][0] == 4096 && g_aux_first[1][0] == 8192 && g_aux_first[2][0] == 12288,
          "HV16j each bus sends its own accumulator");
    check(g_aux_context[0] == 0x1234 && g_aux_context[1] == 0x5678 && g_aux_context[2] == 0x9ABC,
          "HV16k each bus gets its own context");
    check(all_l(2 * 4096 + 8192 - 12288), "HV16l the three returns add up at unity");
    check(g_aux_pointer[0][0] == OUT_BASE + 3u * 0x180u + 32u &&
              g_aux_pointer[1][0] == g_aux_pointer[0][0] + RVLAX_AUX_STRIDE &&
              g_aux_pointer[2][0] == g_aux_pointer[1][0] + RVLAX_AUX_STRIDE,
          "HV16la each bus has its own exchange block after the output buffers");
    check((g_aux_pointer[1][0] & 31u) == 0 && (g_aux_pointer[2][0] & 31u) == 0 && (g_aux_pointer[1][2] & 31u) == 0 &&
              (g_aux_pointer[2][2] & 31u) == 0,
          "HV16lb the buffers of every bus are 32-byte aligned");
    rvlax_set_aux_volume(&g_rx, 1, 0x4000);
    rvlax_set_aux_volume(&g_rx, 2, 0x2000);
    frame();
    frame();
    check(all_l(8192 + 4096 - 3072), "HV16m each bus has its own return volume");
    rvlax_register_aux(&g_rx, 1, 0, 0);
    frame();
    check(all_l(8192 - 3072) && g_aux_calls_seen[1] == 3, "HV16n a bus without a callback is discarded");
    check(g_rx.counters.aux_calls[0] == 4 && g_rx.counters.aux_calls[1] == 3 && g_rx.counters.aux_calls[2] == 4,
          "HV16o calls are counted per bus");
}

static void test_aux_channels(void) {
    fresh();
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 1);
    const uint32_t v = const_voice(0x00010000 | 0x00020000 | 0x00080000, 2, 0x2000, 0x4000);
    w16(pa(v, P_SLOT0 + 4u * 3u), 0x4000);
    w16(pa(v, P_SLOT0 + 4u * 9u), 0x8000);
    frame();
    check(g_aux_first[0][0] == 4096 && g_aux_first[0][1] == 8192 && g_aux_first[0][2] == 16384,
          "HV16p the three buffers hold the left, right and surround accumulators");
    check(all_l(4096) && all_r(8192) && rvlax_accumulator(&g_rx, 0, 2, 0) == 16384 &&
              rvlax_accumulator(&g_rx, 0, 2, 95) == 16384,
          "HV16q the returns go to the matching main channels; stereo mode discards the surround one");
    rvlax_set_mode(&g_rx, 1);
    frame();
    check(all_l(4096 + 16384) && all_r(8192 - 16384), "HV16r the surround return follows the mode rule");
}

static void test_aux_faults(void) {
    fresh();
    rvlax_register_aux(&g_rx, 1, FN_AUX_B, 7);
    g_aux_action[1] = AUX_FAIL;
    const_voice(0x00200000, 4, 0x4000, 0x4000);
    frame();
    check(all_l(0) && g_rx.counters.calls_not_returned == 1 && g_rx.counters.aux_refused[1] == 1 &&
              g_rx.counters.aux_calls[1] == 0,
          "HV16s a callback that does not return is counted and nothing returns");
    frame();
    check(g_aux_calls_seen[1] == 1 && g_rx.aux_callback[1] == 0, "HV16t and it is unregistered");

    fresh();
    rvlax_register_aux(&g_rx, 1, FN_AUX_B, 7);
    g_aux_action[1] = AUX_REPLACE_FAIL;
    const_voice(0x00200000, 4, 0x4000, 0x4000);
    frame();
    check(g_rx.aux_callback[1] == FN_FRAME_CB && g_rx.aux_context[1] == 9,
          "HV16sa a callback replaced while a failing one runs is not unregistered with it");

    fresh();
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 7);
    g_aux_action[0] = AUX_DOUBLE;
    const_voice(0x00010000, 2, 0x4000, 0x4000);
    g_rx.depth = RVLAX_CALL_DEPTH_MAX;
    frame();
    g_rx.depth = 0;
    check(g_aux_calls_seen[0] == 0 && g_rx.counters.aux_refused[0] == 1 && g_rx.counters.depth_refused >= 1 &&
              rvlax_accumulator(&g_rx, 0, 0, 0) == 0 && g_rx.aux_callback[0] == FN_AUX_A,
          "HV16u a call refused by the depth bound brings nothing back and stays registered");
    frame();
    check(g_aux_calls_seen[0] == 1, "HV16v the next frame calls it");

    fresh();
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 7);
    g_aux_action[0] = AUX_UNREGISTER;
    const_voice(0x00010000, 2, 0x4000, 0x4000);
    frame();
    check(all_l(8192) && g_rx.aux_callback[0] == 0,
          "HV16w a callback may unregister itself and its return still counts");
    frame();
    check(g_aux_calls_seen[0] == 1, "HV16x and is not called again");

    fresh();
    register_aux_all();
    g_aux_action[0] = AUX_QUIT;
    const_voice(0x00010000, 2, 0x4000, 0x4000);
    g_call_count = 0;
    frame();
    const int aux = call_index(FN_AUX_A, 0);
    check(!rvlax_is_init(&g_rx) && aux >= 0 && call_index(FN_INIT_DMA, (uint32_t)aux) < 0 && g_aux_calls_seen[1] == 0 &&
              g_aux_calls_seen[2] == 0,
          "HV16y a callback that quits ends the frame: nothing is armed and no other bus is called");

    fresh();
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 7);
    g_aux_action[0] = AUX_DOUBLE;
    const_voice(0x00010000, 2, 0x4000, 0x4000);
    rvlax_set_aux_volume(&g_rx, 0, 0);
    frame();
    check(non_increasing_l() && out_l(0) < 16384 && out_l(0) > 0 && out_l(95) == 0,
          "HV16z the return volume ramps from unity at the start");
    frame();
    check(all_l(0), "HV16za and stays at its value");

    fresh();
    const_voice(0x00010000, 2, 0x4000, 0x4000);
    rvlax_set_aux_volume(&g_rx, 0, 0x4000);
    frame();
    frame();
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 7);
    g_aux_action[0] = AUX_DOUBLE;
    frame();
    check(all_l(8192), "HV16zb the ramp state moves on while no callback is registered");
    rvlax_set_aux_volume(&g_rx, 0, 0);
    frame();
    rvlax_quit(&g_rx);
    rvlax_init(&g_rx);
    check(g_rx.aux_previous[0] == 0x8000 && g_rx.master_previous == 0x8000,
          "HV16zc init puts the ramp start values back to unity");
}

static void test_hv17_master(void) {
    fresh();
    const uint32_t v = const_voice(1, 0, 0x4000, 0x4000);
    (void)v;
    frame();
    check(all_l(8192), "HV17c the level before the change is 8192");
    rvlax_set_master_volume(&g_rx, 0x4000);
    frame();
    check(non_increasing_l() && out_l(0) < 8192 && out_l(0) > 4096 && out_l(95) == 4096,
          "HV17d the next frame ramps from 8192 to 4096 without rising");
    frame();
    check(all_l(4096), "HV17e the following frame is 4096 throughout");
    rvlax_set_master_volume(&g_rx, 0x8000);
    frame();
    check(non_decreasing_l() && out_l(0) > 4096 && out_l(0) < 8192 && out_l(95) == 8192, "HV17f a rise ramps up");
    rvlax_set_master_volume(&g_rx, 0x4000);
    rvlax_set_master_volume(&g_rx, 0x2000);
    frame();
    check(non_increasing_l() && out_l(95) == 2048 && out_l(0) > 6000,
          "HV17g the ramp starts from the last frame's value, not from an intermediate setting");
    rvlax_set_master_volume(&g_rx, 0xC000);
    frame();
    frame();
    check(all_l(12288), "HV17h a volume above unity amplifies");
    rvlax_set_master_volume(&g_rx, 0);
    frame();
    check(out_l(95) == 0 && non_increasing_l(), "HV17i zero ends silent");
    frame();
    check(all_l(0) && all_r(0), "HV17j and stays so");
}

static void test_hv18_mode(void) {
    fresh();
    const_voice(0x00000008, 8, 0x8000, 1000);
    rvlax_set_mode(&g_rx, 1);
    frame();
    check(all_l(1000) && all_r(-1000), "HV18a mode 1: the surround accumulator is added to left and taken from right");
    rvlax_set_mode(&g_rx, 0);
    frame();
    check(all_l(0) && all_r(0), "HV18b mode 0 discards it");
    check(g_rx.counters.mode_frames[0] == 1 && g_rx.counters.mode_frames[1] == 1, "HV18c frames are counted per mode");

    fresh();
    const uint32_t both = const_voice(0x00000001 | 0x00000002 | 0x00000008, 8, 0x8000, 1000);
    w16(pa(both, P_SLOT0 + 4), 0x8000);
    frame();
    check(all_l(1000) && all_r(1000), "HV18d stereo: left and right alone");
    rvlax_set_mode(&g_rx, 2);
    frame();
    check(all_l(2000) && all_r(0) && g_rx.counters.mode_frames[2] == 1,
          "HV18e mode 2 follows the same rule and is counted");
    rvlax_set_mode(&g_rx, 7);
    frame();
    check(all_l(2000) && all_r(0) && g_rx.counters.mode_frames[3] == 1,
          "HV18f an unknown mode follows it too and is counted");

    fresh();
    const_voice(0x00000001 | 0x00000008, 8, 0x8000, 30000);
    rvlax_set_mode(&g_rx, 1);
    rvlax_set_master_volume(&g_rx, 0x4000);
    frame();
    frame();
    check(all_l(30000) && all_r(-15000), "HV18g the sum is scaled by the master volume before it is clamped");
}

static void test_v22_aux_and_mode(void) {
    fresh();
    register_aux_all();
    const uint32_t v = start_voice(5);
    defaults(v);
    const_data(0x100, 4000, 0x4000);
    set_addresses(v, 0x100, 0x100 + 3999, 0);
    w32(pa(v, P_CONTROL), 0x1 | 0x2 | 0x8 | 0x10000 | 0x20000 | 0x80000 | 0x200000 | 0x400000 | 0x1000000 | 0x4000000 |
                              0x8000000 | 0x20000000);
    for (uint32_t k = 0; k < 12; k++)
        w16(pa(v, P_SLOT0 + 4u * k), 0x0800u * (k + 1u));
    for (uint32_t bus = 0; bus < 3; bus++)
        rvlax_set_aux_volume(&g_rx, bus, 0);
    set_flag(v, 1);
    frame();
    frame();
    check(g_aux_first[0][0] == 3072 && g_aux_first[0][1] == 4096 && g_aux_first[0][2] == 10240 &&
              g_aux_first[1][0] == 5120 && g_aux_first[1][1] == 6144 && g_aux_first[1][2] == 11264 &&
              g_aux_first[2][0] == 7168 && g_aux_first[2][1] == 8192 && g_aux_first[2][2] == 12288,
          "V22d the aux accumulators reach the callbacks: 1024 k in the slot order");
    check(rvlax_accumulator(&g_rx, 0, 0, 0) == 1024 && rvlax_accumulator(&g_rx, 0, 1, 0) == 2048 &&
              rvlax_accumulator(&g_rx, 0, 2, 0) == 9216,
          "V22e the main accumulators hold 1024, 2048 and 9216");
    check(all_l(1024) && all_r(2048), "V22f stereo mode: the main surround value is not heard");
    rvlax_set_mode(&g_rx, 1);
    frame();
    check(all_l(1024 + 9216) && all_r(2048 - 9216), "V22g the main surround value follows the mode rule");
}

static void test_aux_saturation_and_nesting(void) {
    fresh();
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 7);
    g_aux_action[0] = AUX_HUGE;
    const_voice(0x00000001 | 0x00010000, 2, 0x4000, 0x4000);
    frame();
    check(rvlax_accumulator(&g_rx, 0, 0, 0) == INT32_MAX && rvlax_accumulator(&g_rx, 0, 0, 95) == INT32_MAX &&
              all_l(32767),
          "HV16zd an aux return that overflows the accumulator saturates high");

    fresh();
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 7);
    g_aux_action[0] = AUX_TINY;
    const_voice(0x00000001 | 0x00010000, 2, 0x4000, -30000);
    frame();
    check(rvlax_accumulator(&g_rx, 0, 0, 0) == INT32_MIN && all_l(-32768),
          "HV16ze an aux return that overflows the accumulator saturates low");

    fresh();
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 7);
    g_aux_action[0] = AUX_REENTER;
    const_voice(0x00010000, 2, 0x4000, 0x4000);
    g_call_count = 0;
    frame();
    check(g_rx.counters.nested_frames_refused == 1 && g_rx.counters.frames == 1 && calls_to(FN_INIT_DMA) == 1 &&
              calls_to(FN_AUX_A) == 1 && all_l(8192),
          "HV16zf a frame entered from a callback is refused and the frame in progress completes once");
    g_aux_action[0] = AUX_LEAVE;
    frame();
    check(g_rx.counters.frames == 2 && g_rx.counters.nested_frames_refused == 1,
          "HV16zg and the next frame runs normally");

    fresh();
    rvlax_register_aux(&g_rx, 0, FN_AUX_A, 7);
    w32(OUT_BASE + 3u * 0x180u + 12u, 0xFFFFFFFFu);
    const_voice(0x00010000, 2, 0x4000, 0x4000);
    frame();
    check(r32(OUT_BASE + 3u * 0x180u + 12u) == 0, "HV16zh the unused fourth pointer slot is written as 0");
}

static int32_t remote_value(uint32_t index) {
    return s16(r16(SCRATCH + 2u * index));
}

static uint32_t remote_read(uint32_t channel, uint32_t count) {
    memset(&g_image[SCRATCH - IMAGE_BASE], 0x77, 2u * 200u);
    return rvlax_remote_get(&g_rx, channel, SCRATCH, count);
}

static bool remote_near(uint32_t channel, uint32_t count, int32_t value, int32_t tolerance) {
    bool ok = remote_read(channel, count) == count;
    for (uint32_t i = 0; ok && i < count; i++)
        ok = abs(remote_value(i) - value) <= tolerance;
    return ok;
}

static bool remote_all(uint32_t channel, uint32_t count, int32_t value) {
    return remote_near(channel, count, value, 0);
}

/** Sets up a PCM16 voice with constant data, the Remote path on and its history preset to the data value. */
static uint32_t setup_remote(int32_t value, uint32_t control, uint32_t level) {
    const uint32_t v = start_voice(5);
    defaults(v);
    const_data(0x100, 600, value);
    set_addresses(v, 0x100, 0x100 + 599, 0);
    w16(pa(v, P_REMOTE_ON), 1);
    w16(pa(v, P_REMOTE_CONTROL), control);
    for (uint32_t slot = 0; slot < 8; slot++)
        w16(pa(v, P_REMOTE_SLOTS + 4u * slot), level);
    for (uint32_t i = 0; i < 4; i++)
        w16(pa(v, P_REMOTE_INPUTS + 2u * i), (uint32_t)value);
    set_flag(v, 1);
    return v;
}

static void test_v32_remote_output(void) {
    fresh();
    uint32_t v = setup_remote(1000, 0x0001, 0x8000);
    frame();
    check(rvlax_remote_left(&g_rx) == 18 && remote_near(0, 18, 1000, 2),
          "V32a the Remote main 0 channel carries the voice");
    const int32_t eighteenth = remote_value(17);
    check(dev16(0, P_REMOTE_FRAC) == 0xFFFAu, "V32b the Remote position fraction is 0xFFFA after one frame");
    check(s16(dev16(0, P_REMOTE_LASTOUT)) == eighteenth, "V32c the Remote last output is the 18th value");
    check(remote_all(1, 18, 0) && remote_all(2, 18, 0) && remote_all(3, 18, 0),
          "V32d the other Remote channels stay silent");
    rvlax_remote_advance(&g_rx, 18);
    frame();
    check(remote_near(0, 18, 1000, 2) && dev16(0, P_REMOTE_FRAC) == 0xFFF4u,
          "V32e the second frame keeps the values and the fraction is 0xFFF4");
    rvlax_remote_advance(&g_rx, 18);
    frame();
    check(remote_near(0, 18, 1000, 2) && dev16(0, P_REMOTE_FRAC) == 0xFFEEu,
          "V32f the third frame keeps the values and the fraction drops by six again");
    check(dev16(0, P_REMOTE_INPUTS + 6u) == 1000, "V32g the last Remote input is stored");
    bool main_ok = true;
    for (uint32_t j = 0; j < 96; j++)
        main_ok = main_ok && out_l(j) == 1000;
    check(main_ok, "V32h the main output is untouched by the Remote path");
    check(g_rx.counters.dsp.remote_voices == 3, "V32i the Remote path is counted per voice-frame");

    fresh();
    v = setup_remote(1000, 0x0001, 0x8000);
    w16(pa(v, P_REMOTE_ON), 0);
    frame();
    check(remote_all(0, 18, 0) && dev16(0, P_REMOTE_FRAC) == 0 && g_rx.counters.dsp.remote_voices == 0,
          "V32j a voice with the Remote path off adds nothing and keeps its Remote state");
    fresh();
    v = setup_remote(1000, 0x0001, 0x8000);
    w16(pa(v, P_RUNNING), 2);
    frame();
    check(remote_all(0, 18, 0) && g_rx.counters.dsp.remote_voices == 0, "V32k a stopped voice adds nothing");
}

static void test_v33_remote_routing(void) {
    fresh();
    uint32_t v = setup_remote(0x4000, 0x8000, 0);
    w16(pa(v, P_REMOTE_SLOTS + 28u + 2u), 0x0400);
    frame();
    check(remote_all(0, 18, 0) && remote_all(1, 18, 0) && remote_all(2, 18, 0) && remote_all(3, 18, 0),
          "V33a the Remote aux accumulators reach no output");
    check(dev16(0, P_REMOTE_SLOTS + 28u) == 0x4800u, "V33b the Remote aux 3 level steps once per Remote sample");
    check(s16(dev16(0, P_REMOTE_LASTOUT + 14u)) == 8704, "V33c the last-output word of aux 3 is word 7");
    check(rvlax_remote_accumulator(&g_rx, 7, 17) == 8704 && rvlax_remote_accumulator(&g_rx, 7, 0) == 0,
          "V33d the Remote aux 3 accumulator holds the ramped values");
    int32_t with_remote[96];
    for (uint32_t j = 0; j < 96; j++)
        with_remote[j] = out_l(j);
    fresh();
    v = setup_remote(0x4000, 0x8000, 0);
    w16(pa(v, P_REMOTE_ON), 0);
    frame();
    bool same = true;
    for (uint32_t j = 0; j < 96; j++)
        same = same && out_l(j) == with_remote[j] && with_remote[j] == 0x4000;
    check(same, "V33e the main mix equals the same voice with the Remote path off");

    fresh();
    v = setup_remote(1000, 0x0100, 0x8000);
    frame();
    check(remote_near(2, 18, 1000, 2) && remote_all(0, 18, 0) && remote_all(1, 18, 0) && remote_all(3, 18, 0),
          "V33f field 4 of the control is Remote main 2");
    check(s16(dev16(0, P_REMOTE_LASTOUT + 4u)) == rvlax_remote_accumulator(&g_rx, 4, 17),
          "V33g Remote main 2 writes last-output word 2");
    fresh();
    v = setup_remote(1000, 0x0040, 0x8000);
    frame();
    check(remote_all(0, 18, 0) && remote_all(1, 18, 0) && remote_all(2, 18, 0) && remote_all(3, 18, 0) &&
              rvlax_remote_accumulator(&g_rx, 3, 17) > 990 && rvlax_remote_accumulator(&g_rx, 2, 17) == 0 &&
              s16(dev16(0, P_REMOTE_LASTOUT + 10u)) > 990 && s16(dev16(0, P_REMOTE_LASTOUT + 4u)) == 0,
          "V33h field 3 is Remote aux 1, accumulator 3, last-output word 5");
}

static void test_remote_ramp_bit(void) {
    fresh();
    uint32_t v = setup_remote(1000, 0x0003, 0x0000);
    w16(pa(v, P_REMOTE_SLOTS + 2u), 0x0100);
    frame();
    check(remote_read(0, 18) == 18 && remote_value(0) == 0 && remote_value(17) >= 128 && remote_value(17) <= 135 &&
              dev16(0, P_REMOTE_SLOTS) == 0x1200u,
          "V33i a field with bit 1 set steps the level once per Remote sample");
    fresh();
    v = setup_remote(1000, 0x0001, 0x8000);
    w16(pa(v, P_REMOTE_SLOTS + 2u), 0x0100);
    frame();
    check(dev16(0, P_REMOTE_SLOTS) == 0x8000u && remote_near(0, 18, 1000, 2),
          "V33j a field without bit 1 keeps its level");
    fresh();
    v = setup_remote(1000, 0x0001, 0x8000);
    w16(pa(v, P_REMOTE_SLOTS + 4u), 0x1234);
    w16(pa(v, P_REMOTE_SLOTS + 4u + 2u), 0x0100);
    frame();
    check(dev16(0, P_REMOTE_SLOTS + 4u) == 0x1234u && dev16(0, P_REMOTE_LASTOUT + 10u) == 0 &&
              dev16(0, P_REMOTE_LASTOUT + 2u) == 0,
          "V33k a slot that the control disables is not written");
    fresh();
    v = setup_remote(1000, 0x0001, 0x4000);
    frame();
    check(remote_near(0, 18, 500, 2), "V33l the Remote level scales the samples");
}

static void test_v34_remote_filter(void) {
    fresh();
    uint32_t v = setup_remote(1000, 0x0001, 0x8000);
    w16(pa(v, P_REMOTE_FILTER), 1);
    w16(pa(v, P_REMOTE_FILTER + 4u), 0x4000);
    w16(pa(v, P_REMOTE_FILTER + 6u), 0x4000);
    frame();
    bool main_ok = true;
    for (uint32_t j = 0; j < 96; j++)
        main_ok = main_ok && out_l(j) == 1000;
    remote_read(0, 18);
    bool below = remote_value(0) < 950 && remote_value(17) >= 997 && remote_value(17) <= 1002;
    for (uint32_t i = 0; i < 18; i++)
        below = below && remote_value(i) <= 1002;
    check(main_ok && below, "V34a the Remote low-pass settles from below and the main output is unfiltered");
    check(dev16(0, P_REMOTE_FILTER + 2u) == 999 && g_rx.counters.dsp.remote_lowpass == 1 &&
              g_rx.counters.dsp.remote_biquad == 0,
          "V34b the low-pass history is in the Remote filter block and the mode is counted");

    fresh();
    v = setup_remote(1234, 0x0001, 0x8000);
    w16(pa(v, P_REMOTE_FILTER), 7);
    w16(pa(v, P_REMOTE_FILTER + 4u), 0x4000);
    w16(pa(v, P_REMOTE_FILTER + 6u), 0x4000);
    frame();
    check(g_rx.counters.dsp.remote_lowpass == 1 && remote_read(0, 18) == 18 && remote_value(0) < 1100 &&
              remote_value(17) >= 1228 && remote_value(17) <= 1236,
          "V34c any mode other than 2 is the low-pass");

    fresh();
    v = setup_remote(1234, 0x0001, 0x8000);
    w16(pa(v, P_REMOTE_FILTER), 2);
    w16(pa(v, P_REMOTE_FILTER + 10u), 0x4000);
    frame();
    check(remote_near(0, 18, 1234, 2) && g_rx.counters.dsp.remote_biquad == 1 &&
              g_rx.counters.dsp.remote_lowpass == 0 && dev16(0, P_REMOTE_FILTER + 2u) == 1234,
          "V34d mode 2 runs the biquad: pass-through, input history stored");
    bool main_same = true;
    for (uint32_t j = 0; j < 96; j++)
        main_same = main_same && out_l(j) == 1234;
    check(main_same, "V34e the Remote biquad does not touch the main output");

    int32_t plain[18];
    int32_t delayed[18];
    for (uint32_t run = 0; run < 2; run++) {
        fresh();
        v = setup_remote(0, 0x0001, 0x8000);
        ramp_data(0x100, 600, 10);
        if (run == 1) {
            w16(pa(v, P_REMOTE_FILTER), 2);
            w16(pa(v, P_REMOTE_FILTER + 12u), 0x4000);
        }
        frame();
        remote_read(0, 18);
        for (uint32_t i = 0; i < 18; i++)
            (run ? delayed : plain)[i] = remote_value(i);
        if (run == 0)
            check(dev16(0, P_REMOTE_INPUTS + 6u) == 940 && dev16(0, P_REMOTE_INPUTS + 4u) == 930,
                  "V32m the last four Remote inputs are the newest consumed samples");
    }
    bool lag = true;
    for (uint32_t i = 0; i < 18; i++)
        lag = lag && plain[i] - delayed[i] >= 8 && plain[i] - delayed[i] <= 12;
    check(lag, "V34f the biquad's second coefficient is the one-sample delay (a ramp lags by one input step)");
}

static void test_hv19_remote_store(void) {
    fresh();
    check(rvlax_remote_left(&g_rx) == 0 && rvlax_remote_get(&g_rx, 0, SCRATCH, 10) == 0, "HV19a empty after init");
    uint32_t v = setup_remote(1000, 0x0001, 0x8000);
    frame();
    frame();
    check(rvlax_remote_left(&g_rx) == 36, "HV19b two frames leave 36 samples");
    check(remote_near(0, 10, 1000, 2) && rvlax_remote_left(&g_rx) == 36,
          "HV19c get returns 10 values near 1000 and consumes nothing");
    check(remote_all(1, 10, 0), "HV19d another channel gives zeros");
    check(rvlax_remote_get(&g_rx, 4, SCRATCH, 10) == 0, "HV19e a fifth channel returns 0");
    check(rvlax_remote_advance(&g_rx, 30) == 30 && rvlax_remote_left(&g_rx) == 6, "HV19f advance 30 leaves 6");
    check(rvlax_remote_advance(&g_rx, 30) == 6 && rvlax_remote_left(&g_rx) == 0, "HV19g the next advance returns 6");
    (void)v;
}

static void test_hv20_remote_overflow(void) {
    fresh();
    const uint32_t v = start_voice(5);
    defaults(v);
    ramp_data(0x100, 1400, 10);
    set_addresses(v, 0x100, 0x100 + 1399, 0);
    w16(pa(v, P_REMOTE_ON), 1);
    w16(pa(v, P_REMOTE_CONTROL), 0x0001);
    w16(pa(v, P_REMOTE_SLOTS), 0x8000);
    set_flag(v, 1);
    const uint32_t frames = RVLAX_REMOTE_CAPACITY / 18u + 3u;
    int32_t produced[20 * 18];
    for (uint32_t f = 0; f < frames; f++) {
        frame();
        for (uint32_t j = 0; j < 18; j++)
            produced[f * 18u + j] = rvlax_remote_accumulator(&g_rx, 0, j);
    }
    check(rvlax_remote_left(&g_rx) == RVLAX_REMOTE_CAPACITY, "HV20a the store holds exactly its capacity");
    bool newest = remote_read(0, RVLAX_REMOTE_CAPACITY) == RVLAX_REMOTE_CAPACITY;
    for (uint32_t i = 0; newest && i < RVLAX_REMOTE_CAPACITY; i++)
        newest = remote_value(i) == produced[frames * 18u - RVLAX_REMOTE_CAPACITY + i];
    check(newest && produced[frames * 18u - 1u] > produced[0] + 1000, "HV20b the samples read are the newest ones");
}

static void test_remote_depop(void) {
    fresh();
    uint32_t v = setup_remote(0x4000, 0x0001, 0x8000);
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    frame();
    check(rvlax_remote_accumulator(&g_rx, 0, 0) == 16384 && rvlax_remote_accumulator(&g_rx, 0, 1) == 16384 - 171 &&
              rvlax_remote_accumulator(&g_rx, 0, 17) == 16384 - 17 * 171 &&
              rvlax_remote_depop_value(&g_rx, 0) == 16384 - 18 * 171,
          "HVR1 a client stop fades the Remote output at 171 per sample");
    check(dev16(0, P_REMOTE_LASTOUT) == 0 && rvlax_remote_accumulator(&g_rx, 2, 0) == 0,
          "HVR2 the last outputs are cleared");
    uint32_t frames = 1;
    bool monotone = true;
    int32_t before = rvlax_remote_depop_value(&g_rx, 0);
    while (rvlax_remote_depop_value(&g_rx, 0) != 0 && frames < 100) {
        frame();
        frames++;
        monotone = monotone && rvlax_remote_depop_value(&g_rx, 0) <= before && rvlax_remote_depop_value(&g_rx, 0) >= 0;
        before = rvlax_remote_depop_value(&g_rx, 0);
    }
    check(monotone && frames * 18u > 18u && frames * 18u < 600u,
          "HVR3 the fade is monotone, non-negative, ends and lasts between 3 ms and 100 ms");
    frame();
    check(remote_read(0, 1) == 1 && rvlax_remote_accumulator(&g_rx, 0, 17) == 0, "HVR4 the fade stays at zero");

    fresh();
    v = setup_remote(0x4000, 0x0001, 0x8000);
    frame();
    rvlax_free(&g_rx, v);
    frame();
    check(rvlax_remote_accumulator(&g_rx, 0, 0) == 16384 && rvlax_remote_depop_value(&g_rx, 0) == 16384 - 18 * 171,
          "HVR5 free fades the Remote output");

    fresh();
    for (uint32_t k = 0; k < 8; k++)
        rvlax_acquire(&g_rx, 5, 0, 0);
    v = voice(0);
    defaults(v);
    const_data(0x100, 600, 0x4000);
    set_addresses(v, 0x100, 0x100 + 599, 0);
    w16(pa(v, P_REMOTE_ON), 1);
    w16(pa(v, P_REMOTE_CONTROL), 0x0001);
    w16(pa(v, P_REMOTE_SLOTS), 0x8000);
    for (uint32_t i = 0; i < 4; i++)
        w16(pa(v, P_REMOTE_INPUTS + 2u * i), 0x4000);
    set_flag(v, 1);
    frame();
    check(rvlax_acquire(&g_rx, 6, 0, 0) == v, "HVR6a the lowest-index voice is stolen");
    frame();
    check(rvlax_remote_accumulator(&g_rx, 0, 0) == 16384, "HVR6b a steal fades the Remote output");

    fresh();
    v = setup_remote(0x4000, 0x5555, 0);
    for (uint32_t slot = 0; slot < 8; slot++)
        w16(pa(v, P_REMOTE_SLOTS + 4u * slot), 0x0800u * (slot + 1u));
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    frame();
    bool slots = true;
    for (uint32_t slot = 0; slot < 8; slot++)
        slots = slots && rvlax_remote_accumulator(&g_rx, slot, 0) == (int32_t)(1024 * (slot + 1u));
    check(slots, "HVR7 every Remote last-output word fades into its own accumulator");
    check(s16(dev16(0, P_REMOTE_LASTOUT)) == 0 && s16(dev16(0, P_REMOTE_LASTOUT + 14u)) == 0,
          "HVR8 a stop clears all eight Remote last outputs");
}

static void test_remote_levels_and_sums(void) {
    fresh();
    uint32_t v = setup_remote(0, 0x0001, 0x4000);
    uint32_t noise = 12345;
    for (uint32_t j = 0; j < 600; j++) {
        noise = noise * 1103515245u + 12345u;
        pcm16_word(0x100 + j, (noise >> 16) & 1u ? 32767 : -32768);
    }
    for (uint32_t i = 0; i < 4; i++)
        w16(pa(v, P_REMOTE_INPUTS + 2u * i), 0x8000);
    for (uint32_t f = 0; f < 6; f++)
        frame();
    remote_read(0, 108);
    int32_t high = -40000;
    int32_t low = 40000;
    for (uint32_t i = 0; i < 108; i++) {
        high = remote_value(i) > high ? remote_value(i) : high;
        low = remote_value(i) < low ? remote_value(i) : low;
    }
    check(high == 16383 && low == -16384,
          "V32l the four-tap overshoot on full-scale noise is clamped before the level");

    fresh();
    v = setup_remote(30000, 0x0001, 0xC000);
    frame();
    check(remote_all(0, 18, 32767) && rvlax_remote_accumulator(&g_rx, 0, 5) == 32767,
          "V33m the Remote mix clamps a level above unity");

    fresh();
    v = setup_remote(20000, 0x0001, 0x8000);
    const uint32_t second = start_voice(5);
    defaults(second);
    const_data(0x800, 600, 20000);
    set_addresses(second, 0x800, 0x800 + 599, 0);
    w16(pa(second, P_REMOTE_ON), 1);
    w16(pa(second, P_REMOTE_CONTROL), 0x0001);
    w16(pa(second, P_REMOTE_SLOTS), 0x8000);
    for (uint32_t i = 0; i < 4; i++)
        w16(pa(second, P_REMOTE_INPUTS + 2u * i), 20000);
    set_flag(second, 1);
    frame();
    bool summed = true;
    for (uint32_t j = 0; j < 18; j++)
        summed = summed && abs(rvlax_remote_accumulator(&g_rx, 0, j) - 40000) <= 4;
    check(summed, "V33n two voices add into one Remote accumulator");
    check(remote_all(0, 18, 32767), "V33o the Remote store clamps the accumulator sum");
    (void)v;
}

static void test_remote_negative_depop_and_init(void) {
    fresh();
    uint32_t v = setup_remote(-16384, 0x0001, 0x8000);
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    frame();
    check(rvlax_remote_accumulator(&g_rx, 0, 0) == -16384 && rvlax_remote_accumulator(&g_rx, 0, 1) == -16384 + 171 &&
              rvlax_remote_depop_value(&g_rx, 0) == -16384 + 18 * 171,
          "HVR9 a negative Remote output fades up towards zero at 171 per sample");
    uint32_t frames = 0;
    bool never_positive = true;
    while (rvlax_remote_depop_value(&g_rx, 0) != 0 && frames < 100) {
        frame();
        frames++;
        never_positive = never_positive && rvlax_remote_depop_value(&g_rx, 0) <= 0;
    }
    check(never_positive && frames < 100, "HVR9b the negative fade ends at zero without crossing it");

    fresh();
    v = setup_remote(0x4000, 0x0001, 0x8000);
    frame();
    w16(pa(v, P_RUNNING), 0);
    set_flag(v, 1);
    frame();
    check(rvlax_remote_depop_value(&g_rx, 0) != 0 && rvlax_remote_accumulator(&g_rx, 0, 0) != 0,
          "HVR10a set-up for init");
    rvlax_quit(&g_rx);
    rvlax_init(&g_rx);
    check(rvlax_remote_depop_value(&g_rx, 0) == 0 && rvlax_remote_accumulator(&g_rx, 0, 0) == 0 &&
              rvlax_remote_left(&g_rx) == 0,
          "HVR10b init clears the Remote depop, accumulators and store");
}

static void test_remote_post_filter_wrap_and_set(void) {
    fresh();
    uint32_t v = setup_remote(1000, 0x0001, 0x8000);
    w16(pa(v, P_LP_ON), 1);
    w16(pa(v, P_LP_A0), 0x4000);
    w16(pa(v, P_LP_B0), 0x4000);
    frame();
    remote_read(0, 18);
    check(out_l(0) == 500 && remote_value(0) < 950 && remote_value(17) >= 997,
          "V32n the Remote path takes the samples after the main filters");

    fresh();
    v = setup_remote(1000, 0x0003, 0x0000);
    w16(pa(v, P_REMOTE_SLOTS), 0xFFF0);
    w16(pa(v, P_REMOTE_SLOTS + 2u), 0x0010);
    frame();
    remote_read(0, 18);
    check(dev16(0, P_REMOTE_SLOTS) == 0x0110u && remote_value(0) > 1900 && remote_value(1) == 0 && remote_value(2) < 10,
          "V33p the Remote level wraps modulo 65536");

    int32_t by_set[2][36];
    for (uint32_t run = 0; run < 2; run++) {
        fresh();
        v = setup_remote(0, 0x0001, 0x8000);
        uint32_t noise = 777;
        for (uint32_t j = 0; j < 600; j++) {
            noise = noise * 1103515245u + 12345u;
            pcm16_word(0x100 + j, ((noise >> 16) & 1u) ? 8000 : -8000);
        }
        w16(pa(v, P_SET), run ? 2u : 0u);
        frame();
        frame();
        remote_read(0, 36);
        for (uint32_t i = 0; i < 36; i++)
            by_set[run][i] = remote_value(i);
    }
    check(memcmp(by_set[0], by_set[1], sizeof(by_set[0])) == 0,
          "V32o the Remote converter uses coefficient set 0 whatever the voice's own set word says");
}

static void test_remote_guest_writes(void) {
    fresh();
    const uint32_t v = setup_remote(1000, 0x5555, 0x8000);
    w16(pa(v, P_REMOTE_FILTER), 1);
    w16(pa(v, P_REMOTE_FILTER + 4u), 0x4000);
    w16(pa(v, P_REMOTE_FILTER + 6u), 0x4000);
    frame();
    uint8_t before[STRIDE];
    memcpy(before, &g_image[v - IMAGE_BASE], STRIDE);
    frame();
    uint8_t after[STRIDE];
    memcpy(after, &g_image[v - IMAGE_BASE], STRIDE);
    uint32_t differing = 0;
    for (uint32_t i = 0; i < STRIDE; i++)
        if (before[i] != after[i] && !(i >= PARAM + P_CUR && i < PARAM + P_CUR + 4u) &&
            !(i >= PARAM + P_ENV_LEVEL && i < PARAM + P_ENV_LEVEL + 2u))
            differing++;
    check(differing == 0 && g_out_of_range == 0,
          "HV8r with the Remote path on only the current address and level reach the guest");
}

int main(void) {
    test_v8_hv8();
    test_hv8_block_path();
    test_hv10_to_hv12();
    test_hv12_restart();
    test_one_shot_hv13();
    test_loop_formats();
    test_adpcm();
    test_adpcm_loops();
    test_adpcm_edges();
    test_linear();
    test_four_tap();
    test_continuation();
    test_envelope_mix();
    test_mapped_bit_restart();
    test_second_stop();
    test_all_destinations();
    test_two_voices_and_idle();
    test_depop();
    test_adpcm_prediction();
    test_pcm_signs();
    test_conversion_continuation();
    test_clamp_and_snapshot();
    test_voice_counts();
    test_pcm_terms();
    test_address_limits();
    test_stream_and_clamps();
    test_ratio_limit();
    test_counters_and_depop_slots();
    test_reacquire();
    test_changed_words_only();
    test_range_edges();
    test_steal_reacquire();
    test_tap_symmetry();
    test_tap_response();
    test_stop_depop_slots_and_bit31();
    test_gain_zero_and_faults();
    test_output();
    test_v25_lowpass();
    test_v26_biquad();
    test_v27_biquad_history();
    test_biquad_arithmetic();
    test_hv16_aux();
    test_aux_buses();
    test_aux_channels();
    test_aux_faults();
    test_hv17_master();
    test_hv18_mode();
    test_v22_aux_and_mode();
    test_aux_saturation_and_nesting();
    test_v32_remote_output();
    test_v33_remote_routing();
    test_remote_ramp_bit();
    test_v34_remote_filter();
    test_hv19_remote_store();
    test_hv20_remote_overflow();
    test_remote_depop();
    test_remote_levels_and_sums();
    test_remote_post_filter_wrap_and_set();
    test_remote_negative_depop_and_init();
    test_remote_guest_writes();
    test_dump();
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("rvlax voice tests passed\n");
    return 0;
}
