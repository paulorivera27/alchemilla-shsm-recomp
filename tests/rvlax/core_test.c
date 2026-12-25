// SPDX-License-Identifier: GPL-3.0-or-later
#include "rvlax.h"
#include "rvlax_layout.h"
#include "test_util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_BASE 0x80100000u
#define IMAGE_SIZE 0x20000u
#define ARRAY_BASE IMAGE_BASE
#define STRIDE 0x200u
#define OUT_BASE (IMAGE_BASE + 0x10000u)
#define SCRATCH (IMAGE_BASE + 0x14000u)
#define FN_REGISTER 0x80200000u
#define FN_INIT_DMA 0x80200010u
#define FN_START 0x80200020u
#define FN_STOP 0x80200030u
#define FN_FRAME 0x80200040u
#define PARAM 0x40u
#define CALLS_MAX 256u

/** The made-up descriptor of the tests: 8 voices, stride 0x200, parameter area at 0x40. */
static const char* const TD_TEXT = "# made-up layout\n"
                                   "voice_array_base = 0x80100000\n"
                                   "voice_stride = 0x200\n"
                                   "voice_count = 8\n"
                                   "index_word = 0x04\n"
                                   "context_word = 0x08\n"
                                   "priority_word = 0x24\n"
                                   "callback_word = 0x2C\n"
                                   "flag_word = 0x30\n"
                                   "param_area = 0x40\n"
                                   "param_variant = L3\n";

typedef struct Call {
    uint32_t function;
    uint32_t args[4];
    uint32_t argc;
} Call;

typedef void (*CallHook)(const Call* call);

static uint8_t g_image[IMAGE_SIZE];
static Call g_calls[CALLS_MAX];
static uint32_t g_call_count;
static bool g_call_returns = true;
static CallHook g_call_hook;
static uint32_t g_out_of_range;
static Rvlax g_rx;

/** Returns the image offset of a guest range, or IMAGE_SIZE and counts a fault when it lies outside the image. */
static uint32_t at(uint32_t address, uint32_t size) {
    if (address < IMAGE_BASE || address - IMAGE_BASE > IMAGE_SIZE - size) {
        g_out_of_range++;
        return IMAGE_SIZE;
    }
    return address - IMAGE_BASE;
}

static uint32_t host_read32(void* user, uint32_t address) {
    (void)user;
    const uint32_t o = at(address, 4);
    if (o == IMAGE_SIZE)
        return 0;
    return ((uint32_t)g_image[o] << 24) | ((uint32_t)g_image[o + 1] << 16) | ((uint32_t)g_image[o + 2] << 8) |
           g_image[o + 3];
}

static uint16_t host_read16(void* user, uint32_t address) {
    (void)user;
    const uint32_t o = at(address, 2);
    return o == IMAGE_SIZE ? 0 : (uint16_t)((g_image[o] << 8) | g_image[o + 1]);
}

static void host_write32(void* user, uint32_t address, uint32_t value) {
    (void)user;
    const uint32_t o = at(address, 4);
    if (o == IMAGE_SIZE)
        return;
    g_image[o] = (uint8_t)(value >> 24);
    g_image[o + 1] = (uint8_t)(value >> 16);
    g_image[o + 2] = (uint8_t)(value >> 8);
    g_image[o + 3] = (uint8_t)value;
}

static void host_write16(void* user, uint32_t address, uint16_t value) {
    (void)user;
    const uint32_t o = at(address, 2);
    if (o == IMAGE_SIZE)
        return;
    g_image[o] = (uint8_t)(value >> 8);
    g_image[o + 1] = (uint8_t)value;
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
    if (g_call_hook)
        g_call_hook(&call);
    return g_call_returns;
}

static uint32_t r32(uint32_t address) {
    return host_read32(NULL, address);
}

static uint16_t r16(uint32_t address) {
    return host_read16(NULL, address);
}

static uint32_t voice(uint32_t k) {
    return ARRAY_BASE + k * STRIDE;
}

/** Counts the recorded calls to function. */
static uint32_t calls_to(uint32_t function) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_call_count && i < CALLS_MAX; i++)
        if (g_calls[i].function == function)
            n++;
    return n;
}

static RvlaxLayout parse_td(const char* extra) {
    char text[2048];
    snprintf(text, sizeof(text), "%s%s", TD_TEXT, extra);
    RvlaxLayout layout;
    char error[160] = "";
    const bool ok = rvlax_layout_parse(text, &layout, error, sizeof(error));
    if (!ok)
        fprintf(stderr, "descriptor error: %s\n", error);
    check(ok, "the made-up descriptor parses");
    return layout;
}

/** Resets the memory image and the call log and builds an uninitialised instance on the made-up layout. */
static void fresh(const char* extra) {
    memset(g_image, 0xA5, sizeof(g_image));
    g_call_count = 0;
    g_call_returns = true;
    g_call_hook = NULL;
    g_out_of_range = 0;
    const RvlaxLayout layout = parse_td(extra);
    const RvlaxGuest guest = {NULL, host_call, host_write16, host_write32, host_read16, host_read32, NULL, NULL};
    const RvlaxWiring wiring = {FN_REGISTER, FN_INIT_DMA, FN_START, FN_STOP, FN_FRAME, OUT_BASE};
    rvlax_attach(&g_rx, &guest, &layout, &wiring);
}

/** Initialises a fresh instance and forgets the calls init made. */
static void started(const char* extra) {
    fresh(extra);
    rvlax_init(&g_rx);
    g_call_count = 0;
}

/** Parses text expecting failure and returns whether it failed with a message. */
static bool parse_fails(const char* text) {
    RvlaxLayout layout;
    char error[160] = "";
    const bool ok = rvlax_layout_parse(text, &layout, error, sizeof(error));
    return !ok && error[0];
}

static void test_layout(void) {
    RvlaxLayout l = parse_td("");
    check(l.array_base == 0x80100000u && l.stride == 0x200u && l.count == 8u, "L1 geometry");
    check(l.index_word == 4u && l.context_word == 8u && l.priority_word == 0x24u && l.callback_word == 0x2Cu &&
              l.flag_word == 0x30u && l.param_area == 0x40u,
          "L1 word offsets");
    check(l.reset_flag_word == 0 && l.link_count == 0 && l.internal_count == 0 && l.verified_count == 0, "L1 defaults");

    l = parse_td("reset_flag_word = 0x00A50011  # trailing comment\n"
                 "link_a = 0x1B0\nlink_b = 0x1B4\n"
                 "internal_words = 0x1B8 0x1BC, 0x4A\n"
                 "reset_zero_words = 0x1A0 0x1A2\n"
                 "range_first = FirstName\nrange_last = LastName\n"
                 "verified_names = NameA NameB,NameC\n"
                 "pure_names = P1 P2\npure_addresses = 0x1000 0x2000\n"
                 "init_word_24 = base + i * stride\nsome_future_key = anything at all\n");
    check(l.reset_flag_word == 0xA50011u, "L2 reset flag word");
    check(l.link_count == 2 && l.link_words[0] == 0x1B0u && l.link_words[1] == 0x1B4u, "L2 link words");
    check(l.internal_count == 3 && l.internal_words[2] == 0x4Au, "L2 internal list");
    check(l.reset_zero_count == 2 && l.reset_zero_words[1] == 0x1A2u, "L2 reset list");
    check(!strcmp(l.range_first, "FirstName") && !strcmp(l.range_last, "LastName"), "L2 range names");
    check(l.verified_count == 3 && !strcmp(l.verified_names[2], "NameC"), "L2 verified names");
    check(l.pure_name_count == 2 && !strcmp(l.pure_names[1], "P2"), "L2 pure names");
    check(l.pure_address_count == 2 && l.pure_addresses[1] == 0x2000u, "L2 pure addresses");

    static const char* const required[] = {"voice_array_base", "voice_stride",  "voice_count",  "index_word",
                                           "priority_word",    "callback_word", "context_word", "flag_word",
                                           "param_area",       "param_variant"};
    for (size_t k = 0; k < sizeof(required) / sizeof(required[0]); k++) {
        char without[2048] = "";
        const char* line = TD_TEXT;
        while (*line) {
            const char* end = strchr(line, '\n');
            const size_t length = end ? (size_t)(end - line) + 1u : strlen(line);
            if (strncmp(line, required[k], strlen(required[k])) != 0)
                strncat(without, line, length);
            line += length;
        }
        check(parse_fails(without), "L3 a descriptor without one required key fails");
    }
    char text[2048];
    snprintf(text, sizeof(text), "%sparam_variant = L2\n", TD_TEXT);
    check(parse_fails(text), "L4 other layout variants are refused");
    snprintf(text, sizeof(text), "%svoice_count = twelve\n", TD_TEXT);
    check(parse_fails(text), "L5 a malformed number fails");
    snprintf(text, sizeof(text), "%svoice_count = 0\n", TD_TEXT);
    check(parse_fails(text), "L6 zero voices fail");
    snprintf(text, sizeof(text), "%svoice_count = 257\n", TD_TEXT);
    check(parse_fails(text), "L7 too many voices fail");
    snprintf(text, sizeof(text), "%svoice_stride = 0x100\n", TD_TEXT);
    check(parse_fails(text), "L8 a stride that cannot hold the parameter area fails");
    snprintf(text, sizeof(text), "%svoice_count = 010\n", TD_TEXT);
    check(parse_fails(text), "L5b a number with a leading zero is refused, not read as octal");
    snprintf(text, sizeof(text), "%sflag_word = 0x50\n", TD_TEXT);
    check(parse_fails(text), "L9 a named word inside the parameter area fails");
    snprintf(text, sizeof(text), "%sflag_word = 0x24\n", TD_TEXT);
    check(parse_fails(text), "L10 two named words on one offset fail");
    snprintf(text, sizeof(text), "%slink_a = 0x24\n", TD_TEXT);
    check(parse_fails(text), "L11 a link word on a named word fails");
    snprintf(text, sizeof(text), "%sreset_zero_words = 0x2E\n", TD_TEXT);
    check(parse_fails(text), "L12 a reset word touching a named word fails");
    snprintf(text, sizeof(text), "%sinternal_words = 0x1FE\n", TD_TEXT);
    check(parse_fails(text), "L13 an internal word past the stride fails");
    snprintf(text, sizeof(text), "%svoice_array_base = 0xFFFFFF00\n", TD_TEXT);
    check(parse_fails(text), "L14 an array that wraps fails");
    snprintf(
        text, sizeof(text), "%sverified_names = %s\n", TD_TEXT,
        "n1 n2 n3 n4 n5 n6 n7 n8 n9 n10 n11 n12 n13 n14 n15 n16 n17 n18 n19 n20 n21 n22 n23 n24 n25 n26 n27 n28 n29 "
        "n30 n31 n32 n33 n34 n35 n36 n37 n38 n39 n40 n41 n42 n43 n44 n45 n46 n47 n48 n49 n50 n51 n52 n53 n54 n55 "
        "n56 n57 n58 n59 n60 n61 n62 n63 n64 n65 n66 n67 n68 n69 n70 n71 n72 n73 n74 n75 n76 n77 n78 n79 n80 n81 "
        "n82 n83 n84 n85 n86 n87 n88 n89 n90 n91 n92 n93 n94 n95 n96 n97");
    check(parse_fails(text), "L15 a name list that is too long fails");
    l = parse_td("change_map = 0x1@0x10+2, 0x2@0x14+48 0x2@0x6E+16\n");
    check(l.change_count == 3 && l.change_mask[1] == 2u && l.change_offset[1] == 0x14u && l.change_size[1] == 48u &&
              l.change_mask[2] == 2u && l.change_offset[2] == 0x6Eu,
          "L16 the change map parses, a bit may cover several ranges");
    check(parse_td("").change_count == 0, "L16b no change map by default");
    snprintf(text, sizeof(text), "%schange_map = 0x1@0x10\n", TD_TEXT);
    check(parse_fails(text), "L17 a change map token without a size fails");
    snprintf(text, sizeof(text), "%schange_map = 0@0x10+2\n", TD_TEXT);
    check(parse_fails(text), "L18 a change map entry without a bit fails");
    snprintf(text, sizeof(text), "%schange_map = 0x1@0x120+16\n", TD_TEXT);
    check(parse_fails(text), "L19 a change map range past the parameter area fails");
    snprintf(text, sizeof(text), "%schange_map = 0x1@0x10+0\n", TD_TEXT);
    check(parse_fails(text), "L20 an empty change map range fails");
}

static void test_hv1(void) {
    fresh("");
    rvlax_init(&g_rx);
    check(calls_to(FN_REGISTER) == 1 && g_calls[0].function == FN_REGISTER && g_calls[0].args[0] == FN_FRAME,
          "HV7a init registers the frame function as the DMA callback first");
    check(calls_to(FN_INIT_DMA) == 1 && calls_to(FN_START) == 1, "HV7b init arms one buffer and starts once");
    check(g_calls[1].function == FN_INIT_DMA && g_calls[1].args[0] == OUT_BASE && g_calls[1].args[1] == 0x180u &&
              g_calls[2].function == FN_START,
          "HV7c init order is register, arm, start");
    g_call_count = 0;
    uint32_t got[8];
    for (uint32_t k = 0; k < 8; k++) {
        got[k] = rvlax_acquire(&g_rx, 5, 0x80300000u + k, 0x80400000u + k);
        check(got[k] == voice(k), "HV1a eight acquires return B + k * stride in order");
        check(r32(got[k] + 4) == k, "HV1b index word");
        check(r32(got[k] + 0x24) == 5 && r32(got[k] + 0x2C) == 0x80300000u + k && r32(got[k] + 8) == 0x80400000u + k,
              "HV1c priority, callback and context words");
        check(r16(got[k] + PARAM + 0x10) == 0, "HV1d running word 0");
    }
    check(rvlax_acquire(&g_rx, 5, 1, 2) == 0 && rvlax_acquire(&g_rx, 3, 1, 2) == 0,
          "HV1e equal and lower priority are refused");
    check(g_call_count == 0, "HV1f a refused acquire makes no guest call");
    const uint32_t taken = rvlax_acquire(&g_rx, 6, 0x80300009u, 0x80400009u);
    check(taken == voice(0), "HV1g the lowest-index voice of the lowest priority is taken");
    check(g_call_count == 1 && g_calls[0].function == 0x80300000u && g_calls[0].argc == 1 &&
              g_calls[0].args[0] == taken,
          "HV1h exactly one guest call, to the old callback with the voice");
    check(r32(taken + 0x24) == 6 && r32(taken + 0x2C) == 0x80300009u && r32(taken + 8) == 0x80400009u,
          "HV1i the words now hold the new owner");
    check(g_out_of_range == 0, "HV1j no access outside the image");
}

static void test_hv2(void) {
    started("");
    for (uint32_t k = 0; k < 8; k++)
        rvlax_acquire(&g_rx, 5, 0x80300000u + k, k);
    rvlax_set_priority(&g_rx, voice(2), 1);
    check(r32(voice(2) + 0x24) == 1, "HV2a set priority writes the word");
    g_call_count = 0;
    check(rvlax_acquire(&g_rx, 2, 0x80300100u, 0) == voice(2), "HV2b the lowered voice is the victim");
    check(g_call_count == 1 && g_calls[0].function == 0x80300002u, "HV2c its old callback ran");
    rvlax_free(&g_rx, voice(4));
    check(rvlax_acquire(&g_rx, 1, 0x80300200u, 0) == voice(4), "HV2d the only free voice is returned");
    const uint64_t ignored = g_rx.counters.free_ignored;
    rvlax_free(&g_rx, voice(0) + 0x10);
    check(g_rx.counters.free_ignored == ignored + 1 && g_rx.counters.bad_voice_pointers == 1,
          "HV2e a foreign pointer is a counted no-op");
    rvlax_free(&g_rx, ARRAY_BASE + 8 * STRIDE);
    check(g_rx.counters.bad_voice_pointers == 2, "HV2f a pointer one past the array is foreign");
    rvlax_free(&g_rx, voice(7));
    rvlax_free(&g_rx, voice(7));
    check(g_rx.counters.free_ignored == ignored + 3, "HV2g a second free is a counted no-op");
    rvlax_set_priority(&g_rx, voice(7), 9);
    check(g_rx.counters.priority_ignored == 1, "HV2h set priority on a free voice is a counted no-op");
    rvlax_set_priority(&g_rx, voice(1) + 4, 9);
    check(g_rx.counters.priority_ignored == 2, "HV2i set priority on a foreign pointer is a counted no-op");
}

static void test_hv2_ties(void) {
    started("");
    for (uint32_t k = 0; k < 8; k++)
        rvlax_acquire(&g_rx, 5, 0x80300000u + k, k);
    rvlax_free(&g_rx, voice(3));
    rvlax_free(&g_rx, voice(1));
    check(rvlax_acquire(&g_rx, 5, 0x80300000u + 20, 0) == voice(1), "T1 the lowest-index free voice is returned");
    check(rvlax_acquire(&g_rx, 5, 0x80300000u + 21, 0) == voice(3), "T2 then the next free one");
    rvlax_set_priority(&g_rx, voice(6), 2);
    rvlax_set_priority(&g_rx, voice(4), 2);
    rvlax_set_priority(&g_rx, voice(5), 3);
    g_call_count = 0;
    check(rvlax_acquire(&g_rx, 9, 0x80300000u + 30, 0) == voice(4),
          "T3 the lowest-index voice of the lowest priority is the victim");
    check(g_calls[0].function == 0x80300004u, "T4 the victim's own callback ran");
    check(rvlax_acquire(&g_rx, 9, 0x80300000u + 31, 0) == voice(6),
          "T5 then the next lowest-index voice of that priority");
    check(rvlax_acquire(&g_rx, 9, 0x80300000u + 32, 0) == voice(5), "T6 then the next priority");
}

static void test_hv3(void) {
    started("reset_flag_word = 0x00A50011\nreset_zero_words = 0x1F0 0x1F2\n");
    const uint32_t a = rvlax_acquire(&g_rx, 5, 0, 0);
    check(r32(a + 0x30) == 0xA50011u, "HV3a acquire writes the reset flag word");
    const uint32_t words[] = {0x10, 0x44, 0xBA, 0xC2, 0xD6, 0x114};
    for (uint32_t i = 0; i < 6; i++)
        host_write16(NULL, a + PARAM + words[i], 1);
    host_write16(NULL, a + 0x1F0, 7);
    host_write16(NULL, a + 0x1F2, 7);
    host_write32(NULL, a + 0x30, 0x123);
    rvlax_free(&g_rx, a);
    for (uint32_t i = 0; i < 6; i++)
        check(r16(a + PARAM + words[i]) == 0, "HV3b every optional stage is off after free");
    check(r16(a + 0x1F0) == 0 && r16(a + 0x1F2) == 0, "HV3c the layout's extra reset words are zero after free");
    check(r32(a + 0x30) == 0xA50011u, "HV3d free restores the flag word");
    for (uint32_t i = 0; i < 6; i++)
        host_write16(NULL, a + PARAM + words[i], 1);
    check(rvlax_acquire(&g_rx, 5, 0, 0) == a, "HV3e the voice is acquired again");
    for (uint32_t i = 0; i < 6; i++)
        check(r16(a + PARAM + words[i]) == 0, "HV3f every optional stage is off after acquire");
    host_write16(NULL, a + PARAM + 0x30, 0x77);
    rvlax_free(&g_rx, a);
    check(r16(a + PARAM + 0x30) == 0x77, "HV3g free leaves other parameter words alone");
}

static void test_hv4(void) {
    started("");
    check(rvlax_register_callback(&g_rx, 0x80500001u) == 0, "HV4a first registration returns 0");
    check(rvlax_register_callback(&g_rx, 0x80500002u) == 0x80500001u, "HV4b second returns the first");
    for (int i = 0; i < 3; i++)
        rvlax_frame(&g_rx);
    check(calls_to(0x80500002u) == 3 && calls_to(0x80500001u) == 0, "HV4c three frames call the second callback only");
    for (uint32_t i = 0; i < g_call_count; i++)
        if (g_calls[i].function == 0x80500002u)
            check(g_calls[i].argc == 0, "HV4d the frame callback has no arguments");
    check(g_calls[0].function == 0x80500002u, "HV4e the frame callback runs before the output is armed");
    rvlax_register_aux(&g_rx, 0, 0x80600001u, 0x1234);
    host_write32(NULL, SCRATCH, 0xFFFFFFFFu);
    host_write32(NULL, SCRATCH + 4, 0xFFFFFFFFu);
    rvlax_get_aux(&g_rx, 0, SCRATCH, SCRATCH + 4);
    check(r32(SCRATCH) == 0x80600001u && r32(SCRATCH + 4) == 0x1234, "HV4f the aux getter writes both words");
    rvlax_get_aux(&g_rx, 1, SCRATCH, 0);
    check(r32(SCRATCH) == 0 && r32(SCRATCH + 4) == 0x1234,
          "HV4g an unregistered bus reads 0 and a 0 pointer is skipped");
    rvlax_register_aux(&g_rx, 0, 0, 0);
    rvlax_get_aux(&g_rx, 0, SCRATCH, SCRATCH + 4);
    check(r32(SCRATCH) == 0 && r32(SCRATCH + 4) == 0, "HV4h callback 0 unregisters");
    const uint64_t idle = g_rx.counters.calls_while_idle;
    rvlax_register_aux(&g_rx, 3, 1, 1);
    check(g_rx.aux_callback[0] == 0 && g_rx.counters.bad_arguments == 1 && g_rx.counters.calls_while_idle == idle,
          "HV4i a bus out of range is ignored and counted as a bad argument");
    check(g_out_of_range == 0, "HV4j no access outside the image");
}

static void test_hv5(void) {
    started("");
    rvlax_set_master_volume(&g_rx, 0x1234);
    check(rvlax_get_master_volume(&g_rx) == 0x1234, "HV5a master volume");
    check(rvlax_get_aux_volume(&g_rx, 1) == 0x8000 && rvlax_get_master_volume(&g_rx) != 0 &&
              rvlax_get_aux_volume(&g_rx, 0) == 0x8000 && rvlax_get_aux_volume(&g_rx, 2) == 0x8000,
          "HV5b aux return volumes default to unity");
    rvlax_set_aux_volume(&g_rx, 2, 0x4000);
    check(rvlax_get_aux_volume(&g_rx, 2) == 0x4000 && rvlax_get_aux_volume(&g_rx, 0) == 0x8000,
          "HV5c aux volumes are independent");
    check(rvlax_get_aux_volume(&g_rx, 3) == 0, "HV5d a bus out of range reads 0");
    check(rvlax_get_mode(&g_rx) == 0, "HV5e the mode defaults to 0");
    rvlax_set_mode(&g_rx, 1);
    check(rvlax_get_mode(&g_rx) == 1, "HV5f mode");
    rvlax_set_cycle_limit(&g_rx, 5000);
    check(rvlax_get_cycle_limit(&g_rx) == 5000, "HV5g cycle limit");
    check(rvlax_max_voices(&g_rx) == 8, "HV5h max voices is the descriptor's count");
}

static void test_hv6(void) {
    fresh("");
    check(!rvlax_is_init(&g_rx), "HV6a not initialised before init");
    check(rvlax_acquire(&g_rx, 5, 1, 2) == 0 && rvlax_register_callback(&g_rx, 7) == 0 && rvlax_get_mode(&g_rx) == 0 &&
              rvlax_max_voices(&g_rx) == 0 && rvlax_remote_left(&g_rx) == 0 && rvlax_remote_advance(&g_rx, 5) == 0 &&
              rvlax_remote_get(&g_rx, 0, SCRATCH, 5) == 0,
          "HV6b everything is inert before init");
    rvlax_set_mode(&g_rx, 4);
    rvlax_set_master_volume(&g_rx, 9);
    rvlax_set_cycle_limit(&g_rx, 9);
    rvlax_free(&g_rx, voice(0));
    rvlax_set_priority(&g_rx, voice(0), 3);
    rvlax_register_aux(&g_rx, 0, 1, 1);
    rvlax_set_aux_volume(&g_rx, 0, 1);
    check(g_rx.aux_callback[0] == 0 && g_rx.aux_context[0] == 0 && g_rx.aux_volume[0] == 0,
          "HV6c2 an aux registration or volume before init is ignored");
    rvlax_frame(&g_rx);
    rvlax_quit(&g_rx);
    check(g_call_count == 0, "HV6c a frame or quit before init arms nothing and calls nothing");
    rvlax_init(&g_rx);
    check(rvlax_is_init(&g_rx) && rvlax_get_mode(&g_rx) == 0 && rvlax_get_master_volume(&g_rx) == 0x8000 &&
              rvlax_get_cycle_limit(&g_rx) == 0,
          "HV6d idle stores did not take effect and init applies the defaults");
    const uint32_t a = rvlax_acquire(&g_rx, 5, 0x80300000u, 7);
    rvlax_init(&g_rx);
    check(rvlax_acquire(&g_rx, 5, 0x80300001u, 8) == voice(1),
          "HV6e a second init changes nothing, the voice stays acquired");
    check(a == voice(0), "HV6f the first voice");
    rvlax_register_callback(&g_rx, 0x80500001u);
    g_call_count = 0;
    rvlax_set_mode(&g_rx, 3);
    rvlax_set_master_volume(&g_rx, 0x4321);
    rvlax_set_cycle_limit(&g_rx, 77);
    rvlax_set_aux_volume(&g_rx, 1, 0x1111);
    rvlax_frame(&g_rx);
    check(rvlax_get_mode(&g_rx) == 3 && rvlax_remote_left(&g_rx) == 18,
          "HV6g0 the stores took effect while initialised");
    g_call_count = 0;
    rvlax_quit(&g_rx);
    check(!rvlax_is_init(&g_rx), "HV6g is-init reads false after quit");
    check(rvlax_get_mode(&g_rx) == 0 && rvlax_get_master_volume(&g_rx) == 0 && rvlax_get_cycle_limit(&g_rx) == 0 &&
              rvlax_get_aux_volume(&g_rx, 1) == 0 && rvlax_max_voices(&g_rx) == 0 && rvlax_remote_left(&g_rx) == 0 &&
              rvlax_remote_get(&g_rx, 0, SCRATCH, 5) == 0 && rvlax_remote_advance(&g_rx, 5) == 0,
          "HV6g1 every getter reads 0 after quit");
    check(calls_to(FN_STOP) == 1 && calls_to(FN_REGISTER) == 1 &&
              g_calls[calls_to(FN_STOP) ? 1 : 0].function == FN_REGISTER && g_calls[1].args[0] == 0 &&
              g_call_count == 2,
          "HV6h quit stops the DMA and clears the registration, nothing else");
    check(rvlax_acquire(&g_rx, 5, 1, 2) == 0, "HV6i acquire returns 0 after quit");
    g_call_count = 0;
    rvlax_frame(&g_rx);
    check(g_call_count == 0, "HV6j a frame after quit calls nothing");
    rvlax_init(&g_rx);
    check(rvlax_acquire(&g_rx, 5, 1, 2) == voice(0) && g_rx.frame_callback == 0,
          "HV6k init after quit works and all voices are free again");
    g_call_count = 0;
    rvlax_quit(&g_rx);
    rvlax_quit(&g_rx);
    check(g_call_count == 2, "HV6l a second quit does nothing");
}

static void test_hv7(void) {
    fresh("");
    rvlax_init(&g_rx);
    check(calls_to(FN_INIT_DMA) == 1 && calls_to(FN_START) == 1, "HV7d one arm and one start after init");
    uint32_t first = g_calls[1].args[0];
    g_call_count = 0;
    uint32_t seen[3];
    for (int i = 0; i < 3; i++) {
        rvlax_frame(&g_rx);
        check(g_call_count == (uint32_t)(i + 1) && g_calls[i].function == FN_INIT_DMA && g_calls[i].args[1] == 0x180u,
              "HV7e each frame requests one arm of 0x180");
        seen[i] = g_calls[i].args[0];
        check((seen[i] & 31u) == 0 && seen[i] >= OUT_BASE && seen[i] < OUT_BASE + 3 * 0x180u,
              "HV7f aligned address inside the reserved block");
    }
    check(seen[0] != seen[1] && seen[1] != seen[2] && seen[0] != seen[2],
          "HV7g three consecutive frames use three different buffers");
    check(first == OUT_BASE && seen[0] == OUT_BASE + 0x180u && seen[2] == OUT_BASE,
          "HV7h the rotation walks the three buffers");
    memset(&g_image[OUT_BASE - IMAGE_BASE], 0x5A, 3 * 0x180u);
    g_call_count = 0;
    rvlax_frame(&g_rx);
    const uint32_t armed = g_calls[0].args[0];
    bool silent = true;
    for (uint32_t i = 0; i < 0x180; i++)
        silent = silent && g_image[armed - IMAGE_BASE + i] == 0;
    check(silent, "HV7i the armed buffer holds a silent frame");
    check(g_image[(armed == OUT_BASE ? OUT_BASE + 0x180 : OUT_BASE) - IMAGE_BASE] == 0x5A,
          "HV7j the other buffers are not touched");
    check(g_out_of_range == 0, "HV7k no access outside the image");
}

static void on_acquire_in_drop(const Call* call) {
    if (call->function != 0x80300000u)
        return;
    static bool entered;
    if (entered)
        return;
    entered = true;
    const uint32_t victim = call->args[0];
    check(r32(victim + 0x24) == 5, "R1 the victim still holds its old words during its callback");
    const uint32_t nested = rvlax_acquire(&g_rx, 6, 0x80300111u, 0);
    check(nested != victim, "R2 a nested acquire cannot take the reserved victim");
    const uint64_t ignored = g_rx.counters.free_ignored;
    rvlax_free(&g_rx, victim);
    check(g_rx.counters.free_ignored == ignored + 1, "R3 a nested free of the victim is a counted no-op");
    rvlax_set_priority(&g_rx, victim, 99);
    check(g_rx.counters.priority_ignored == 1, "R4 a nested set priority on the victim is a counted no-op");
    entered = false;
}

static void test_reentrancy(void) {
    started("");
    for (uint32_t k = 0; k < 8; k++)
        rvlax_acquire(&g_rx, k == 0 ? 3 : 5, 0x80300000u + k, k);
    g_rx.voices[0].priority = 5;
    host_write32(NULL, voice(0) + 0x24, 5);
    g_call_hook = on_acquire_in_drop;
    const uint32_t got = rvlax_acquire(&g_rx, 9, 0x80300222u, 0);
    g_call_hook = NULL;
    check(got == voice(0), "R5 the outer acquire still gets its victim");
    check(g_rx.voices[0].state == RVLAX_VOICE_OWNED && g_rx.voices[0].priority == 9,
          "R6 the victim belongs to the outer caller");
}

static uint32_t g_quit_in_callback_calls;

static void quit_in_frame_callback(const Call* call) {
    if (call->function != 0x80500001u)
        return;
    g_quit_in_callback_calls++;
    rvlax_quit(&g_rx);
}

static void test_frame_edge_cases(void) {
    started("");
    rvlax_register_callback(&g_rx, 0x80500001u);
    g_call_returns = false;
    g_call_count = 0;
    rvlax_frame(&g_rx);
    check(g_rx.counters.calls_not_returned >= 1 && g_rx.frame_callback == 0,
          "F1 a frame callback that does not return is counted and unregistered");
    g_call_returns = true;
    g_call_count = 0;
    rvlax_frame(&g_rx);
    check(calls_to(0x80500001u) == 0, "F2 it is not called again");

    started("");
    rvlax_register_callback(&g_rx, 0x80500001u);
    g_quit_in_callback_calls = 0;
    g_call_hook = quit_in_frame_callback;
    g_call_count = 0;
    rvlax_frame(&g_rx);
    g_call_hook = NULL;
    check(!rvlax_is_init(&g_rx) && g_quit_in_callback_calls == 1 && calls_to(FN_INIT_DMA) == 0,
          "F3 a callback that quits AX stops the frame before the output is armed");

    started("");
    g_rx.depth = RVLAX_CALL_DEPTH_MAX;
    g_call_count = 0;
    rvlax_register_callback(&g_rx, 0x80500001u);
    rvlax_frame(&g_rx);
    check(g_rx.counters.depth_refused >= 1 && calls_to(0x80500001u) == 0 && g_rx.frame_callback == 0x80500001u,
          "F4 a call deeper than the bound is refused and counted without unregistering the callback");
    g_rx.depth = 0;
}

static bool g_reinit_in_callback;

static void quit_in_drop_callback(const Call* call) {
    if (call->function != 0x80300000u)
        return;
    rvlax_quit(&g_rx);
    if (g_reinit_in_callback)
        rvlax_init(&g_rx);
}

static void test_epoch(void) {
    for (int reinit = 0; reinit < 2; reinit++) {
        started("");
        for (uint32_t k = 0; k < 8; k++)
            rvlax_acquire(&g_rx, 5, 0x80300000u + k, k);
        g_reinit_in_callback = reinit;
        g_call_hook = quit_in_drop_callback;
        const uint32_t got = rvlax_acquire(&g_rx, 9, 0x80300222u, 0);
        g_call_hook = NULL;
        check(got == 0, "E1 an acquire whose drop callback quit AX returns 0");
        check(rvlax_is_init(&g_rx) == (reinit == 1), "E2 AX is as the callback left it");
        if (reinit)
            check(
                rvlax_acquire(&g_rx, 1, 0, 0) == voice(0) && g_rx.voices[0].priority == 1,
                "E3 after a quit and init inside the callback every voice is free and the stale victim is not claimed");
    }
}

static uint32_t g_quit_on;

static void quit_on_function(const Call* call) {
    if (call->function == g_quit_on)
        rvlax_quit(&g_rx);
}

static void test_init_interrupted(void) {
    fresh("");
    g_quit_on = FN_REGISTER;
    g_call_hook = quit_on_function;
    rvlax_init(&g_rx);
    g_call_hook = NULL;
    check(!rvlax_is_init(&g_rx) && calls_to(FN_INIT_DMA) == 0 && calls_to(FN_START) == 0,
          "E4 an AX quit made while init registers the callback stops init before it arms or starts");
    fresh("");
    g_quit_on = FN_INIT_DMA;
    g_call_hook = quit_on_function;
    rvlax_init(&g_rx);
    g_call_hook = NULL;
    check(!rvlax_is_init(&g_rx) && calls_to(FN_START) == 0,
          "E5 an AX quit made while init arms stops init before it starts");
}

static void test_init_state(void) {
    started("reset_flag_word = 0x00A50011\n");
    check(r32(voice(5) + 0x30) == 0xA50011u, "I1 init writes the reset flag word into every voice");
    check(r32(voice(5) + 4) == 5, "I2 and the index word");
    rvlax_frame(&g_rx);
    rvlax_frame(&g_rx);
    check(rvlax_remote_left(&g_rx) == 36, "I3 the Remote store holds two frames");
    rvlax_quit(&g_rx);
    rvlax_init(&g_rx);
    check(rvlax_remote_left(&g_rx) == 0, "I4 init after quit starts with an empty Remote store");
    check(rvlax_remote_get(&g_rx, 0, SCRATCH, 5) == 0, "I5 and reads nothing");
}

static void test_poison(void) {
    started("link_a = 0x1B0\nlink_b = 0x1B4\ninternal_words = 0x1B8 0x3A\n");
    uint32_t a = voice(3);
    check(r32(a + 0x1B0) == 0 && r32(a + 0x1B4) == 0 && r32(a + 0x1B8) == 0 && r32(a + 0x3A) == 0 && r32(a + 0x3C) == 0,
          "P1 by default the link and internal words are zero");
    check(r32(a + 4) == 3 && r32(a + 0x30) == 0, "P2 the index word is still written");
    fresh("link_a = 0x1B0\nlink_b = 0x1B4\ninternal_words = 0x1B8 0x3A\n");
    rvlax_set_poison(&g_rx, RVLAX_POISON_LINKS);
    rvlax_init(&g_rx);
    check(r32(a + 0x1B0) == 0xDEAD03B0u && r32(a + 0x1B4) == 0xDEAD03B4u && r32(a + 0x1B8) == 0 && r32(a + 4) == 3,
          "P3 poison of the links writes distinct invalid values and nothing else");
    fresh("link_a = 0x1B0\nlink_b = 0x1B4\ninternal_words = 0x1B8 0x3A\n");
    rvlax_set_poison(&g_rx, RVLAX_POISON_INTERNAL);
    rvlax_init(&g_rx);
    check(r32(a + 0x1B0) == 0 && r32(a + 0x1B8) == 0xDEAD03B8u && r16(a + 0x3A) == 0xDEAD && r16(a + 0x3C) == 0x033Au &&
              r32(a + 4) == 3,
          "P4 poison of the internal words writes a 32-bit value at a halfword offset");
}

static void test_remote(void) {
    started("");
    check(rvlax_remote_left(&g_rx) == 0 && rvlax_remote_get(&g_rx, 0, SCRATCH, 10) == 0, "S1 empty after init");
    rvlax_frame(&g_rx);
    rvlax_frame(&g_rx);
    check(rvlax_remote_left(&g_rx) == 36, "S2 each frame produces 18 samples per channel");
    host_write16(NULL, SCRATCH, 0x7777);
    check(rvlax_remote_get(&g_rx, 0, SCRATCH, 10) == 10 && r16(SCRATCH) == 0 && r16(SCRATCH + 18) == 0 &&
              rvlax_remote_left(&g_rx) == 36,
          "S3 get copies without consuming");
    check(rvlax_remote_get(&g_rx, 4, SCRATCH, 10) == 0, "S4 a channel out of range returns 0");
    check(rvlax_remote_get(&g_rx, 3, SCRATCH, 100) == 36, "S5 get is limited to what is left");
    check(rvlax_remote_advance(&g_rx, 30) == 30 && rvlax_remote_left(&g_rx) == 6, "S6 advance consumes");
    check(rvlax_remote_advance(&g_rx, 30) == 6 && rvlax_remote_left(&g_rx) == 0,
          "S7 advance is limited to what is left");
    host_write16(NULL, SCRATCH, 0x7777);
    check(rvlax_remote_get(&g_rx, 0, SCRATCH, 5) == 0 && r16(SCRATCH) == 0x7777,
          "S8 get on an empty store writes nothing");

    for (uint32_t i = 0; i < RVLAX_REMOTE_CAPACITY / 18u + 3u; i++)
        rvlax_frame(&g_rx);
    check(rvlax_remote_left(&g_rx) == RVLAX_REMOTE_CAPACITY, "S9 overflow leaves exactly the capacity");
    check(RVLAX_REMOTE_CAPACITY >= 40 + 4 * 18, "S10 capacity covers the largest request seen plus four frames");
    check(rvlax_remote_get(&g_rx, 1, SCRATCH, 1000) == RVLAX_REMOTE_CAPACITY, "S11 a read returns the capacity");

    started("");
    for (uint32_t i = 0; i < 200; i++) {
        const int16_t samples[RVLAX_REMOTE_CHANNELS] = {(int16_t)i, (int16_t)(1000 + i), (int16_t)(-(int)i), 5};
        rvlax_remote_append(&g_rx, samples);
    }
    check(rvlax_remote_left(&g_rx) == RVLAX_REMOTE_CAPACITY, "S12 appended samples overflow to the capacity");
    rvlax_remote_get(&g_rx, 0, SCRATCH, 2);
    check(r16(SCRATCH) == 200 - RVLAX_REMOTE_CAPACITY && r16(SCRATCH + 2) == 201 - RVLAX_REMOTE_CAPACITY,
          "S13 after an overflow the samples read are the newest ones, oldest first");
    rvlax_remote_get(&g_rx, 1, SCRATCH, 1);
    check(r16(SCRATCH) == 1000 + 200 - RVLAX_REMOTE_CAPACITY, "S14 channels keep their own values");
    rvlax_remote_get(&g_rx, 2, SCRATCH, 1);
    check((int16_t)r16(SCRATCH) == -(int)(200 - RVLAX_REMOTE_CAPACITY), "S15 negative samples are written as s16");
    rvlax_remote_advance(&g_rx, 7);
    rvlax_remote_get(&g_rx, 0, SCRATCH, 3);
    check(r16(SCRATCH) == 200 - RVLAX_REMOTE_CAPACITY + 7 && r16(SCRATCH + 4) == 200 - RVLAX_REMOTE_CAPACITY + 9,
          "S16 advance moves the read position");
    rvlax_remote_get(&g_rx, 3, SCRATCH, 1);
    check(r16(SCRATCH) == 5, "S17 the fourth channel");
}

#define SET_PARAM 0x40u
#define SET_FLAG 0x08u
#define SET_STOP 0x0Cu
#define SET_VOICE (SCRATCH + 0x2000u)
#define SET_SOURCE (SCRATCH + 0x3000u)
#define SET_OUT (SCRATCH + 0x3800u)

/** A made-up descriptor for the setters; the voice used by the tests lies outside its array. */
static const char* const SETTER_TEXT = "voice_array_base = 0x80100000\n"
                                       "voice_stride = 0x200\n"
                                       "voice_count = 8\n"
                                       "index_word = 0x04\n"
                                       "context_word = 0x10\n"
                                       "priority_word = 0x14\n"
                                       "callback_word = 0x18\n"
                                       "flag_word = 0x08\n"
                                       "stop_pending_word = 0x0C\n"
                                       "param_area = 0x40\n"
                                       "param_variant = L3\n";

static const char* const SETTER_MASKS = "setter_flag.AXSetVoiceState = 0x01000000\n"
                                        "setter_flag.AXSetVoiceType = 0x02000000\n"
                                        "setter_flag.AXSetVoiceSrcType = 0x04000000\n"
                                        "setter_flag.AXSetVoiceAddr = 0x00000030\n"
                                        "setter_clear.AXSetVoiceAddr = 0x000000C0\n"
                                        "setter_flag.AXSetVoiceCurrentAddr = 0x08000000\n"
                                        "setter_flag.AXSetVoiceAdpcm = 0x10000000\n"
                                        "setter_flag.AXSetVoiceAdpcmLoop = 0x20000000\n"
                                        "setter_flag.AXSetVoiceSrc = 0x00000100\n"
                                        "setter_clear.AXSetVoiceSrc = 0x00000200\n"
                                        "setter_flag.AXSetVoiceSrcRatio = 0x00000200\n"
                                        "setter_flag.AXSetVoiceLpf = 0x00000400\n"
                                        "setter_flag.AXSetVoiceLpfCoefs = 0x00000800\n"
                                        "setter_flag.AXSetVoiceBiquad = 0x00001000\n"
                                        "setter_flag.AXSetVoiceBiquadCoefs = 0x00002000\n"
                                        "setter_flag.AXSetVoiceRmtOn = 0x00004000\n";

static uint8_t g_expected[IMAGE_SIZE];
static uint32_t g_blocked_lo;
static uint32_t g_blocked_hi;
static uint8_t g_fill;
static uint32_t g_flag_start;

/** Refuses any range that touches the blocked one or leaves the image. */
static bool host_mapped(void* user, uint32_t address, uint32_t size) {
    (void)user;
    if (address < IMAGE_BASE || address - IMAGE_BASE > IMAGE_SIZE - size)
        return false;
    return !(address < g_blocked_hi && g_blocked_lo < address + size);
}

static void expect16(uint32_t address, uint16_t value) {
    g_expected[address - IMAGE_BASE] = (uint8_t)(value >> 8);
    g_expected[address - IMAGE_BASE + 1u] = (uint8_t)value;
}

static void expect32(uint32_t address, uint32_t value) {
    expect16(address, (uint16_t)(value >> 16));
    expect16(address + 2u, (uint16_t)value);
}

static uint32_t param_at(uint32_t offset) {
    return SET_VOICE + SET_PARAM + offset;
}

/** Writes a word into the image and into the expected image, as a precondition of a vector. */
static void preset16(uint32_t address, uint16_t value) {
    host_write16(NULL, address, value);
    expect16(address, value);
}

static void preset32(uint32_t address, uint32_t value) {
    host_write32(NULL, address, value);
    expect32(address, value);
}

/** Fills the image, zeroes the stop-pending word, sets the flag word and takes the image as the expected one. */
static void setter_begin(void) {
    memset(g_image, g_fill, sizeof(g_image));
    host_write32(NULL, SET_VOICE + SET_FLAG, g_flag_start);
    host_write32(NULL, SET_VOICE + SET_STOP, 0);
    memcpy(g_expected, g_image, sizeof(g_image));
    g_blocked_lo = g_blocked_hi = 0;
    memset(&g_rx.counters, 0, sizeof(g_rx.counters));
}

/** Expects the flag word the vector started from, with clear removed and set added. */
static void expect_flag(uint32_t set, uint32_t clear) {
    expect32(SET_VOICE + SET_FLAG, (g_flag_start & ~clear) | set);
}

static void setter_check(const char* what) {
    char text[160];
    snprintf(text, sizeof(text), "%s (fill %02X, flag %08X)", what, g_fill, g_flag_start);
    check(memcmp(g_image, g_expected, sizeof(g_image)) == 0 && g_out_of_range == 0 && g_call_count == 0, text);
}

/** Puts a source structure of halfwords at address in both images. */
static void source_at(uint32_t address, const uint16_t* words, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        preset16(address + 2u * i, words[i]);
}

static void expect_words(uint32_t offset, const uint16_t* words, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        expect16(param_at(offset) + 2u * i, words[i]);
}

/** Builds an uninitialised instance on the setter descriptor with the access check in place. */
static void setter_instance(void) {
    char text[4096];
    snprintf(text, sizeof(text), "%s%s", SETTER_TEXT, SETTER_MASKS);
    RvlaxLayout layout;
    char error[160] = "";
    check(rvlax_layout_parse(text, &layout, error, sizeof(error)), "the setter descriptor parses");
    const RvlaxGuest guest = {NULL, host_call, host_write16, host_write32, host_read16, host_read32, NULL, host_mapped};
    const RvlaxWiring wiring = {FN_REGISTER, FN_INIT_DMA, FN_START, FN_STOP, FN_FRAME, OUT_BASE};
    rvlax_attach(&g_rx, &guest, &layout, &wiring);
    g_call_count = 0;
    g_call_hook = NULL;
    g_out_of_range = 0;
}

static void scalar_vectors(void) {
    setter_begin();
    rvlax_set_voice_type(&g_rx, SET_VOICE, (uint16_t)0x00030007u);
    expect16(param_at(0x12), 0x0007);
    expect_flag(0x02000000u, 0);
    setter_check("T1 type");

    static const struct {
        uint32_t type;
        int words;
        uint16_t first;
        uint16_t second;
    } converters[] = {{0, 1, 2, 0},           {1, 1, 1, 0},           {2, 2, 0, 0},           {3, 2, 0, 1},
                      {4, 2, 0, 2},           {5, 0, 0, 0},           {0x00020002u, 0, 0, 0}, {0x00050001u, 0, 0, 0},
                      {0x00070000u, 0, 0, 0}, {0xFFFFFFFEu, 0, 0, 0}, {0x80000003u, 0, 0, 0}};
    for (size_t i = 0; i < sizeof(converters) / sizeof(converters[0]); i++) {
        setter_begin();
        rvlax_set_voice_src_type(&g_rx, SET_VOICE, converters[i].type);
        if (converters[i].words >= 1)
            expect16(param_at(0x08), converters[i].first);
        if (converters[i].words >= 2)
            expect16(param_at(0x0A), converters[i].second);
        expect_flag(0x04000000u, 0);
        setter_check("T2 converter type");
    }

    setter_begin();
    rvlax_set_voice_current_addr(&g_rx, SET_VOICE, 0xD1ABCDE4u);
    expect32(param_at(0x7A), 0xD1ABCDE4u);
    expect_flag(0x08000000u, 0);
    setter_check("T3 current address");

    setter_begin();
    rvlax_set_voice_rmt_on(&g_rx, SET_VOICE, (uint16_t)0x00C50009u);
    expect16(param_at(0xD6), 0x0009);
    expect_flag(0x00004000u, 0);
    setter_check("T4 Remote on");

    setter_begin();
    rvlax_set_voice_lpf_coefs(&g_rx, SET_VOICE, 0xA001, 0x0BEE);
    expect32(param_at(0xBE), 0xA0010BEEu);
    expect_flag(0x00000800u, 0);
    setter_check("T5 low-pass coefficients");

    static const uint16_t coefs[5] = {0x2001, 0xE002, 0x2003, 0x0004, 0x0005};
    setter_begin();
    rvlax_set_voice_biquad_coefs(&g_rx, SET_VOICE, coefs);
    expect_words(0xCC, coefs, 5);
    expect_flag(0x00002000u, 0);
    setter_check("T6 biquad coefficients");
}

static void address_vectors(void) {
    static const uint16_t formats[] = {0x000A, 0x0019, 0x0000, 0x0009, 0x000B, 0x0018, 0x001A, 0x010A, 0x0A00, 0x1900};
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
        const uint16_t source[8] = {0x0001, formats[i], 0x0011, 0x2233, 0x0044, 0x5566, 0x0077, 0x8899};
        setter_begin();
        source_at(SET_SOURCE, source, 8);
        rvlax_set_voice_addr(&g_rx, SET_VOICE, SET_SOURCE);
        expect_words(0x6E, source, 8);
        if (formats[i] == 0x000A || formats[i] == 0x0019) {
            for (uint32_t offset = 0x7E; offset < 0xA6; offset += 2u)
                expect16(param_at(offset), 0);
            expect16(param_at(0x9E), formats[i] == 0x000A ? 0x0800 : 0x0100);
        }
        expect_flag(0x00000030u, 0x000000C0u);
        setter_check("T7 address block");
    }
}

static void structure_vectors(void) {
    uint16_t adpcm[20];
    for (uint32_t i = 0; i < 20; i++)
        adpcm[i] = (uint16_t)(0xA000u + 3u * i);
    static const uint16_t loop[3] = {0x00C1, 0xD2D3, 0xE4E5};
    static const uint16_t converter[7] = {0x0001, 0x8000, 0x0123, 0xFFF1, 0xFFF2, 0xFFF3, 0xFFF4};
    static const uint16_t lowpass[4] = {0x0001, 0xBEE1, 0x2468, 0x5B97};
    static const uint16_t biquad[10] = {0x0000, 0x0102, 0x0304, 0x0506, 0x0708, 0x1112, 0x1314, 0x1516, 0x1718, 0x191A};
    const struct {
        void (*set)(Rvlax*, uint32_t, uint32_t);
        const uint16_t* words;
        uint32_t count;
        uint32_t offset;
        uint32_t flag;
        uint32_t clear;
    } vectors[] = {{rvlax_set_voice_adpcm, adpcm, 20, 0x7E, 0x10000000u, 0},
                   {rvlax_set_voice_adpcm_loop, loop, 3, 0xB4, 0x20000000u, 0},
                   {rvlax_set_voice_src, converter, 7, 0xA6, 0x00000100u, 0x00000200u},
                   {rvlax_set_voice_lpf, lowpass, 4, 0xBA, 0x00000400u, 0},
                   {rvlax_set_voice_biquad, biquad, 10, 0xC2, 0x00001000u, 0}};
    for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
        setter_begin();
        source_at(SET_SOURCE, vectors[i].words, vectors[i].count);
        vectors[i].set(&g_rx, SET_VOICE, SET_SOURCE);
        expect_words(vectors[i].offset, vectors[i].words, vectors[i].count);
        expect_flag(vectors[i].flag, vectors[i].clear);
        setter_check("T8 structure copy");
    }

    setter_begin();
    rvlax_set_voice_src(&g_rx, SET_VOICE, param_at(0xA6));
    expect_flag(0x00000100u, 0x00000200u);
    setter_check("T9 a voice handed its own block back is unchanged");

    setter_begin();
    for (uint32_t i = 0; i < 7; i++)
        preset16(param_at(0xA4) + 2u * i, converter[i]);
    rvlax_set_voice_src(&g_rx, SET_VOICE, param_at(0xA4));
    expect_words(0xA6, converter, 7);
    expect_flag(0x00000100u, 0x00000200u);
    setter_check("T10 an overlapping source is read before anything is stored");

    setter_begin();
    for (uint32_t i = 0; i < 8; i++)
        preset16(param_at(0x6C) + 2u * i, (uint16_t)(0x0100u + i));
    rvlax_set_voice_addr(&g_rx, SET_VOICE, param_at(0x6C));
    for (uint32_t i = 0; i < 8; i++)
        expect16(param_at(0x6E) + 2u * i, (uint16_t)(0x0100u + i));
    expect_flag(0x00000030u, 0x000000C0u);
    setter_check("T11 an overlapping address structure is read before anything is stored");
}

static void ratio_vectors(void) {
    static const struct {
        float ratio;
        uint32_t fixed;
    } vectors[] = {{0.75f, 0x0000C000u},
                   {2.25f, 0x00024000u},
                   {1.0f + 0x1p-17f, 0x00010000u},
                   {3.0f - 0x1p-18f, 0x0002FFFFu},
                   {-2.5f, 0},
                   {131072.0f, 0xFFFFFFFFu},
                   {65536.0f, 0xFFFFFFFFu},
                   {65536.0f - 0x1p-7f, 0xFFFFFE00u},
                   {32768.5f, 0x80008000u},
                   {0x1p-16f, 1},
                   {0x1p-17f, 0},
                   {0x1p-140f, 0},
                   {-0x1p-20f, 0},
                   {0.0f, 0},
                   {-0.0f, 0},
                   {INFINITY, 0xFFFFFFFFu},
                   {-INFINITY, 0},
                   {NAN, 0xFFFFFFFFu},
                   {-NAN, 0xFFFFFFFFu}};
    for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
        setter_begin();
        rvlax_set_voice_src_ratio(&g_rx, SET_VOICE, vectors[i].ratio);
        expect32(param_at(0xA6), vectors[i].fixed);
        expect_flag(0x00000200u, 0);
        setter_check("T12 ratio");
    }
}

static void state_vectors(void) {
    static const struct {
        uint16_t running;
        uint32_t stop;
        uint32_t argument;
        bool writes;
        bool stops;
    } vectors[] = {{0x0001, 0, 0, true, true},
                   {0x0000, 0x0BADF00Du, 0, false, false},
                   {0x4C21, 0, 0x4C21, false, false},
                   {0x0006, 0x0BADF00Du, 0x00070006u, true, false},
                   {0x0000, 0x0BADF00Du, 0x00030000u, true, false},
                   {0x0000, 0, 0x0006, true, false},
                   {0x9001, 0, 0x9001, false, false},
                   {0x9001, 0x0BADF00Du, 0xFFFF9001u, true, false}};
    for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
        setter_begin();
        preset16(param_at(0x10), vectors[i].running);
        preset32(SET_VOICE + SET_STOP, vectors[i].stop);
        rvlax_set_voice_state(&g_rx, SET_VOICE, vectors[i].argument);
        if (vectors[i].writes) {
            expect16(param_at(0x10), (uint16_t)vectors[i].argument);
            expect_flag(0x01000000u, 0);
        }
        if (vectors[i].stops)
            expect32(SET_VOICE + SET_STOP, 1);
        setter_check("T13 state");
        check(g_rx.counters.setter_calls == 1 && g_rx.counters.setter_bad_pointers == 0, "T13 state call counted");
    }
}

typedef void (*SetterCall)(uint32_t voice, uint32_t source);

static void call_state(uint32_t voice, uint32_t source) {
    (void)source;
    rvlax_set_voice_state(&g_rx, voice, 0);
}
static void call_type(uint32_t voice, uint32_t source) {
    (void)source;
    rvlax_set_voice_type(&g_rx, voice, 1);
}
static void call_src_type(uint32_t voice, uint32_t source) {
    (void)source;
    rvlax_set_voice_src_type(&g_rx, voice, 3);
}
static void call_addr(uint32_t voice, uint32_t source) {
    rvlax_set_voice_addr(&g_rx, voice, source);
}
static void call_current(uint32_t voice, uint32_t source) {
    (void)source;
    rvlax_set_voice_current_addr(&g_rx, voice, 2);
}
static void call_adpcm(uint32_t voice, uint32_t source) {
    rvlax_set_voice_adpcm(&g_rx, voice, source);
}
static void call_adpcm_loop(uint32_t voice, uint32_t source) {
    rvlax_set_voice_adpcm_loop(&g_rx, voice, source);
}
static void call_src(uint32_t voice, uint32_t source) {
    rvlax_set_voice_src(&g_rx, voice, source);
}
static void call_ratio(uint32_t voice, uint32_t source) {
    (void)source;
    rvlax_set_voice_src_ratio(&g_rx, voice, 1.0f);
}
static void call_lpf(uint32_t voice, uint32_t source) {
    rvlax_set_voice_lpf(&g_rx, voice, source);
}
static void call_lpf_coefs(uint32_t voice, uint32_t source) {
    (void)source;
    rvlax_set_voice_lpf_coefs(&g_rx, voice, 1, 2);
}
static void call_biquad(uint32_t voice, uint32_t source) {
    rvlax_set_voice_biquad(&g_rx, voice, source);
}
static void call_biquad_coefs(uint32_t voice, uint32_t source) {
    static const uint16_t coefs[5] = {1, 2, 3, 4, 5};
    (void)source;
    rvlax_set_voice_biquad_coefs(&g_rx, voice, coefs);
}
static void call_rmt_on(uint32_t voice, uint32_t source) {
    (void)source;
    rvlax_set_voice_rmt_on(&g_rx, voice, 1);
}

/** Runs one refused call: nothing may change and it counts as one call with a bad pointer. */
static void refused(SetterCall run, uint32_t source, uint32_t lo, uint32_t hi, const char* what) {
    setter_begin();
    preset16(param_at(0x10), 1);
    g_blocked_lo = lo;
    g_blocked_hi = hi;
    run(SET_VOICE, source);
    setter_check(what);
    check(g_rx.counters.setter_calls == 1 && g_rx.counters.setter_bad_pointers == 1, what);
}

static void access_vectors(void) {
    static const struct {
        SetterCall run;
        uint32_t last_byte;
        uint32_t source_bytes;
    } setters[] = {{call_state, 0x11, 0},        {call_type, 0x13, 0},      {call_src_type, 0x0B, 0},
                   {call_addr, 0x7D, 16},        {call_current, 0x7D, 0},   {call_adpcm, 0xA5, 40},
                   {call_adpcm_loop, 0xB9, 6},   {call_src, 0xB3, 14},      {call_ratio, 0xA9, 0},
                   {call_lpf, 0xC1, 8},          {call_lpf_coefs, 0xC1, 0}, {call_biquad, 0xD5, 20},
                   {call_biquad_coefs, 0xD5, 0}, {call_rmt_on, 0xD7, 0}};
    for (size_t i = 0; i < sizeof(setters) / sizeof(setters[0]); i++) {
        const uint32_t last = param_at(setters[i].last_byte);
        refused(setters[i].run, SET_SOURCE, last, last + 1u, "T14 an inaccessible field refuses the call");
        refused(setters[i].run, SET_SOURCE, SET_VOICE + SET_FLAG + 3u, SET_VOICE + SET_FLAG + 4u,
                "T15 an inaccessible flag word refuses the call");
        if (setters[i].source_bytes)
            refused(setters[i].run, SET_SOURCE, SET_SOURCE + setters[i].source_bytes - 1u,
                    SET_SOURCE + setters[i].source_bytes, "T16 an inaccessible source refuses the call");
        setter_begin();
        setters[i].run(IMAGE_BASE - 0x1000u, SET_SOURCE);
        setter_check("T17 a voice pointer outside memory stores nothing");
        check(g_rx.counters.setter_bad_pointers == 1, "T17 and is counted");
    }

    refused(call_state, 0, SET_VOICE + SET_STOP, SET_VOICE + SET_STOP + 4u,
            "T18 a stop with an inaccessible stop-pending word is refused");
    setter_begin();
    g_blocked_lo = SET_VOICE + SET_STOP;
    g_blocked_hi = g_blocked_lo + 4u;
    preset16(param_at(0x10), 0);
    rvlax_set_voice_state(&g_rx, SET_VOICE, 1);
    expect16(param_at(0x10), 1);
    expect_flag(0x01000000u, 0);
    setter_check("T19 a state other than stop does not need the stop-pending word");
    setter_begin();
    g_blocked_lo = SET_VOICE + SET_FLAG;
    g_blocked_hi = g_blocked_lo + 8u;
    preset16(param_at(0x10), 1);
    rvlax_set_voice_state(&g_rx, SET_VOICE, 1);
    setter_check("T20 an unchanged state needs neither word");
    check(g_rx.counters.setter_bad_pointers == 0, "T20 and is not a bad pointer");

    setter_begin();
    rvlax_set_voice_src_type(&g_rx, SET_VOICE, 9);
    expect_flag(0x04000000u, 0);
    setter_check("T21 a converter type without fields still updates the flag word");

    started("");
    memset(&g_rx.counters, 0, sizeof(g_rx.counters));
    rvlax_set_voice_rmt_on(&g_rx, voice(2), 7);
    check(r16(voice(2) + PARAM + 0xD6) == 7 && g_rx.counters.setter_calls == 1 &&
              g_rx.counters.setter_bad_pointers == 0,
          "T22 without an access check every pointer is accepted");
}

/** The PCM form of the address setter needs the whole range up to the end of the ADPCM state, and no more. */
static void pcm_access_vectors(void) {
    static const uint16_t source[8] = {0x0001, 0x000A, 0x0011, 0x2233, 0x0044, 0x5566, 0x0077, 0x8899};
    setter_begin();
    source_at(SET_SOURCE, source, 8);
    g_blocked_lo = param_at(0xA5);
    g_blocked_hi = g_blocked_lo + 1u;
    rvlax_set_voice_addr(&g_rx, SET_VOICE, SET_SOURCE);
    setter_check("T23 a PCM address block with an inaccessible last byte stores nothing");
    check(g_rx.counters.setter_calls == 1 && g_rx.counters.setter_bad_pointers == 1, "T23 and is counted");

    setter_begin();
    source_at(SET_SOURCE, source, 8);
    g_blocked_lo = param_at(0xA6);
    g_blocked_hi = g_blocked_lo + 1u;
    rvlax_set_voice_addr(&g_rx, SET_VOICE, SET_SOURCE);
    expect_words(0x6E, source, 8);
    for (uint32_t offset = 0x7E; offset < 0xA6; offset += 2u)
        expect16(param_at(offset), 0);
    expect16(param_at(0x9E), 0x0800);
    expect_flag(0x00000030u, 0x000000C0u);
    setter_check("T24 the byte after the PCM range is not needed");
    check(g_rx.counters.setter_bad_pointers == 0, "T24 and nothing is refused");
}

static void test_setters(void) {
    static const uint8_t fills[] = {0x77, 0x00, 0xFF, 0xA5};
    static const uint32_t flags[] = {0, 0xFFFFFFFFu, 0x000000C5u, 0x80000200u, 0x5A5A5A5Au};
    setter_instance();
    for (size_t f = 0; f < sizeof(fills); f++) {
        for (size_t g = 0; g < sizeof(flags) / sizeof(flags[0]); g++) {
            g_fill = fills[f];
            g_flag_start = flags[g];
            scalar_vectors();
            address_vectors();
            structure_vectors();
            ratio_vectors();
            state_vectors();
        }
    }
    g_fill = 0x77;
    g_flag_start = 0;
    access_vectors();
    setter_instance();
    pcm_access_vectors();
}

static void lpf_through_guest(uint16_t freq, uint16_t* a0, uint16_t* b0) {
    setter_begin();
    rvlax_get_lpf_coefs(&g_rx, freq, SET_OUT, SET_OUT + 8u);
    *a0 = r16(SET_OUT);
    *b0 = r16(SET_OUT + 8u);
    expect16(SET_OUT, *a0);
    expect16(SET_OUT + 8u, *b0);
    setter_check("H1 only the two halfwords at the output pointers change");
}

/**
 * Properties that follow from the definition, and a few values computed from the helper's single-precision arithmetic.
 * The value at 63676 differs when the helper is compiled with floating-point contraction.
 */
static void test_lpf_coefs(void) {
    const uint16_t floor_b0 = (uint16_t)floor((3.0 - sqrt(8.0)) * 32768.0);
    uint16_t previous = 0xFFFF;
    uint32_t bad_sum = 0;
    uint32_t bad_order = 0;
    uint32_t bad_range = 0;
    for (uint32_t n = 0; n <= 0xFFFFu; n++) {
        uint16_t a0 = 0;
        uint16_t b0 = 0;
        rvlax_lpf_coefs((uint16_t)n, &a0, &b0);
        bad_sum += (uint16_t)(a0 + b0) != 0x7FFFu;
        bad_range += b0 < floor_b0 || b0 > 32768u;
        if (n <= 16000u) {
            bad_order += b0 > previous;
            previous = b0;
        }
    }
    check(bad_sum == 0, "H2 a0 + b0 is 0x7FFF modulo 2^16 for every input");
    check(bad_order == 0, "H3 b0 never rises from 0 to 16000 Hz");
    check(bad_range == 0, "H4 b0 stays within the range of the filter");

    setter_instance();
    g_fill = 0x77;
    g_flag_start = 0;
    uint16_t a0 = 0;
    uint16_t b0 = 0;
    lpf_through_guest(0, &a0, &b0);
    check(a0 == 0xFFFF && b0 == 0x8000, "H5 cut-off 0");
    lpf_through_guest(8000, &a0, &b0);
    check(b0 == (uint16_t)floor((2.0 - sqrt(3.0)) * 32768.0), "H6 a quarter of the sample rate");
    lpf_through_guest(16000, &a0, &b0);
    check(b0 == floor_b0, "H7 half the sample rate");

    static const struct {
        uint16_t freq;
        uint16_t a0;
        uint16_t b0;
    } computed[] = {{2, 0xFFFF, 0x8000},     {333, 0x0819, 0x77E6},   {9000, 0x6126, 0x1ED9},
                    {11025, 0x65F6, 0x1A09}, {37397, 0x4F93, 0x306C}, {63676, 0x07E2, 0x781D}};
    for (size_t i = 0; i < sizeof(computed) / sizeof(computed[0]); i++) {
        lpf_through_guest(computed[i].freq, &a0, &b0);
        char text[96];
        snprintf(text, sizeof(text), "H8 coefficients computed from the definition at %u", computed[i].freq);
        check(a0 == computed[i].a0 && b0 == computed[i].b0, text);
    }

    setter_begin();
    g_blocked_lo = SET_OUT + 9u;
    g_blocked_hi = g_blocked_lo + 1u;
    rvlax_get_lpf_coefs(&g_rx, 333, SET_OUT, SET_OUT + 8u);
    setter_check("H9 an inaccessible output pointer stores nothing");
    check(g_rx.counters.setter_calls == 1 && g_rx.counters.setter_bad_pointers == 1, "H9 and is counted");
    setter_begin();
    g_blocked_lo = SET_OUT;
    g_blocked_hi = g_blocked_lo + 2u;
    rvlax_get_lpf_coefs(&g_rx, 333, SET_OUT, SET_OUT + 8u);
    setter_check("H10 either output pointer");
}

/** Parses the setter descriptor with extra lines and returns the problem of setter, or NULL. */
static const char* problem_of(const char* extra, uint32_t setter) {
    char text[4096];
    snprintf(text, sizeof(text), "%s%s%s", SETTER_TEXT, SETTER_MASKS, extra);
    static RvlaxLayout layout;
    char error[160] = "";
    if (!rvlax_layout_parse(text, &layout, error, sizeof(error)))
        return "parse failed";
    return rvlax_layout_setter_problem(&layout, setter);
}

static uint32_t listed_count(const RvlaxLayout* layout) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < RVLAX_SETTER_COUNT; i++)
        n += layout->setters[i].listed;
    return n;
}

static void test_setter_layout(void) {
    RvlaxLayout l = parse_td("");
    check(listed_count(&l) == 0 && l.unknown_setter_count == 0 && !l.has_stop_pending_word,
          "N1 without the keys nothing is listed");

    l = parse_td("native_setters = AXSetVoiceType, AXGetLpfCoefs Nonsense\tAXSetVoiceAddr\r\n"
                 "setter_flag.AXSetVoiceType = 0x20\nsetter_clear.AXSetVoiceType = 5\n"
                 "setter_flag.NoSuchSetter = junk\nstop_pending_word = 0x1C0\n");
    check(listed_count(&l) == 3 && l.setters[RVLAX_SETTER_TYPE].listed && l.setters[RVLAX_SETTER_ADDR].listed &&
              l.setters[RVLAX_SETTER_GET_LPF_COEFS].listed,
          "N2 the listed names are marked, whatever the order of the keys");
    check(l.setters[RVLAX_SETTER_TYPE].set == 0x20u && l.setters[RVLAX_SETTER_TYPE].clear == 5u &&
              l.has_stop_pending_word && l.stop_pending_word == 0x1C0u,
          "N3 masks and the stop-pending word are read");
    check(l.unknown_setter_count == 1 && !strcmp(l.unknown_setters[0], "Nonsense"), "N4 an unknown name is kept");

    l = parse_td("native_setters = a b c d e f g h i j "
                 "kkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkk\n");
    check(l.unknown_setter_count == 11 && listed_count(&l) == 0,
          "N5 many unknown names are counted, not a parse error");
    l = parse_td(
        "native_setters = kkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkk\n");
    check(l.unknown_setter_count == 1 && strlen(l.unknown_setters[0]) == RVLAX_NAME_MAX - 1u,
          "N6 an over-long name is cut");
    l = parse_td("native_setters = AXSetVoiceType bogus\nnative_setters = AXSetVoiceAddr\n");
    check(listed_count(&l) == 1 && l.setters[RVLAX_SETTER_ADDR].listed && l.unknown_setter_count == 0,
          "N7 a later list replaces the earlier one");

    uint32_t clean = 0;
    for (uint32_t i = 0; i < RVLAX_SETTER_COUNT; i++)
        clean += problem_of("", i) == NULL;
    check(clean == RVLAX_SETTER_COUNT, "N8 the full descriptor serves every function");
    check(problem_of("setter_flag.AXSetVoiceType = 0\n", RVLAX_SETTER_TYPE) != NULL, "N9 a zero set mask");
    check(problem_of("setter_flag.AXSetVoiceType = 0x1g\n", RVLAX_SETTER_TYPE) != NULL,
          "N10 an unreadable set mask spoils that function");
    check(problem_of("setter_flag.AXSetVoiceType = 0x1g\n", RVLAX_SETTER_ADDR) == NULL, "N11 and no other");
    check(problem_of("setter_flag.AXSetVoiceType = junk\nsetter_flag.AXSetVoiceType = 2\n", RVLAX_SETTER_TYPE) == NULL,
          "N12 a later value replaces an unreadable one");
    check(problem_of("setter_clear.AXSetVoiceType = -1\n", RVLAX_SETTER_TYPE) != NULL, "N13 an unreadable clear mask");
    check(problem_of("setter_clear.AXSetVoiceAddr = 0xD0\n", RVLAX_SETTER_ADDR) != NULL, "N14 overlapping masks");
    check(problem_of("setter_flag.AXGetLpfCoefs = junk\nsetter_clear.AXGetLpfCoefs = junk\n",
                     RVLAX_SETTER_GET_LPF_COEFS) == NULL,
          "N15 AXGetLpfCoefs takes no masks");
    check(problem_of("", RVLAX_SETTER_COUNT) != NULL && rvlax_setter_name(RVLAX_SETTER_COUNT) == NULL,
          "N16 a number outside the table");

    static const char* const bad_stops[] = {
        "stop_pending_word = junk\n",  "stop_pending_word = 0x0E\n", "stop_pending_word = 0x200\n",
        "stop_pending_word = 0x1FE\n", "stop_pending_word = 0x40\n", "stop_pending_word = 0x3C0\n",
        "stop_pending_word = 0x08\n",  "stop_pending_word = 0x04\n", "stop_pending_word = 0x10\n",
        "stop_pending_word = 0x14\n",  "stop_pending_word = 0x18\n", "stop_pending_word = 0x164\n"};
    for (size_t i = 0; i < sizeof(bad_stops) / sizeof(bad_stops[0]); i++) {
        check(problem_of(bad_stops[i], RVLAX_SETTER_STATE) != NULL, bad_stops[i]);
        check(problem_of(bad_stops[i], RVLAX_SETTER_TYPE) == NULL, "N17 only the state setter needs the word");
    }
    check(problem_of("stop_pending_word = 0x168\n", RVLAX_SETTER_STATE) == NULL,
          "N18 the first word after the parameter area is usable");
    char without[4096];
    snprintf(without, sizeof(without), "%s%s", TD_TEXT, SETTER_MASKS);
    char error[160] = "";
    check(rvlax_layout_parse(without, &l, error, sizeof(error)) &&
              rvlax_layout_setter_problem(&l, RVLAX_SETTER_STATE) != NULL &&
              rvlax_layout_setter_problem(&l, RVLAX_SETTER_TYPE) == NULL,
          "N19 a missing stop-pending word spoils the state setter only");
    check(rvlax_layout_parse(TD_TEXT, &l, error, sizeof(error)) &&
              rvlax_layout_setter_problem(&l, RVLAX_SETTER_TYPE) != NULL,
          "N20 a missing set mask");
}

#define STATE_AT_VERSION 16u
#define STATE_AT_VALUES 24u

/** Loads size bytes of a saved state and returns whether they were accepted. */
static bool state_loads(const uint8_t* data, size_t size) {
    StateIo io;
    state_io_load(&io, data, size);
    rvlax_state(&g_rx, &io);
    return state_ok(&io);
}

/** Saves the state into io and returns whether that worked. */
static bool state_saves(StateIo* io) {
    state_io_save(io);
    rvlax_state(&g_rx, io);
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

/** Starts voice k on 16-bit samples in the scratch memory, which hold a ramp. */
static void play_ramp(uint32_t k) {
    for (uint32_t j = 0; j < 1024u; j++)
        host_write16(NULL, SCRATCH + 2u * j, (uint16_t)(20u * j));
    const uint32_t area = voice(k) + PARAM;
    const uint32_t first = (SCRATCH & 0x3FFFFFFFu) / 2u;
    host_write16(NULL, area + RVLAX_PARAM_CONVERTER_TYPE, 2);
    host_write32(NULL, area + RVLAX_PARAM_MIXER_CONTROL, 1);
    host_write16(NULL, area + RVLAX_PARAM_RUNNING, 1);
    host_write16(NULL, area + RVLAX_PARAM_MIX_SLOTS, 0x4000);
    host_write16(NULL, area + RVLAX_PARAM_ENVELOPE_LEVEL, 0x8000);
    host_write16(NULL, area + RVLAX_PARAM_FORMAT, 0x000A);
    host_write16(NULL, area + RVLAX_PARAM_GAIN, 0x0800);
    host_write32(NULL, area + RVLAX_PARAM_END_ADDRESS, first + 1000u);
    host_write32(NULL, area + RVLAX_PARAM_CURRENT_ADDRESS, first);
    host_write32(NULL, voice(k) + 0x30u, 1);
}

/** Runs four frames, freeing voice k after the second, and copies the memory image to out. */
static void run_on(uint32_t k, uint8_t* out) {
    for (uint32_t i = 0; i < 4u; i++) {
        rvlax_frame(&g_rx);
        if (i == 1u)
            rvlax_free(&g_rx, voice(k));
    }
    memcpy(out, g_image, sizeof(g_image));
}

static void test_state(void) {
    static uint8_t at_save[IMAGE_SIZE];
    static uint8_t expected[IMAGE_SIZE];
    static uint8_t got[IMAGE_SIZE];
    started("");
    rvlax_acquire(&g_rx, 5, 0x80300000u, 1);
    rvlax_acquire(&g_rx, 7, 0, 2);
    play_ramp(1);
    rvlax_frame(&g_rx);
    rvlax_set_master_volume(&g_rx, 0x4000);
    const int16_t samples[RVLAX_REMOTE_CHANNELS] = {1, 2, 3, 4};
    rvlax_remote_append(&g_rx, samples);
    const uint32_t remote_left = rvlax_remote_left(&g_rx);
    StateIo saved;
    check(state_saves(&saved), "S1 a state is saved");
    memcpy(at_save, g_image, sizeof(g_image));
    run_on(1, expected);
    check(memcmp(expected, at_save, sizeof(expected)) != 0 && g_rx.counters.sounding_frames > 1u,
          "S2 the frames after the state sound");

    fresh("");
    memcpy(g_image, at_save, sizeof(g_image));
    check(state_loads(saved.data, saved.size), "S3 a new instance loads the state");
    check(rvlax_is_init(&g_rx) && rvlax_owned_count(&g_rx) == 2u && rvlax_get_master_volume(&g_rx) == 0x4000u &&
              rvlax_remote_left(&g_rx) == remote_left,
          "S4 it answers as at the saved moment");
    run_on(1, got);
    check(memcmp(got, expected, sizeof(got)) == 0, "S5 the frames after a load are those of the run never left");
    check(g_out_of_range == 0, "S6 no access outside the image");

    check_state_refusals(&saved);
    state_io_free(&saved);
    const Rvlax good = g_rx;
    for (uint32_t i = 0; i < 6u; i++) {
        g_rx = good;
        g_rx.depth = i == 0;
        g_rx.in_frame = i == 1;
        g_rx.buffer_next = i == 2 ? RVLAX_BUFFERS : 0;
        g_rx.remote_head = i == 3 ? RVLAX_REMOTE_CAPACITY : 0;
        g_rx.remote_left = i == 4 ? RVLAX_REMOTE_CAPACITY + 1u : 0;
        g_rx.voices[3].state = i == 5 ? (RvlaxVoiceState)(RVLAX_VOICE_RESERVED + 1) : RVLAX_VOICE_FREE;
        check(!state_saves(&saved), "S7 a call or frame in progress or a bad index is not saved");
        g_rx = good;
        check(!state_loads(saved.data, saved.size), "S8 and refused when loading");
        state_io_free(&saved);
    }
}

int main(void) {
    test_layout();
    test_hv1();
    test_hv2();
    test_hv2_ties();
    test_hv3();
    test_hv4();
    test_hv5();
    test_hv6();
    test_hv7();
    test_reentrancy();
    test_frame_edge_cases();
    test_epoch();
    test_init_interrupted();
    test_init_state();
    test_poison();
    test_remote();
    test_setter_layout();
    test_setters();
    test_lpf_coefs();
    test_state();
    return test_finish("rvlax core: all checks passed");
}
