// SPDX-License-Identifier: GPL-3.0-or-later
#include "rvlax.h"
#include "rvlax_dsp.h"
#include "rvlax_layout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_BASE 0x80000000u
#define IMAGE_SIZE 0x40000u
#define ARRAY_BASE 0x80010000u
#define STRIDE 0x200u
#define OUT_BASE 0x80020000u
#define SCRATCH 0x80021000u
#define FN_REGISTER 0x80200000u
#define FN_INIT_DMA 0x80200010u
#define FN_START 0x80200020u
#define FN_STOP 0x80200030u
#define FN_FRAME 0x80200040u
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
    RvlaxLayout layout;
    char error[160] = "";
    const bool ok = rvlax_layout_parse(TD_TEXT, &layout, error, sizeof(error));
    if (!ok)
        fprintf(stderr, "descriptor error: %s\n", error);
    check(ok, "the made-up descriptor parses");
    const RvlaxGuest guest = {
        NULL, host_call, host_write16, host_write32, host_read16, host_read32, g_use_block ? host_block : NULL};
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

static int32_t nyquist_gain(uint32_t set, uint32_t phase) {
    const int32_t* t = g_rx.taps[set][phase];
    return abs(t[0] - t[1] + t[2] - t[3]);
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
    check(nyquist_gain(0, 0) < nyquist_gain(1, 0) && nyquist_gain(1, 0) < nyquist_gain(2, 0) &&
              nyquist_gain(0, 32) < nyquist_gain(1, 32) && nyquist_gain(1, 32) < nyquist_gain(2, 32),
          "V18e the sets are ordered narrow to wide");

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
    check(out_l(95) == 9500 && dev32(0, P_CUR) == 0x40000160u && r32(pa(v, P_CUR)) == 0x40000160u,
          "A1 bit 30 of the current address is ignored and kept");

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

static void test_counters_and_depop_slots(void) {
    fresh();
    uint32_t v = start_voice(5);
    defaults(v);
    w16(pa(v, 0xBA), 1);
    w16(pa(v, 0xC2), 1);
    w16(pa(v, 0xD6), 1);
    set_flag(v, 1);
    frame();
    check(g_rx.counters.dsp.lowpass_on == 1 && g_rx.counters.dsp.biquad_on == 1 && g_rx.counters.dsp.remote_on == 1,
          "F4 the stages that are not built yet are counted");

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
    check(g_rx.counters.dsp.bad_sample_address == 1 && dev16(0, P_RUNNING) == 1,
          "A8 a current address with bit 31 set is counted as a bad sample address and never ends");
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
    test_counters_and_depop_slots();
    test_reacquire();
    test_changed_words_only();
    test_range_edges();
    test_steal_reacquire();
    test_tap_symmetry();
    test_stop_depop_slots_and_bit31();
    test_gain_zero_and_faults();
    test_output();
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("rvlax voice tests passed\n");
    return 0;
}
