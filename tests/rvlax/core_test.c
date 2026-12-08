// SPDX-License-Identifier: GPL-3.0-or-later
#include "rvlax.h"
#include "rvlax_layout.h"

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

/** The made-up descriptor of the specification: 8 voices, stride 0x200, parameter area at 0x40. */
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

static int g_failures;
static uint8_t g_image[IMAGE_SIZE];
static Call g_calls[CALLS_MAX];
static uint32_t g_call_count;
static bool g_call_returns = true;
static CallHook g_call_hook;
static uint32_t g_out_of_range;
static Rvlax g_rx;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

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
    const RvlaxGuest guest = {NULL, host_call, host_write16, host_write32, host_read16, host_read32, NULL};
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
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("rvlax core: all checks passed\n");
    return 0;
}
