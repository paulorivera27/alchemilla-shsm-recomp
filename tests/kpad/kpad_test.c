// SPDX-License-Identifier: GPL-3.0-or-later
#include "events.h"
#include "hooks.h"
#include "kpad.h"
#include "kpad_hooks.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"
#include "timers.h"
#include "wpad.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BUTTON_A 0x0800u
#define BUTTON_B 0x0400u
#define BUTTON_NUNCHUK_C 0x4000u
#define CLASSIC_X 0x0008u
#define CLASSIC_ZR 0x0004u
#define TOL 1e-6
#define SEQ_MAX 60u
#define FAKE_BASE 0x80100000u
#define FAKE_CALLER 0x80180000u
#define FAKE_STACK 0x80300000u
#define FAKE_KPAD_CB 0x80190200u
#define FAKE_BUFFER 0x80210000u
#define FAKE_COUNT 0x80220000u
#define FAKE_QUEUE 0x80220010u
#define FAKE_PRE_SLOT 0x80220020u
#define FAKE_POST_SLOT 0x80220024u
#define UNMAPPED 0x70000000u
#define CALLS_MAX 16u

static bool near(double a, double b) {
    return fabs(a - b) <= TOL;
}

/** Made-up tuning numbers (never the game's): follow rate 0.1, dead zones and bounds of V5, limits of V20. */
static KpadTuning made_up_tuning(void) {
    KpadTuning t;
    kpad_tuning_generic(&t);
    t.f1 = 0.1f;
    t.n1 = 10;
    t.n2 = 50;
    t.c1 = 10;
    t.c2 = 50;
    t.t1 = 20;
    t.t2 = 100;
    t.l1 = 2.0f;
    t.l2 = 1.5f;
    return t;
}

/** The host state at rest: the Remote lying flat, Nunchuk too, pointer off, distance 1. */
static KpadHostSample rest_host(uint32_t device_type) {
    KpadHostSample h;
    memset(&h, 0, sizeof(h));
    h.device_type = device_type;
    h.acc[1] = -1.0f;
    h.ext_acc[1] = -1.0f;
    h.dist = 1.0f;
    return h;
}

/** A core after its first KPADInit with the made-up tuning, channel 0 connected with device_type and never read. */
static void connected(KpadCore* core, uint32_t device_type) {
    kpad_core_reset(core);
    kpad_core_init(core);
    KpadTuning t = made_up_tuning();
    kpad_core_set_tuning(core, &t);
    kpad_core_connect(core, 0, device_type);
    kpad_core_format_set(core, 0, kpad_format_for(device_type));
}

/** As connected, after the first read, which returns nothing: the next one is the first that can return records. */
static void unread(KpadCore* core, uint32_t device_type) {
    connected(core, device_type);
    kpad_core_read(core, 0, NULL, 16);
}

/** As unread, but the device type is known from a read before a reconnect: the first record computed is a good one. */
static void fresh(KpadCore* core, uint32_t device_type) {
    unread(core, device_type);
    const KpadHostSample h = rest_host(device_type);
    KpadStatus rec[KPAD_RING];
    kpad_core_push(core, 0, &h, false);
    kpad_core_push(core, 0, &h, false);
    kpad_core_read(core, 0, rec, 16);
    kpad_core_disconnect(core, 0);
    kpad_core_connect(core, 0, device_type);
}

/** Pushes n samples and one copy of the last, reads once and returns the n records oldest first. */
static uint32_t seq(KpadCore* core, const KpadHostSample* hosts, const bool* pointer_on, uint32_t n, KpadStatus* out) {
    for (uint32_t i = 0; i < n; i++)
        kpad_core_push(core, 0, &hosts[i], pointer_on[i]);
    kpad_core_push(core, 0, &hosts[n - 1u], pointer_on[n - 1u]);
    KpadStatus newest_first[KPAD_RING];
    const uint32_t k = kpad_core_read(core, 0, newest_first, (int32_t)KPAD_RING);
    for (uint32_t i = 0; i < k; i++)
        out[i] = newest_first[k - 1u - i];
    return k;
}

/** Pushes one sample with buttons and returns how many records the read after it returns, newest into out. */
static uint32_t push_read(KpadCore* core, uint32_t buttons, KpadStatus* out) {
    KpadHostSample h = rest_host(core->ch[0].device_type);
    h.buttons = (uint16_t)buttons;
    kpad_core_push(core, 0, &h, false);
    KpadStatus rec[KPAD_RING];
    const uint32_t k = kpad_core_read(core, 0, rec, 16);
    if (k)
        *out = rec[0];
    return k;
}

static void test_v1_edges(void) {
    KpadCore core;
    fresh(&core, KPAD_DEV_NUNCHUK);
    const uint32_t holds[] = {0, BUTTON_A, BUTTON_A | BUTTON_B, BUTTON_B, 0, 0};
    const uint32_t want_hold[] = {0, BUTTON_A, BUTTON_A | BUTTON_B, BUTTON_B, 0};
    const uint32_t want_trig[] = {0, BUTTON_A, BUTTON_B, 0, 0};
    const uint32_t want_rel[] = {0, 0, 0, BUTTON_A, BUTTON_B};
    KpadStatus r;
    check(push_read(&core, holds[0], &r) == 0, "V1 the first sample is held back");
    for (uint32_t i = 1; i < 6u; i++) {
        const uint32_t k = push_read(&core, holds[i], &r);
        check(k == 1, "V1 each read from the second on returns one record");
        check(r.hold == want_hold[i - 1u] && r.trigger == want_trig[i - 1u] && r.release == want_rel[i - 1u],
              "V1 hold, trigger and release per read");
    }
    fresh(&core, KPAD_DEV_NUNCHUK);
    push_read(&core, 0, &r);
    KpadHostSample h = rest_host(KPAD_DEV_NUNCHUK);
    const uint32_t several[] = {0, BUTTON_A, BUTTON_A | BUTTON_B, BUTTON_B};
    for (uint32_t i = 0; i < 4u; i++) {
        h.buttons = (uint16_t)several[i];
        kpad_core_push(&core, 0, &h, false);
    }
    KpadStatus rec[KPAD_RING];
    const uint32_t k = kpad_core_read(&core, 0, rec, 16);
    bool same = k == 4;
    for (uint32_t i = 0; i < k; i++)
        same = same && rec[i].hold == (BUTTON_A | BUTTON_B) && rec[i].trigger == (BUTTON_A | BUTTON_B) &&
               rec[i].release == 0;
    check(same, "V1 four samples in one read: every record holds and triggers A+B");
    check(push_read(&core, 0, &r) == 1 && r.hold == BUTTON_B && r.release == BUTTON_A,
          "V1 the next read holds B and releases A");
    fresh(&core, KPAD_DEV_NUNCHUK);
    push_read(&core, 0, &r);
    const uint32_t taps[] = {BUTTON_A, 0, BUTTON_A, 0, 0};
    for (uint32_t i = 0; i < 5u; i++) {
        h.buttons = (uint16_t)taps[i];
        kpad_core_push(&core, 0, &h, false);
    }
    const uint32_t kt = kpad_core_read(&core, 0, rec, 16);
    bool none = kt == 5;
    for (uint32_t i = 0; i < kt; i++)
        none = none && rec[i].trigger == 0;
    check(none, "V1 taps inside one read give trigger 0 on every record");
}

/** Pushes n rest samples whose acc x is base + i / 100, so that records can be told apart. */
static void push_marked(KpadCore* core, uint32_t base, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        KpadHostSample h = rest_host(KPAD_DEV_NUNCHUK);
        h.acc[0] = (float)(base + i) / 100.0f;
        kpad_core_push(core, 0, &h, false);
    }
}

static float mark_of(const KpadStatus* r) {
    return r->acc[0] * 100.0f;
}

static void test_v2_queue(void) {
    KpadCore core;
    KpadStatus rec[KPAD_RING];
    fresh(&core, KPAD_DEV_NUNCHUK);
    push_marked(&core, 0, 1);
    kpad_core_read(&core, 0, rec, 16);
    push_marked(&core, 10, 1);
    check(kpad_core_read(&core, 0, rec, 16) == 1 && near(mark_of(&rec[0]), 0), "V2 X made: the sample before X");
    push_marked(&core, 20, 1);
    check(kpad_core_read(&core, 0, rec, 16) == 1 && near(mark_of(&rec[0]), 10), "V2 Y made: X");

    fresh(&core, KPAD_DEV_NUNCHUK);
    push_marked(&core, 0, 5);
    check(kpad_core_read(&core, 0, rec, 16) == 4 && near(mark_of(&rec[0]), 3) && near(mark_of(&rec[3]), 0),
          "V2 n = 4, count 16: four records newest first");
    push_marked(&core, 10, 5);
    check(kpad_core_read(&core, 0, rec, 3) == 2 && near(mark_of(&rec[0]), 13) && near(mark_of(&rec[1]), 12),
          "V2 n = 5, count 3: the two newest");
    check(kpad_core_read(&core, 0, rec, 3) == 0, "V2 then nothing new: 0");
    push_marked(&core, 20, 20);
    check(kpad_core_read(&core, 0, rec, 16) == 15 && near(mark_of(&rec[0]), 38), "V2 n = 20, count 16: 15 records");
    push_marked(&core, 50, 1);
    check(kpad_core_read(&core, 0, rec, 1) == 1 && near(mark_of(&rec[0]), 39), "V2 n = 1, count 1: 1 record");
    check(kpad_core_read(&core, 0, rec, 0) == 0, "V2 count 0 returns 0");

    static const uint32_t counts[] = {1, 2, 16};
    for (uint32_t i = 0; i < 3u; i++) {
        for (uint32_t n = counts[i] - 1u; n <= counts[i] + 1u; n++) {
            fresh(&core, KPAD_DEV_NUNCHUK);
            push_marked(&core, 0, n + 1u);
            const uint32_t want = n < counts[i] ? n : counts[i] > 1u ? counts[i] - 1u : 1u;
            const uint32_t k = kpad_core_read(&core, 0, rec, (int32_t)counts[i]);
            char label[96];
            snprintf(label, sizeof(label), "V2 n = %u, count %u: the newest %u, the oldest dropped", n, counts[i],
                     want);
            check(k == want &&
                      (k == 0 || (near(mark_of(&rec[0]), (int)n - 1) && near(mark_of(&rec[k - 1u]), (int)(n - want)))),
                  label);
        }
    }

    KpadCore a, b;
    fresh(&a, KPAD_DEV_NUNCHUK);
    fresh(&b, KPAD_DEV_NUNCHUK);
    kpad_core_set_pos_param(&a, 0, 0.0f, 0.5f);
    kpad_core_set_pos_param(&b, 0, 0.0f, 0.5f);
    KpadHostSample h[21];
    for (uint32_t i = 0; i < 21u; i++) {
        h[i] = rest_host(KPAD_DEV_NUNCHUK);
        h[i].acc[0] = 0.0f;
        h[i].acc[1] = 0.0f;
        h[i].acc[2] = 1.0f;
        h[i].pointer = true;
        h[i].pos[0] = (float)i * 0.05f;
    }
    for (uint32_t i = 0; i < 21u; i++)
        kpad_core_push(&a, 0, &h[i], true);
    KpadStatus ra[KPAD_RING], rb[KPAD_RING];
    const uint32_t ka = kpad_core_read(&a, 0, ra, 16);
    for (uint32_t i = 5; i < 21u; i++)
        kpad_core_push(&b, 0, &h[i], true);
    const uint32_t kb = kpad_core_read(&b, 0, rb, 16);
    check(ka == 15 && kb == 15, "V2 the same 15 records are returned with and without the discarded samples");
    check(near(ra[0].acc_vertical[0], rb[0].acc_vertical[0]) && near(ra[0].acc_vertical[1], rb[0].acc_vertical[1]),
          "V2 discarded samples do not advance acc vertical");
    check(near(ra[0].pos[0], rb[0].pos[0]) && near(ra[0].vec[0], rb[0].vec[0]),
          "V2 discarded samples do not advance the position");
}

static void test_v3_disconnect(void) {
    KpadCore core;
    fresh(&core, KPAD_DEV_NUNCHUK);
    KpadStatus rec[KPAD_RING];
    KpadHostSample h = rest_host(KPAD_DEV_NUNCHUK);
    h.pointer = true;
    for (uint32_t i = 0; i < 4u; i++) {
        h.pos[0] = 0.1f * (float)i;
        h.roll = 0.1f * (float)i;
        h.dist = 1.0f + 0.1f * (float)i;
        h.acc[0] = 0.2f * (float)i;
        kpad_core_push(&core, 0, &h, true);
    }
    kpad_core_read(&core, 0, rec, 16);
    check(rec[0].speed > 0.0f && rec[0].acc_speed > 0.0f, "V3 moving before the disconnect");
    kpad_core_disconnect(&core, 0);
    kpad_core_push(&core, 0, &h, true);
    check(kpad_core_read(&core, 0, rec, 16) == 0, "V3 a read after a disconnect returns 0");
    kpad_core_connect(&core, 0, KPAD_DEV_NUNCHUK);
    KpadHostSample held = rest_host(KPAD_DEV_NUNCHUK);
    held.buttons = BUTTON_A;
    kpad_core_push(&core, 0, &held, false);
    check(kpad_core_read(&core, 0, rec, 16) == 0, "V3 the read right after the reconnect returns 0");
    kpad_core_push(&core, 0, &held, false);
    kpad_core_push(&core, 0, &held, false);
    const uint32_t k = kpad_core_read(&core, 0, rec, 16);
    bool ok = k == 2;
    for (uint32_t i = 0; i < k; i++)
        ok = ok && rec[i].trigger == BUTTON_A && rec[i].vec[0] == 0.0f && rec[i].vec[1] == 0.0f &&
             rec[i].speed == 0.0f && rec[i].acc_speed == 0.0f && rec[i].horizon_vec[0] == 0.0f &&
             rec[i].horizon_vec[1] == 0.0f && rec[i].horizon_speed == 0.0f && rec[i].dist_vec == 0.0f &&
             rec[i].dist_speed == 0.0f && rec[i].ext_acc_speed == 0.0f;
    check(ok, "V3 a button held at the reconnect is a trigger, movement quantities 0");
    check(near(rec[0].pos[0], 0.2) && near(rec[0].dist, 1.2), "V3 position and distance are kept");
}

static void test_v4_fold(void) {
    KpadCore core;
    KpadStatus r;
    fresh(&core, KPAD_DEV_CORE);
    push_read(&core, BUTTON_NUNCHUK_C, &r);
    push_read(&core, BUTTON_NUNCHUK_C, &r);
    check(!(r.hold & BUTTON_NUNCHUK_C), "V4 device type 0: no Nunchuk C bit");
    fresh(&core, KPAD_DEV_NUNCHUK);
    push_read(&core, BUTTON_NUNCHUK_C, &r);
    push_read(&core, BUTTON_NUNCHUK_C, &r);
    check((r.hold & BUTTON_NUNCHUK_C) != 0, "V4 device type 1: the Nunchuk C bit");
}

/** The record of one Nunchuk sample with the given host stick, on a fresh core. */
static KpadStatus nunchuk_stick(float x, float y) {
    KpadCore core;
    fresh(&core, KPAD_DEV_NUNCHUK);
    KpadHostSample h = rest_host(KPAD_DEV_NUNCHUK);
    h.stick[0] = x;
    h.stick[1] = y;
    const bool on = false;
    KpadStatus out[2];
    seq(&core, &h, &on, 1, out);
    return out[0];
}

/** The record of one Classic sample on a fresh core. */
static KpadStatus classic(const KpadHostSample* h) {
    KpadCore core;
    fresh(&core, KPAD_DEV_CLASSIC);
    const bool on = false;
    KpadStatus out[2];
    seq(&core, h, &on, 1, out);
    return out[0];
}

static void test_v5_mapping(void) {
    KpadStatus r = nunchuk_stick(0.9f, 0.9f);
    check(near(r.stick[0], 0.7071068) && near(r.stick[1], 0.7071068), "V5 beyond the upper bound: unit vector");
    r = nunchuk_stick(0.3f, 0.4f);
    check(near(r.stick[0], 0.225) && near(r.stick[1], 0.3), "V5 length 25 counts: 0.375");
    r = nunchuk_stick(0.12f, 0.16f);
    check(r.stick[0] == 0.0f && r.stick[1] == 0.0f, "V5 length 10 counts, at the dead zone: (0, 0)");
    r = nunchuk_stick(0.15f, 0.15f);
    check(near(r.stick[0], 0.0107233) && near(r.stick[1], 0.0107233), "V5 each axis inside, the length beyond");
    const float triggers[] = {0.5f, 0.1f, 1.0f};
    const double want[] = {0.375, 0.0, 1.0};
    for (uint32_t i = 0; i < 3u; i++) {
        KpadHostSample h = rest_host(KPAD_DEV_CLASSIC);
        h.classic_trigger[0] = triggers[i];
        h.classic_trigger[1] = triggers[i];
        r = classic(&h);
        check(near(r.classic_trigger_left, want[i]) && near(r.classic_trigger_right, want[i]),
              "V5 trigger mapping with dead zone 20 and upper bound 100");
    }
    KpadHostSample h = rest_host(KPAD_DEV_CLASSIC);
    h.classic_left[0] = 0.3f;
    h.classic_left[1] = 0.4f;
    h.classic_right[0] = 0.9f;
    h.classic_right[1] = 0.9f;
    r = classic(&h);
    check(near(r.classic_left[0], 0.225) && near(r.classic_left[1], 0.3) && near(r.classic_right[0], 0.7071068),
          "V5 Classic sticks use the same radial mapping");
}

static uint32_t be32_at(const uint8_t* p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static float bef_at(const uint8_t* p) {
    const uint32_t bits = be32_at(p);
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static bool zero_from(const uint8_t* p, uint32_t from) {
    for (uint32_t i = from; i < KPAD_RECORD_SIZE; i++)
        if (p[i])
            return false;
    return true;
}

static void test_v6_bytes(void) {
    KpadStatus s;
    memset(&s, 0, sizeof(s));
    s.hold = 0x0800u;
    s.trigger = 0x0400u;
    s.release = 0x0010u;
    s.acc[0] = 0.25f;
    s.acc[1] = -1.5f;
    s.acc[2] = 2.0f;
    s.acc_value = 3.0f;
    s.acc_speed = 0.125f;
    s.pos[0] = -0.5f;
    s.pos[1] = 0.75f;
    s.vec[1] = 0.0625f;
    s.speed = 0.0625f;
    s.horizon[0] = 1.0f;
    s.horizon_vec[1] = -0.25f;
    s.horizon_speed = 0.25f;
    s.dist = 1.25f;
    s.dist_vec = -0.5f;
    s.dist_speed = 0.5f;
    s.acc_vertical[0] = 0.5f;
    s.acc_vertical[1] = -0.75f;
    s.device_type = 1;
    s.error = -4;
    s.pointer_valid = 2;
    s.format = 5;
    s.ext_kind = KPAD_DEV_NUNCHUK;
    s.stick[0] = 0.5f;
    s.stick[1] = -0.5f;
    s.ext_acc[2] = 1.0f;
    s.ext_acc_value = 1.0f;
    s.ext_acc_speed = 0.375f;
    s.classic_trigger_right = 9.0f;
    uint8_t b[KPAD_RECORD_SIZE];
    kpad_encode_status(&s, b);
    check(be32_at(b) == 0x0800u && be32_at(b + 4) == 0x0400u && be32_at(b + 8) == 0x0010u,
          "V6 buttons at 0x00, 0x04, 0x08, big-endian");
    check(bef_at(b + 0x0C) == 0.25f && bef_at(b + 0x10) == -1.5f && bef_at(b + 0x14) == 2.0f &&
              bef_at(b + 0x18) == 3.0f && bef_at(b + 0x1C) == 0.125f,
          "V6 acc, acc value and acc speed");
    check(bef_at(b + 0x20) == -0.5f && bef_at(b + 0x24) == 0.75f && bef_at(b + 0x2C) == 0.0625f &&
              bef_at(b + 0x30) == 0.0625f,
          "V6 pos, vec and speed");
    check(bef_at(b + 0x34) == 1.0f && bef_at(b + 0x40) == -0.25f && bef_at(b + 0x44) == 0.25f,
          "V6 horizon, horizon vec and speed");
    check(bef_at(b + 0x48) == 1.25f && bef_at(b + 0x4C) == -0.5f && bef_at(b + 0x50) == 0.5f &&
              bef_at(b + 0x54) == 0.5f && bef_at(b + 0x58) == -0.75f,
          "V6 dist, dist vec, dist speed and acc vertical");
    check(b[0x5C] == 1 && (int8_t)b[0x5D] == -4 && b[0x5E] == 2 && b[0x5F] == 5,
          "V6 device type, error, pointer valid, data format");
    check(bef_at(b + 0x60) == 0.5f && bef_at(b + 0x64) == -0.5f && bef_at(b + 0x70) == 1.0f &&
              bef_at(b + 0x74) == 1.0f && bef_at(b + 0x78) == 0.375f,
          "V6 the Nunchuk part");
    check(zero_from(b, 0x7C), "V6 unused union bytes are 0");
    s.ext_kind = KPAD_DEV_CORE;
    kpad_encode_status(&s, b);
    check(zero_from(b, 0x60), "V6 no extension: the union is 0");
}

static void test_v13_classic(void) {
    KpadCore core;
    fresh(&core, KPAD_DEV_CLASSIC);
    KpadHostSample h = rest_host(KPAD_DEV_CLASSIC);
    h.buttons = BUTTON_A;
    h.classic_buttons = CLASSIC_X | CLASSIC_ZR;
    h.classic_left[0] = 1.0f;
    h.classic_right[1] = -0.5f;
    h.classic_trigger[0] = 0.25f;
    kpad_core_push(&core, 0, &h, false);
    kpad_core_push(&core, 0, &h, false);
    KpadStatus rec[KPAD_RING];
    check(kpad_core_read(&core, 0, rec, 16) == 1, "V13 one record");
    const KpadStatus* r = &rec[0];
    check(r->device_type == 2 && r->format == 8, "V13 device type 2, data format 8");
    check(r->classic_hold == (CLASSIC_X | CLASSIC_ZR) && r->classic_trigger == (CLASSIC_X | CLASSIC_ZR),
          "V13 Classic hold and trigger");
    check(r->hold == BUTTON_A, "V13 no Classic bit in the main hold");
    check(near(r->classic_left[0], 1.0) && near(r->classic_left[1], 0.0) && near(r->classic_right[0], 0.0) &&
              near(r->classic_right[1], -0.375) && near(r->classic_trigger_left, 0.0625),
          "V13 sticks and trigger");
    uint8_t b[KPAD_RECORD_SIZE];
    kpad_encode_status(r, b);
    check(be32_at(b + 0x60) == (CLASSIC_X | CLASSIC_ZR) && be32_at(b + 0x64) == (CLASSIC_X | CLASSIC_ZR) &&
              be32_at(b + 0x68) == 0 && bef_at(b + 0x6C) == 1.0f && near(bef_at(b + 0x78), -0.375) &&
              near(bef_at(b + 0x7C), 0.0625) && be32_at(b) == BUTTON_A,
          "V13 Classic part at its offsets");
    h.classic_buttons = CLASSIC_X;
    kpad_core_push(&core, 0, &h, false);
    check(kpad_core_read(&core, 0, rec, 16) == 1 && rec[0].classic_release == 0, "V13 the held sample first");
    kpad_core_push(&core, 0, &h, false);
    check(kpad_core_read(&core, 0, rec, 16) == 1 && rec[0].classic_release == CLASSIC_ZR && rec[0].classic_trigger == 0,
          "V13 Classic release as for the Remote buttons");
}

/** acc vertical after one sample of acc on a fresh core whose value starts at start. */
static KpadStatus vertical_after(float x, float y, float z, const float start[2]) {
    KpadCore core;
    fresh(&core, KPAD_DEV_CORE);
    KpadTuning t = made_up_tuning();
    t.l1 = INFINITY;
    kpad_core_set_tuning(&core, &t);
    core.ch[0].last.acc_vertical[0] = start[0];
    core.ch[0].last.acc_vertical[1] = start[1];
    KpadHostSample h = rest_host(KPAD_DEV_CORE);
    h.acc[0] = x;
    h.acc[1] = y;
    h.acc[2] = z;
    const bool on = false;
    KpadStatus out[2];
    seq(&core, &h, &on, 1, out);
    return out[0];
}

static void test_v16_vertical(void) {
    const float one[2] = {1.0f, 0.0f};
    KpadStatus r = vertical_after(0, 0, 1, one);
    const double l = sqrt(0.81 + 0.01);
    check(near(r.acc_vertical[0], 0.9 / l) && near(r.acc_vertical[1], -0.1 / l), "V16 acc (0, 0, 1): unit (0.9, -0.1)");
    r = vertical_after(0, 0, 1.5f, one);
    const double w = 0.1 * 0.25;
    const double x = 1.0 - w, y = -w, ll = sqrt(x * x + y * y);
    check(near(r.acc_vertical[0], x / ll) && near(r.acc_vertical[1], y / ll), "V16 acc (0, 0, 1.5): weight 0.025");
    r = vertical_after(0, 0, 2, one);
    check(r.acc_vertical[0] == 1.0f && r.acc_vertical[1] == 0.0f, "V16 acc (0, 0, 2): unchanged");
    r = vertical_after(0, 0, 0, one);
    check(r.acc_vertical[0] == 1.0f && r.acc_vertical[1] == 0.0f, "V16 acc (0, 0, 0): unchanged");
    const float tilted[2] = {0.6f, -0.8f};
    r = vertical_after(0, 1, 0, tilted);
    check(r.acc_vertical[0] > 0.6f && r.acc_vertical[1] > -0.8f, "V16 acc (0, 1, 0) moves it towards (1, 0)");
    r = vertical_after(0.6f, 0, 0.8f, one);
    check(near(r.acc_vertical[0], 0.9965458) && near(r.acc_vertical[1], -0.0830455), "V16 a.x enters the target");
}

/** A pointer sample at (x, 0) with pointer on screen. */
static KpadHostSample at(float x) {
    KpadHostSample h = rest_host(KPAD_DEV_NUNCHUK);
    h.pointer = true;
    h.pos[0] = x;
    return h;
}

static void test_v17_smoothing(void) {
    KpadCore core;
    KpadStatus out[SEQ_MAX];
    KpadHostSample hs[SEQ_MAX];
    bool on[SEQ_MAX];
    for (uint32_t i = 0; i < SEQ_MAX; i++)
        on[i] = true;

    fresh(&core, KPAD_DEV_NUNCHUK);
    kpad_core_set_pos_param(&core, 0, 0.1f, 0.5f);
    hs[0] = at(0.0f);
    hs[1] = at(0.4f);
    seq(&core, hs, on, 2, out);
    check(near(out[0].pos[0], 0.0) && near(out[1].pos[0], 0.2) && near(out[1].vec[0], 0.2),
          "V17 mode 0: a step of 0.4 moves pos by 0.2");
    core.ch[0].last.pos[0] = 0.35f;
    hs[0] = at(0.4f);
    seq(&core, hs, on, 1, out);
    check(near(out[0].pos[0] - 0.35f, 0.5 * 0.05 * 0.0625), "V17 mode 0: inside the radius, s d (|d|/r)^4");

    fresh(&core, KPAD_DEV_NUNCHUK);
    kpad_core_set_pos_param(&core, 0, 0.0f, 0.5f);
    hs[0] = at(0.0f);
    for (uint32_t i = 1; i < 5u; i++)
        hs[i] = at(0.8f);
    seq(&core, hs, on, 5, out);
    check(near(out[1].pos[0], 0.4) && near(out[2].pos[0], 0.6) && near(out[3].pos[0], 0.7) && near(out[4].pos[0], 0.75),
          "V17 radius 0: every step halves the difference");

    fresh(&core, KPAD_DEV_NUNCHUK);
    kpad_core_set_pos_param(&core, 0, 0.1f, 0.5f);
    kpad_core_set_revise(&core, 0, 1);
    hs[0] = at(0.0f);
    for (uint32_t i = 1; i < 40u; i++)
        hs[i] = at(0.4f);
    seq(&core, hs, on, 40, out);
    check(near(out[1].pos[0], 0.15), "V17 mode 1: a step of 0.4 moves by 0.15");
    check(fabs(out[39].pos[0] - 0.3) < 1e-5, "V17 mode 1: settles 0.1 short");

    fresh(&core, KPAD_DEV_NUNCHUK);
    kpad_core_set_pos_param(&core, 0, 0.1f, 0.5f);
    kpad_core_set_revise(&core, 0, 7);
    hs[0] = at(0.0f);
    hs[1] = at(0.4f);
    seq(&core, hs, on, 2, out);
    check(near(out[1].pos[0], 0.2), "V17 mode 7 behaves as mode 0");
    check(core.revise_value_count == 1 && core.revise_values[0] == 7 && core.revise_counts[0] == 1,
          "V17 mode 7 is counted");

    fresh(&core, KPAD_DEV_NUNCHUK);
    kpad_core_set_pos_param(&core, 0, -0.1f, 0.5f);
    kpad_core_set_revise(&core, 0, 1);
    hs[0] = at(0.3f);
    hs[1] = at(0.3f);
    seq(&core, hs, on, 2, out);
    check(isfinite(out[1].pos[0]) && isfinite(out[1].pos[1]) && near(out[1].pos[0], 0.3),
          "V17 mode 1 with a negative radius and no movement keeps pos finite");

    fresh(&core, KPAD_DEV_NUNCHUK);
    kpad_core_set_pos_param(&core, 0, 0.0f, 0.5f);
    hs[0] = at(0.0f);
    hs[1] = at(0.4f);
    hs[2] = at(0.9f);
    hs[2].pointer = false;
    hs[3] = hs[2];
    hs[4] = at(-0.6f);
    seq(&core, hs, on, 5, out);
    check(out[2].pointer_valid == 0 && near(out[2].pos[0], 0.2) && near(out[2].vec[0], 0.2) && near(out[3].speed, 0.2),
          "V17 pointer valid 0: pos, vec and speed keep their last values");
    check(out[4].pointer_valid == 2 && near(out[4].pos[0], -0.6) && out[4].vec[0] == 0.0f && out[4].speed == 0.0f,
          "V17 the first valid record sits on the host position with vec 0");
}

static void test_v17a_loss(void) {
    KpadCore core;
    KpadStatus out[SEQ_MAX];
    KpadHostSample hs[SEQ_MAX];
    bool on[SEQ_MAX];
    for (uint32_t i = 0; i < SEQ_MAX; i++)
        on[i] = true;
    fresh(&core, KPAD_DEV_NUNCHUK);
    hs[0] = at(0.1f);
    hs[1] = at(0.2f);
    hs[1].roll = 0.3f;
    hs[1].dist = 1.5f;
    hs[2] = hs[1];
    hs[2].pointer = false;
    hs[2].roll = 0.9f;
    hs[2].dist = 2.5f;
    hs[3] = at(0.5f);
    hs[3].roll = -0.2f;
    hs[3].dist = 0.75f;
    hs[4] = hs[3];
    hs[4].pointer = false;
    hs[5] = at(0.4f);
    hs[5].roll = 3.14159265358979323846f;
    seq(&core, hs, on, 6, out);
    check(near(out[1].horizon[0], cos(0.3)) && near(out[1].horizon[1], -sin(0.3)) && out[1].horizon_speed > 0.0f &&
              out[1].dist_speed > 0.0f,
          "V17a valid records follow the host roll and distance");
    check(out[2].pointer_valid == 0 && out[2].horizon[0] == out[1].horizon[0] &&
              out[2].horizon_vec[1] == out[1].horizon_vec[1] && out[2].horizon_speed == out[1].horizon_speed &&
              out[2].dist == out[1].dist && out[2].dist_vec == out[1].dist_vec &&
              out[2].dist_speed == out[1].dist_speed,
          "V17a pointer valid 0: horizon, dist and their vecs and speeds kept");
    check(out[3].pointer_valid == 2 && near(out[3].pos[0], 0.5) && near(out[3].horizon[0], cos(-0.2)) &&
              near(out[3].dist, 0.75) && out[3].vec[0] == 0.0f && out[3].speed == 0.0f &&
              out[3].horizon_vec[0] == 0.0f && out[3].horizon_vec[1] == 0.0f && out[3].horizon_speed == 0.0f &&
              out[3].dist_vec == 0.0f && out[3].dist_speed == 0.0f,
          "V17a the first valid record sets pos, horizon and dist, every vec and speed 0");
    check(out[5].pointer_valid == 2 && near(out[5].horizon[0], -1.0) && near(out[5].horizon[1], 0.0),
          "V29 a first valid record with the host roll at 180 degrees has the horizon (-1, 0)");
}

/** Queues n rest samples of device_type on channel; the device type of the channel follows. */
static void push_type(KpadCore* core, uint32_t channel, uint32_t device_type, uint32_t n) {
    const KpadHostSample h = rest_host(device_type);
    kpad_core_device_change(core, channel, device_type);
    for (uint32_t i = 0; i < n; i++)
        kpad_core_push(core, channel, &h, false);
}

/**
 * Reads up to count records of channel and checks them, oldest first, against want: per record its device type, '!' for
 * error -4 or '.' for error 0, and its data format, separated by blanks; "" for a read that returns 0.
 */
static void expect_read(KpadCore* core, uint32_t channel, int32_t count, const char* want, const char* label) {
    KpadStatus rec[KPAD_RING];
    char got[KPAD_RING * 8u] = "";
    size_t used = 0;
    for (uint32_t i = kpad_core_read(core, channel, rec, count); i > 0; i--) {
        const KpadStatus* r = &rec[i - 1u];
        const char mark = r->error == KPAD_ERROR_FORMAT ? '!' : r->error == 0 ? '.' : '?';
        used += (size_t)snprintf(got + used, sizeof(got) - used, "%s%u%c%u", used ? " " : "", r->device_type, mark,
                                 r->format);
    }
    if (strcmp(got, want) != 0)
        fprintf(stderr, "  got \"%s\", want \"%s\"\n", got, want);
    check(strcmp(got, want) == 0, label);
}

/** The first read of a channel (5.2): it empties the queue once. */
static void test_first_read(void) {
    KpadCore core;
    connected(&core, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 3);
    check(kpad_core_available(&core, 0, 16) == 0, "nothing is readable before the first read");
    expect_read(&core, 0, 16, "", "the first read returns 0");
    check(core.ch[0].discarded == 3, "and discards every queued sample");
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 1);
    expect_read(&core, 0, 16, "", "the sample held back at the first read is lost too");
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 2);
    expect_read(&core, 0, 16, "1!5 1!5", "a second read that returns 0 discards nothing; the device type is still new");
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 1);
    expect_read(&core, 0, 16, "1!5", "and the sample held back then is one more error");
    kpad_core_disconnect(&core, 0);
    kpad_core_connect(&core, 0, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 3);
    expect_read(&core, 0, 16, "1.5 1.5", "a reconnect does not repeat it");

    connected(&core, KPAD_DEV_NUNCHUK);
    kpad_core_disconnect(&core, 0);
    expect_read(&core, 0, 16, "", "a read of a channel not connected returns 0");
    kpad_core_connect(&core, 0, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 3);
    expect_read(&core, 0, 16, "", "and is not the first one");
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 2);
    expect_read(&core, 0, 16, "1!5", "the samples before the first connected read are lost");

    kpad_core_reset(&core);
    kpad_core_connect(&core, 0, KPAD_DEV_NUNCHUK);
    kpad_core_read(&core, 0, NULL, 16);
    kpad_core_init(&core);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 3);
    expect_read(&core, 0, 16, "", "a read before the first KPADInit does not count");
}

/** V18 (a), (f), (g), (i): the reads decide which records are errors, from the start of the run on. */
static void test_v18_start(void) {
    KpadCore core;
    unread(&core, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 5);
    expect_read(&core, 0, 16, "1!5 1!5 1!5 1!5", "V18a every record of the first read is an error");
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 3);
    expect_read(&core, 0, 16, "1!5 1.5 1.5", "V18a and one more, the sample the first read held back");
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 2);
    expect_read(&core, 0, 16, "1.5 1.5", "V18a then none");

    kpad_core_reset(&core);
    kpad_core_init(&core);
    kpad_core_connect(&core, 0, KPAD_DEV_CORE);
    kpad_core_read(&core, 0, NULL, 16);
    push_type(&core, 0, KPAD_DEV_CORE, 2);
    expect_read(&core, 0, 16, "0!0", "V18a a Wii Remote alone is new at the first read too");
    push_type(&core, 0, KPAD_DEV_CORE, 1);
    kpad_core_format_set(&core, 0, 2);
    push_type(&core, 0, KPAD_DEV_CORE, 3);
    expect_read(&core, 0, 16, "0!0 0.0 0.2 0.2",
                "V18i each record has its sample's format; a late format call no error");
    kpad_core_format_set(&core, 0, 5);
    push_type(&core, 0, KPAD_DEV_CORE, 3);
    expect_read(&core, 0, 16, "0.2 0.5 0.5", "V18i a format change alone gives no error");

    unread(&core, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 1);
    expect_read(&core, 0, 16, "", "V18f a read of the one sample held back returns 0");
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 1);
    expect_read(&core, 0, 16, "1!5", "V18f and the first read with records is still the first");
    expect_read(&core, 0, 16, "", "V18f a read without new samples returns 0");
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 2);
    expect_read(&core, 0, 16, "1!5 1.5", "V18f and the sample held back keeps its mark");
    push_type(&core, 0, KPAD_DEV_CORE, 1);
    expect_read(&core, 0, 0, "", "V18f a read of 0 records returns 0");
    push_type(&core, 0, KPAD_DEV_CORE, 1);
    expect_read(&core, 0, 16, "0!5 0!5", "V18f and changes no device type");

    unread(&core, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 20);
    expect_read(&core, 0, 4, "1!5 1!5 1!5", "V18g records left after a count overflow are errors");
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 20);
    expect_read(&core, 0, 4, "1.5 1.5 1.5", "V18g the mark of a discarded sample is gone with it");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 3);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 5);
    expect_read(&core, 0, 4, "1.5 1.5 1.5", "V18g a change among the discarded samples alone gives no error");
}

/** V18 (b) to (e): where the change falls between the reads. */
static void test_v18_change(void) {
    KpadCore core;
    fresh(&core, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 2);
    expect_read(&core, 0, 16, "1.5", "V18b no error before the change");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 1);
    expect_read(&core, 0, 16, "1!5", "V18b one sample per read: the record before the change");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 1);
    expect_read(&core, 0, 16, "2!5", "V18b then the first of the new type");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 1);
    expect_read(&core, 0, 16, "2!5", "V18b then one more");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 1);
    expect_read(&core, 0, 16, "2.5", "V18b then error 0");

    fresh(&core, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 3);
    push_type(&core, 0, KPAD_DEV_CORE, 1);
    kpad_core_format_set(&core, 0, 2);
    push_type(&core, 0, KPAD_DEV_CORE, 2);
    expect_read(&core, 0, 16, "0!5 0!5 0!5 0!5 0!2",
                "V18c a change inside a read: every record an error of the new type, the format each sample's own");
    push_type(&core, 0, KPAD_DEV_CORE, 3);
    expect_read(&core, 0, 16, "0!2 0.2 0.2", "V18c and one record of the next read");

    fresh(&core, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 3);
    push_type(&core, 0, KPAD_DEV_CLASSIC, 1);
    expect_read(&core, 0, 16, "1!5 1!5 1!5",
                "V18d a change at the sample held back: the read is an error of the old type");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 2);
    expect_read(&core, 0, 16, "2!5 2!5", "V18d then the whole next read");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 2);
    expect_read(&core, 0, 16, "2!5 2.5", "V18d and one more record");

    fresh(&core, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 2);
    push_type(&core, 0, KPAD_DEV_CLASSIC, 2);
    kpad_core_format_set(&core, 0, 8);
    push_type(&core, 0, KPAD_DEV_CLASSIC, 1);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 1);
    kpad_core_format_set(&core, 0, 5);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 2);
    expect_read(&core, 0, 16, "1!5 1!5 1!5 1!5 1!8 1.8 1.5",
                "V18e away and back: errors up to the last sample of the other type, one device type");
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 2);
    expect_read(&core, 0, 16, "1.5 1.5", "V18e then none");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 2);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 1);
    expect_read(&core, 0, 16, "2!5 2!5 2!5", "V18e a return at the sample held back: the read has the other type");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 2);
    expect_read(&core, 0, 16, "2!5 2.5", "V18e and the sample held back is an error against it");
}

/** V18 (h), (k): reconnects, and channels on their own. */
static void test_v18_reconnect(void) {
    KpadCore core;
    fresh(&core, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 3);
    expect_read(&core, 0, 16, "1.5 1.5", "V18h no error on a reconnect with the same type");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 3);
    kpad_core_disconnect(&core, 0);
    kpad_core_connect(&core, 0, KPAD_DEV_NUNCHUK);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 3);
    expect_read(&core, 0, 16, "1.5 1.5", "V18h the samples a disconnect discards leave no mark");
    kpad_core_disconnect(&core, 0);
    kpad_core_connect(&core, 0, KPAD_DEV_CLASSIC);
    push_type(&core, 0, KPAD_DEV_CLASSIC, 3);
    expect_read(&core, 0, 16, "2!5 2!5", "V18h a reconnect with another type: the first read");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 2);
    expect_read(&core, 0, 16, "2!5 2.5", "V18h and one more");

    fresh(&core, KPAD_DEV_NUNCHUK);
    kpad_core_connect(&core, 1, KPAD_DEV_CORE);
    kpad_core_read(&core, 1, NULL, 16);
    push_type(&core, 0, KPAD_DEV_NUNCHUK, 3);
    push_type(&core, 1, KPAD_DEV_CORE, 3);
    expect_read(&core, 1, 16, "0!0 0!0", "V18k a channel's first read has its errors");
    expect_read(&core, 0, 16, "1.5 1.5", "V18k and the other channel none");
    push_type(&core, 0, KPAD_DEV_CLASSIC, 2);
    push_type(&core, 1, KPAD_DEV_CORE, 2);
    expect_read(&core, 0, 16, "2!5 2!5", "V18k a change on one channel");
    expect_read(&core, 1, 16, "0!0 0.0", "V18k does not touch the other");
}

/** V18 (a), (b), (j): the other fields and the buttons of the error records. */
static void test_v18_fields(void) {
    KpadCore core;
    KpadStatus rec[KPAD_RING];
    unread(&core, KPAD_DEV_NUNCHUK);
    KpadHostSample h = at(0.3f);
    h.dist = 1.5f;
    h.stick[0] = 0.5f;
    h.buttons = BUTTON_A;
    for (uint32_t i = 0; i < 3u; i++)
        kpad_core_push(&core, 0, &h, true);
    KpadStatus want = kpad_rest_status(KPAD_DEV_NUNCHUK, 5);
    want.error = KPAD_ERROR_FORMAT;
    check(kpad_core_read(&core, 0, rec, 16) == 2 && memcmp(&rec[0], &want, sizeof(want)) == 0 &&
              memcmp(&rec[1], &want, sizeof(want)) == 0,
          "V18a the errors at the start carry the rest values and no button");
    h.pos[0] = 0.1f;
    kpad_core_push(&core, 0, &h, true);
    h.pos[0] = 0.3f;
    h.acc[2] = 0.5f;
    h.buttons = BUTTON_B;
    kpad_core_push(&core, 0, &h, true);
    kpad_core_push(&core, 0, &h, true);
    check(kpad_core_read(&core, 0, rec, 16) == 3 && rec[2].error == KPAD_ERROR_FORMAT && rec[0].error == 0 &&
              rec[1].vec[0] == 0.0f && near(rec[0].vec[0], 0.2) && near(rec[0].dist, 1.5) && rec[0].stick[0] > 0.0f &&
              rec[0].acc_vertical[0] < 1.0f && rec[0].hold == BUTTON_B && rec[0].trigger == BUTTON_B,
          "V18 records with a non-rest pos, dist, stick and acc vertical, B pressed");
    KpadStatus kept = rec[0];

    KpadHostSample c = rest_host(KPAD_DEV_CLASSIC);
    c.pointer = true;
    c.pos[0] = -0.7f;
    c.dist = 2.0f;
    c.buttons = BUTTON_A;
    c.classic_buttons = CLASSIC_X;
    kpad_core_push(&core, 0, &c, true);
    check(kpad_core_read(&core, 0, rec, 16) == 1 && rec[0].error == KPAD_ERROR_FORMAT,
          "V18j the record before the change");
    kpad_core_push(&core, 0, &c, true);
    kpad_core_push(&core, 0, &c, true);
    check(kpad_core_read(&core, 0, rec, 16) == 2, "V18j two records of the new type");
    kept.error = KPAD_ERROR_FORMAT;
    kept.device_type = KPAD_DEV_CLASSIC;
    kept.trigger = 0;
    check(
        memcmp(&rec[0], &kept, sizeof(kept)) == 0 && memcmp(&rec[1], &kept, sizeof(kept)) == 0,
        "V18j every other field is the last good record's: its hold, no edge again, the extension part, no smoothing");
    kpad_core_push(&core, 0, &c, true);
    check(kpad_core_read(&core, 0, rec, 16) == 1 && rec[0].error == KPAD_ERROR_FORMAT, "V18j the one more");
    kpad_core_push(&core, 0, &c, true);
    check(kpad_core_read(&core, 0, rec, 16) == 1 && rec[0].error == 0 && near(rec[0].pos[0], -0.7) &&
              near(rec[0].vec[0], -1.0) && near(rec[0].dist_vec, 0.5),
          "V18j the first good record moves from the last good one");
    check(rec[0].hold == BUTTON_A && rec[0].trigger == BUTTON_A && rec[0].release == BUTTON_B &&
              rec[0].classic_hold == CLASSIC_X && rec[0].classic_trigger == CLASSIC_X,
          "V18j and has the edges of the buttons changed meanwhile");
    check(core.ch[0].format_records == 7, "the format records are counted");
}

/** V18: the state after the first KPADInit, and a second one. */
static void test_v18_init(void) {
    KpadHostSample hs[SEQ_MAX];
    bool on[SEQ_MAX];
    KpadStatus out[SEQ_MAX];
    KpadStatus rec[KPAD_RING];
    for (uint32_t i = 0; i < SEQ_MAX; i++)
        on[i] = true;
    KpadCore init;
    kpad_core_reset(&init);
    check(kpad_core_init(&init), "V18 the first KPADInit initialises");
    KpadTuning t = made_up_tuning();
    kpad_core_set_tuning(&init, &t);
    kpad_core_connect(&init, 0, KPAD_DEV_NUNCHUK);
    kpad_core_format_set(&init, 0, 5);
    kpad_core_read(&init, 0, NULL, 16);
    check(init.ch[1].radius == 0.0f && init.ch[1].sensitivity == 1.0f && init.ch[3].revise == 0,
          "V18 every channel has the pair (0, 1) and revise mode 0");
    hs[0] = at(0.0f);
    seq(&init, hs, on, 1, out);
    hs[1] = at(0.6f);
    seq(&init, hs, on, 2, out);
    check(near(out[2].pos[0], 0.6), "V18 a pos step is followed in one sample");
    kpad_core_set_pos_param(&init, 0, 0.1f, 0.5f);
    hs[0] = at(0.2f);
    uint32_t kn = seq(&init, hs, on, 1, out);
    check(kn == 2 && near(out[1].pos[0], 0.4), "V18 after KPADSetPosParam alone: the revise-mode-0 response");
    hs[0] = at(0.4f);
    hs[0].stick[0] = 0.3f;
    hs[0].stick[1] = 0.4f;
    kn = seq(&init, hs, on, 1, out);
    check(kn == 2 && near(out[1].stick[0], 0.225), "V18 the tuning numbers in use are the ones supplied");
    hs[0].buttons = BUTTON_A;
    kpad_core_push(&init, 0, &hs[0], true);
    check(!kpad_core_init(&init), "V18 a second KPADInit changes nothing");
    check(init.ch[0].radius == 0.1f && init.ch[0].sensitivity == 0.5f && init.ch[0].revise == 0,
          "V18 the pair and the revise mode stay");
    kpad_core_push(&init, 0, &hs[0], true);
    const uint32_t ki = kpad_core_read(&init, 0, rec, 16);
    check(ki == 2 && rec[0].trigger == BUTTON_A && rec[1].pos[0] > 0.0f,
          "V18 the queued samples and the button state stay");
}

static void test_v20_limit(void) {
    KpadCore core;
    fresh(&core, KPAD_DEV_NUNCHUK);
    KpadHostSample hs[4];
    bool on[4] = {false, false, false, false};
    KpadStatus out[8];
    hs[0] = rest_host(KPAD_DEV_NUNCHUK);
    hs[0].acc[0] = 3.0f;
    hs[0].acc[1] = -0.5f;
    hs[0].acc[2] = 0.0f;
    hs[1] = hs[0];
    hs[1].acc[0] = -2.5f;
    hs[1].acc[1] = 2.5f;
    hs[1].acc[2] = 2.5f;
    hs[1].ext_acc[0] = 0.0f;
    hs[1].ext_acc[1] = 1.6f;
    hs[1].ext_acc[2] = -0.2f;
    hs[2] = hs[0];
    hs[3] = hs[0];
    hs[3].acc[0] = 4.0f;
    seq(&core, hs, on, 4, out);
    check(near(out[0].acc[0], 2.0) && near(out[0].acc[1], -0.5) && near(out[0].acc_value, 2.0615528),
          "V20 Remote (3, -0.5, 0) gives (2, -0.5, 0), acc value 2.0615528");
    check(near(out[1].acc[0], -2.0) && near(out[1].acc[1], 2.0) && near(out[1].acc[2], 2.0) &&
              near(out[1].acc_value, 3.4641016),
          "V20 Remote (-2.5, 2.5, 2.5) gives (-2, 2, 2), acc value 3.4641016");
    check(near(out[1].ext_acc[1], 1.5) && near(out[1].ext_acc[2], -0.2) && near(out[1].ext_acc[0], 0.0),
          "V20 Nunchuk (0, 1.6, -0.2) gives (0, 1.5, -0.2)");
    check(out[3].acc_speed == 0.0f, "V20 acc speed between limited vectors: (3, 0, 0) to (4, 0, 0) gives 0");
}

static const char* const g_names[] = {
    "KPADInit",
    "KPADRead",
    "KPADSetConnectCallback",
    "KPADSetPosParam",
    "KPADEnableAimingMode",
    "KPADSetReviseMode",
    "WPADRegisterAllocator",
    "WPADInit",
    "WPADGetStatus",
    "WPADProbe",
    "WPADSetSamplingCallback",
    "WPADSetConnectCallback",
    "WPADSetExtensionCallback",
    "WPADSetCallbackByKPAD",
    "WPADGetDataFormat",
    "WPADSetDataFormat",
    "WPADGetAccGravityUnit",
    "WPADRead",
    "WPADGetDpdSensitivity",
    "WPADGetSensorBarPosition",
    "WPADGetSpeakerVolume",
    "WPADSetSpeakerVolume",
    "WPADIsDpdEnabled",
    "wpad_get_dpd_command",
    "WPADControlDpd",
    "WPADControlBLC",
    "WPADSetAutoSleepTime",
    "WPADResetAutoSleepTimeCount",
    "WPADDisconnect",
    "WPADGetInfoAsync",
    "WPADControlMotor",
    "WPADEnableMotor",
    "WPADIsMotorEnabled",
    "WPADSaveConfig",
    "WPADStartFastSimpleSync",
    "WPADStopSimpleSync",
    "WPADSetSimpleSyncCallback",
    "WPADGetRadioSensitivity",
    "WPADIsSpeakerEnabled",
    "WPADControlSpeaker",
    "WPADCanSendStreamData",
    "WPADSendStreamData",
    "WBCSetupCalibration",
    "WBCGetCalibrationStatus",
    "WBCGetBatteryLevel",
    "WBCRead",
    "WBCSetZEROPoint",
    "WBCGetTGCWeight",
    "OSWakeupThread",
    "VIInit",
    "__OSUnmaskInterrupts",
};

#define NAME_COUNT (sizeof(g_names) / sizeof(g_names[0]))
#define KPAD_NAME_COUNT 6u

typedef struct Call {
    uint32_t fn;
    uint32_t args[2];
} Call;

static SymMap g_map;
static Call g_calls[CALLS_MAX];
static uint32_t g_call_count;

static u32 addr(const char* name) {
    for (u32 i = 0; i < NAME_COUNT; i++)
        if (strcmp(g_names[i], name) == 0)
            return FAKE_BASE + i * 0x100u;
    return 0;
}

static void fill_map(void) {
    g_map.count = 0;
    for (u32 i = 0; i < NAME_COUNT; i++)
        test_sym_add(&g_map, addr(g_names[i]), 4, g_names[i]);
    const char* data[] = {"vi_retrace_count", "vi_retrace_queue", "vi_pre_retrace_callback",
                          "vi_post_retrace_callback"};
    const u32 where[] = {FAKE_COUNT, FAKE_QUEUE, FAKE_PRE_SLOT, FAKE_POST_SLOT};
    for (u32 i = 0; i < 4u; i++)
        test_sym_add(&g_map, where[i], 4, data[i]);
}

/** Writes a verified map file with the KPAD names, leaving out skip (NULL: none), into path. */
static bool write_verified(char* path, size_t size, const char* skip) {
    snprintf(path, size, "%s", "/tmp/kpad_test_verified_XXXXXX");
    const int fd = mkstemp(path);
    if (fd < 0)
        return false;
    FILE* f = fdopen(fd, "w");
    if (!f)
        return false;
    for (u32 i = 0; i < KPAD_NAME_COUNT; i++)
        if (!skip || strcmp(skip, g_names[i]) != 0)
            fprintf(f, "%08x 4 %s\n", addr(g_names[i]), g_names[i]);
    return fclose(f) == 0;
}

static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    if (g_call_count < CALLS_MAX) {
        g_calls[g_call_count].fn = fn;
        g_calls[g_call_count].args[0] = argc > 0 ? args[0] : 0xFFFFFFFFu;
        g_calls[g_call_count].args[1] = argc > 1 ? args[1] : 0xFFFFFFFFu;
    }
    g_call_count++;
    return true;
}

static u32 deliver(CPUState* cpu) {
    g_call_count = 0;
    cpu->msr |= PPC_MSR_EE;
    cpu->gpr[1] = FAKE_STACK;
    events_deliver(cpu);
    return g_call_count;
}

static bool one_call(CPUState* cpu, u32 fn, u32 a0, u32 a1) {
    return deliver(cpu) == 1 && g_calls[0].fn == fn && g_calls[0].args[0] == a0 && g_calls[0].args[1] == a1;
}

static u32 call(CPUState* cpu, const char* name, u32 a0, u32 a1, u32 a2) {
    cpu->lr = FAKE_CALLER;
    cpu->gpr[1] = FAKE_STACK;
    cpu->gpr[3] = a0;
    cpu->gpr[4] = a1;
    cpu->gpr[5] = a2;
    check(hooks_dispatch(cpu, addr(name)), name);
    check(cpu->pc == FAKE_CALLER, "a replaced function returns to its caller");
    return cpu->gpr[3];
}

/** Starts native WPAD and native KPAD over the fake map with script; the verified map leaves out skip. */
static bool start(CPUState* cpu, const char* script, const char* skip) {
    fill_map();
    hooks_init(&g_map);
    timers_hooks_init(&g_map);
    events_set_runner(record_call);
    char path[64];
    if (!write_verified(path, sizeof(path), skip))
        return false;
    const bool ok = wpad_hooks_init(&g_map, script, WPAD_MODE_NATIVE_KPAD) &&
                    kpad_hooks_init(cpu, &g_map, path, "/nonexistent/kpad-layout");
    unlink(path);
    return ok;
}

static void test_hooks(CPUState* cpu) {
    check(!start(cpu, NULL, "KPADRead"), "a KPAD name missing from the verified map refuses native KPAD");
    bool none = true;
    for (u32 i = 0; i < KPAD_NAME_COUNT; i++)
        none = none && !hooks_has_handler(addr(g_names[i]));
    check(none, "a refused start hooks no KPAD name");

    check(start(cpu, "1:800", NULL), "native KPAD starts with every name in the verified map");
    deliver(cpu);
    call(cpu, "WPADInit", 0, 0, 0);
    call(cpu, "KPADInit", 0, 0, 0);
    check(kpad_hooks_core()->tuning.loaded && kpad_hooks_core()->tuning.from_game == 0,
          "KPADInit reads the tuning numbers (a missing layout: generic values)");
    check(call(cpu, "KPADSetConnectCallback", 0, FAKE_KPAD_CB, 0) == 0, "the first registration returns 0");
    check(one_call(cpu, FAKE_KPAD_CB, 0, 0), "the script controller connects: (0, 0) posted after the return");
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 0 && call(cpu, "WPADGetDataFormat", 0, 0, 0) == 0,
          "V17a pointer command 0 and format 0 until the request completes");
    wpad_retrace(1);
    check(call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 1 && call(cpu, "WPADGetDataFormat", 0, 0, 0) == 5 &&
              call(cpu, "WPADIsDpdEnabled", 0, 0, 0) == 1,
          "V17a Nunchuk: command 1, then format 5");
    wpad_set_connected(1, true, WPAD_DEV_CORE);
    check(call(cpu, "wpad_get_dpd_command", 1, 0, 0) == 0, "V17a device type 0: command 0 before completion");
    wpad_retrace(2);
    check(call(cpu, "wpad_get_dpd_command", 1, 0, 0) == 3 && call(cpu, "WPADGetDataFormat", 1, 0, 0) == 2,
          "V17a device type 0: command 3, then format 2");

    KpadHostSample h = rest_host(KPAD_DEV_NUNCHUK);
    h.buttons = BUTTON_A;
    wpad_set_host(0, &h);
    for (u32 i = 0; i < 3u; i++)
        wpad_sample_tick(cpu);
    check(call(cpu, "KPADRead", 0, FAKE_BUFFER, 16) == 0 && kpad_hooks_core()->ch[0].discarded == 3,
          "the first KPADRead returns 0 and discards the queued samples");
    for (u32 i = 0; i < 6u; i++)
        wpad_sample_tick(cpu);
    check(call(cpu, "KPADRead", 0, UNMAPPED, 16) == 0, "a buffer outside guest memory returns 0");
    const u32 n = call(cpu, "KPADRead", 0, FAKE_BUFFER, 16);
    check(n == 5, "KPADRead returns the readable samples; a refused buffer consumed none");
    check((int8_t)mem_read8(cpu, FAKE_BUFFER + 0x5D) == -4 &&
              (int8_t)mem_read8(cpu, FAKE_BUFFER + (n - 1u) * KPAD_RECORD_SIZE + 0x5D) == -4,
          "every record of the first read is a format record");
    wpad_sample_tick(cpu);
    wpad_sample_tick(cpu);
    check(call(cpu, "KPADRead", 0, FAKE_BUFFER, 16) == 2, "the next read");
    check(mem_read32(cpu, FAKE_BUFFER) == BUTTON_A && mem_read32(cpu, FAKE_BUFFER + 4) == BUTTON_A &&
              mem_read8(cpu, FAKE_BUFFER + 0x5C) == 1 && mem_read8(cpu, FAKE_BUFFER + 0x5F) == 5,
          "the records are written to guest memory with the 3.7 layout");
    check(mem_read8(cpu, FAKE_BUFFER + 0x5D) == 0 &&
              (int8_t)mem_read8(cpu, FAKE_BUFFER + KPAD_RECORD_SIZE + 0x5D) == -4,
          "of the next read only the oldest record is one");

    cpu->fpr[1] = 0.1;
    cpu->fpr[2] = 0.5;
    call(cpu, "KPADSetPosParam", 0, 0, 0);
    check(kpad_hooks_core()->ch[0].radius == 0.1f && kpad_hooks_core()->ch[0].sensitivity == 0.5f,
          "KPADSetPosParam takes the pair from the float argument registers");
    call(cpu, "KPADSetReviseMode", 0, 7, 0);
    check(kpad_hooks_core()->ch[0].revise == 0 && kpad_hooks_core()->revise_counts[0] == 1,
          "KPADSetReviseMode 7 behaves as 0 and is counted");
    call(cpu, "KPADEnableAimingMode", 0, 0, 0);
    check(kpad_hooks_core()->ch[0].aiming, "KPADEnableAimingMode is recorded");

    deliver(cpu);
    call(cpu, "WPADDisconnect", 0, 0, 0);
    check(one_call(cpu, FAKE_KPAD_CB, 0, 0xFFFFFFFFu), "V3 the connect callback sees (0, -1)");
    check(call(cpu, "KPADRead", 0, FAKE_BUFFER, 16) == 0, "V3 a read after the disconnect returns 0");
    wpad_set_connected(0, true, WPAD_DEV_NUNCHUK);
    check(one_call(cpu, FAKE_KPAD_CB, 0, 0), "V3 then (0, 0) at the reconnect");
    wpad_retrace(3);
    check(call(cpu, "WPADGetDataFormat", 0, 0, 0) == 5 && kpad_hooks_core()->ch[0].format == 5,
          "a reconnect with the same device type keeps its format");
    check(call(cpu, "KPADSetConnectCallback", 0, FAKE_KPAD_CB, 0) == FAKE_KPAD_CB, "the previous function returns");
    check(one_call(cpu, FAKE_KPAD_CB, 0, 0), "a registration on a connected channel posts (0, 0)");
    call(cpu, "KPADInit", 0, 0, 0);
    check(kpad_hooks_core()->ch[0].radius == 0.1f, "a second KPADInit changes nothing");

    u64 refused, retried, superseded;
    wpad_set_connected(2, true, WPAD_DEV_NUNCHUK);
    wpad_set_connected(2, true, WPAD_DEV_CLASSIC);
    wpad_retrace(4);
    kpad_hooks_requests(&refused, &retried, &superseded);
    check(superseded == 1 && kpad_hooks_core()->ch[2].format == 8 && call(cpu, "WPADGetDataFormat", 2, 0, 0) == 8,
          "a device change within one retrace of a connect: the older completion is ignored, the newer sets format 8");

    deliver(cpu);
    for (u32 i = 0; i < 80u; i++)
        call(cpu, "WPADGetInfoAsync", 0, FAKE_BUFFER + 0x400u, 0);
    wpad_set_connected(3, true, WPAD_DEV_CORE);
    kpad_hooks_requests(&refused, &retried, &superseded);
    check(refused == 1 && kpad_hooks_core()->ch[3].format == 0, "a pointer request refused (queue full) is counted");
    wpad_retrace(5);
    deliver(cpu);
    wpad_sample_tick(cpu);
    wpad_retrace(6);
    kpad_hooks_requests(&refused, &retried, &superseded);
    check(retried == 1 && kpad_hooks_core()->ch[3].format == 2,
          "a refused pointer request is retried with the next sample and then sets the format");
    deliver(cpu);
}

#define STATE_AT_VERSION 16u
#define STATE_AT_VALUES 24u

/** Loads size bytes of a saved state and returns whether they were accepted. */
static bool state_loads(const uint8_t* data, size_t size) {
    StateIo io;
    state_io_load(&io, data, size);
    kpad_hooks_state(&io);
    return state_ok(&io);
}

/** Saves the state into io and returns whether that worked. */
static bool state_saves(StateIo* io) {
    state_io_save(io);
    kpad_hooks_state(io);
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

/** Loads a saved core state into core and returns whether it was accepted. */
static bool core_loads(KpadCore* core, const StateIo* saved) {
    StateIo io;
    state_io_load(&io, saved->data, saved->size);
    kpad_core_state(core, &io);
    return state_ok(&io);
}

/** Saves core into io and returns whether it was accepted. */
static bool core_saves(KpadCore* core, StateIo* io) {
    state_io_save(io);
    kpad_core_state(core, io);
    return state_ok(io);
}

/** Pushes samples with changing buttons and pointer and reads them; the encoded records go to out, zero after them. */
static void play_on(KpadCore* core, uint8_t out[KPAD_RING * KPAD_RECORD_SIZE]) {
    memset(out, 0, KPAD_RING * KPAD_RECORD_SIZE);
    for (uint32_t i = 0; i < 6u; i++) {
        KpadHostSample h = rest_host(KPAD_DEV_NUNCHUK);
        h.buttons = i & 1u ? BUTTON_A : BUTTON_B;
        h.pointer = true;
        h.pos[0] = (float)i / 10.0f;
        kpad_core_push(core, 0, &h, true);
    }
    KpadStatus rec[KPAD_RING];
    const uint32_t k = kpad_core_read(core, 0, rec, 16);
    for (uint32_t i = 0; i < k; i++)
        kpad_encode_status(&rec[i], out + i * KPAD_RECORD_SIZE);
}

static void test_core_state(void) {
    static uint8_t expected[KPAD_RING * KPAD_RECORD_SIZE];
    static uint8_t got[KPAD_RING * KPAD_RECORD_SIZE];
    KpadCore core;
    fresh(&core, KPAD_DEV_NUNCHUK);
    kpad_core_set_pos_param(&core, 0, 0.1f, 0.5f);
    kpad_core_set_revise(&core, 0, 1);
    kpad_core_enable_aiming(&core, 0);
    play_on(&core, got);
    StateIo saved;
    check(core_saves(&core, &saved), "a core state is saved");
    play_on(&core, expected);

    connected(&core, KPAD_DEV_CORE);
    check(core_loads(&core, &saved), "another core loads it");
    check(core.tuning.f1 == 0.1f && core.ch[0].aiming && core.ch[0].revise == 1, "the tuning stays, the modes load");
    play_on(&core, got);
    check(memcmp(got, expected, sizeof(got)) == 0, "the records after a load are those of the run never left");
    KpadCore before_init;
    kpad_core_reset(&before_init);
    check(!core_loads(&before_init, &saved), "a state is refused before KPADInit");
    state_io_free(&saved);

    const KpadCore good = core;
    for (uint32_t i = 0; i < 4u; i++) {
        core = good;
        if (i == 0)
            core.ch[1].head = KPAD_RING;
        else if (i == 1)
            core.ch[1].pending = core.ch[1].samples + 1u;
        else if (i == 2)
            core.ch[1].device_type = KPAD_DEV_CLASSIC + 1u;
        else
            core.revise_value_count = KPAD_REVISE_VALUES_MAX + 1u;
        core_saves(&core, &saved);
        core = good;
        check(!core_loads(&core, &saved), "a state with a bad index, count or device type is refused");
        state_io_free(&saved);
    }
}

/** The state of the hooks with a pointer request pending on native WPAD's side. */
static void test_hooks_state(CPUState* cpu) {
    check(start(cpu, "1:800", NULL), "native KPAD starts for a state");
    deliver(cpu);
    call(cpu, "KPADInit", 0, 0, 0);
    call(cpu, "KPADSetConnectCallback", 0, FAKE_KPAD_CB, 0);
    deliver(cpu);
    StateIo saved;
    check(state_saves(&saved), "a state of the hooks is saved");
    StateIo wpad;
    state_io_save(&wpad);
    wpad_state(&wpad);
    check(state_ok(&wpad), "and one of native WPAD");

    call(cpu, "KPADSetConnectCallback", 0, 0, 0);
    wpad_set_connected(0, true, WPAD_DEV_CLASSIC);
    wpad_retrace(1);
    check(kpad_hooks_core()->ch[0].format == 8, "the run goes on with another device");
    check(state_loads(saved.data, saved.size), "the state is loaded");
    StateIo load;
    state_io_load(&load, wpad.data, wpad.size);
    wpad_state(&load);
    check(state_ok(&load) && kpad_hooks_core()->ch[0].format == 0, "with native WPAD's");
    deliver(cpu);
    wpad_retrace(2);
    check(kpad_hooks_core()->ch[0].format == 5 && call(cpu, "wpad_get_dpd_command", 0, 0, 0) == 1,
          "the pointer request pending in the state completes and sets the format");
    check(call(cpu, "KPADSetConnectCallback", 0, FAKE_KPAD_CB, 0) == FAKE_KPAD_CB, "the connect callback is back");
    deliver(cpu);
    check_state_refusals(&saved);
    state_io_free(&saved);
    state_io_free(&wpad);
}

int main(void) {
    test_v1_edges();
    test_v2_queue();
    test_v3_disconnect();
    test_v4_fold();
    test_v5_mapping();
    test_v6_bytes();
    test_v13_classic();
    test_v16_vertical();
    test_v17_smoothing();
    test_v17a_loss();
    test_first_read();
    test_v18_start();
    test_v18_change();
    test_v18_reconnect();
    test_v18_fields();
    test_v18_init();
    test_v20_limit();
    test_core_state();
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    g_map.capacity = NAME_COUNT + 4u;
    g_map.entries = (SymMapEntry*)calloc(g_map.capacity, sizeof(SymMapEntry));
    if (!g_map.entries)
        return 2;
    test_hooks(&cpu);
    test_hooks_state(&cpu);
    free(g_map.entries);
    cpu_free(&cpu);
    return test_finish("kpad test: all tests passed");
}
