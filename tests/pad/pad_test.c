// SPDX-License-Identifier: GPL-3.0-or-later
#include "events.h"
#include "hooks.h"
#include "pad.h"
#include "sym_map.h"

#include <stdio.h>
#include <string.h>

#define FAKE_SET_CALLBACK 0x80100000u
#define FAKE_READ 0x80100100u
#define FAKE_CALLBACK 0x80100200u
#define FAKE_OTHER_CALLBACK 0x80100300u
#define FAKE_CALLER 0x80100400u
#define FAKE_SAMPLES 0x80200000u
#define FAKE_STACK 0x80300000u
#define SAMPLE_SIZE 0xB0u
#define CALLS_MAX 4u

static int g_failures;
static u32 g_calls[CALLS_MAX];
static u32 g_args[CALLS_MAX][2];
static u32 g_call_count;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

static void add(SymMap* map, u32 address, const char* name) {
    SymMapEntry* e = &map->entries[map->count++];
    e->address = address;
    e->size = 4;
    snprintf(e->name, sizeof(e->name), "%s", name);
}

/** Records each delivered callback instead of running guest code. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    if (g_call_count < CALLS_MAX) {
        g_calls[g_call_count] = fn;
        g_args[g_call_count][0] = argc > 0 ? args[0] : 0xFFFFFFFFu;
        g_args[g_call_count][1] = argc > 1 ? args[1] : 0xFFFFFFFFu;
    }
    g_call_count++;
    return true;
}

/** Delivers the queued callbacks and returns how many ran. */
static u32 deliver(CPUState* cpu) {
    g_call_count = 0;
    cpu->msr |= PPC_MSR_EE;
    cpu->gpr[1] = FAKE_STACK;
    events_deliver(cpu);
    return g_call_count;
}

/** Calls the set-connect-callback filter; the original is not run here, only the filter's decision is checked. */
static void set_callback(CPUState* cpu, u32 channel, u32 callback) {
    cpu->lr = FAKE_CALLER;
    cpu->gpr[3] = channel;
    cpu->gpr[4] = callback;
    check(!hooks_dispatch(cpu, FAKE_SET_CALLBACK), "the set-connect-callback original still runs");
}

/** Calls the replaced read and returns its result. */
static u32 read_pad(CPUState* cpu, u32 channel, u32 samples, u32 length) {
    cpu->lr = FAKE_CALLER;
    cpu->gpr[3] = channel;
    cpu->gpr[4] = samples;
    cpu->gpr[5] = length;
    check(hooks_dispatch(cpu, FAKE_READ), "the read is replaced");
    check(cpu->pc == FAKE_CALLER, "the read returns to its caller");
    return cpu->gpr[3];
}

static void test_parse(void) {
    PadScript s;
    check(pad_parse_script("600:800,606:0", &s) && s.count == 2, "two steps parse");
    check(s.steps[0].retrace == 600 && s.steps[0].buttons == 0x800, "first step values");
    check(s.steps[1].retrace == 606 && s.steps[1].buttons == 0, "second step values");
    check(pad_parse_script("0:ffffffff", &s) && s.count == 1 && s.steps[0].buttons == 0xFFFFFFFFu,
          "a full 32-bit mask");
    const char* bad[] = {"",        "600",           "600:",          ":800",   "600:800,", "600:800,600:0", "9:1,8:2",
                         "600:xyz", "600:800;606:0", "600:1ffffffff", "-1:800", "600 :800", "600:0x800",     "600:0X8"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        s.count = 99;
        check(!pad_parse_script(bad[i], &s) && s.count == 0, "a malformed script is refused and left empty");
    }
    char longer[PAD_STEPS_MAX * 8u + 16u] = "";
    for (u32 i = 0; i <= PAD_STEPS_MAX; i++) {
        char step[16];
        snprintf(step, sizeof(step), "%s%u:1", i ? "," : "", i);
        strcat(longer, step);
    }
    check(!pad_parse_script(longer, &s), "more steps than fit are refused");
}

static void test_sample(void) {
    PadScript s;
    check(pad_parse_script("10:800,20:c00,30:400,40:0", &s), "edge script parses");
    check(pad_script_buttons(&s, 9) == 0 && pad_script_buttons(&s, 10) == 0x800 &&
              pad_script_buttons(&s, 25) == 0xC00 && pad_script_buttons(&s, 1000) == 0,
          "held buttons follow the last step at or before the retrace");
    PadSample p;
    pad_sample_reset(&p);
    pad_sample_at(&p, &s, 5);
    check(p.hold == 0 && p.trigger == 0 && p.release == 0, "nothing before the first step");
    pad_sample_at(&p, &s, 10);
    check(p.hold == 0x800 && p.trigger == 0x800 && p.release == 0, "a press is a trigger");
    pad_sample_at(&p, &s, 10);
    check(p.trigger == 0x800, "a second read in the same retrace sees the same trigger");
    pad_sample_at(&p, &s, 11);
    check(p.hold == 0x800 && p.trigger == 0 && p.release == 0, "a held button triggers once");
    pad_sample_at(&p, &s, 20);
    check(p.hold == 0xC00 && p.trigger == 0x400 && p.release == 0, "only the new button triggers");
    pad_sample_at(&p, &s, 30);
    check(p.hold == 0x400 && p.trigger == 0 && p.release == 0x800, "a let-go button is a release");
    pad_sample_at(&p, &s, 45);
    check(p.hold == 0 && p.release == 0x400, "edges span skipped retraces");
}

static void test_hooks(CPUState* cpu) {
    static SymMapEntry entries[4];
    SymMap map = {0};
    map.entries = entries;
    map.capacity = 4;
    add(&map, FAKE_SET_CALLBACK, "KPADSetConnectCallback");
    add(&map, FAKE_READ, "KPADRead");
    hooks_init(&map);
    events_set_runner(record_call);

    pad_hooks_init(&map, "600:0x800");
    check(!hooks_has_handler(FAKE_SET_CALLBACK) && !hooks_has_handler(FAKE_READ), "an invalid script hooks nothing");
    pad_hooks_init(&map, "");
    check(!hooks_has_handler(FAKE_SET_CALLBACK) && !hooks_has_handler(FAKE_READ), "an empty script hooks nothing");
    map.count = 1;
    pad_hooks_init(&map, "0:800");
    check(!hooks_has_handler(FAKE_SET_CALLBACK), "without the read in the map nothing is hooked");
    map.count = 2;

    pad_hooks_init(&map, "0:800,1:0");
    check(hooks_has_handler(FAKE_SET_CALLBACK) && hooks_replaced(FAKE_READ) && !hooks_replaced(FAKE_SET_CALLBACK),
          "a valid script observes the connect setter and replaces the read");
    for (u32 i = 0; i < 2u * SAMPLE_SIZE; i += 4u)
        mem_write32(cpu, FAKE_SAMPLES + i, 0xDEADBEEFu);
    check(read_pad(cpu, 0, FAKE_SAMPLES, 16) == 0, "no sample before the connect");
    check(mem_read32(cpu, FAKE_SAMPLES) == 0xDEADBEEFu, "nothing is written before the connect");

    set_callback(cpu, 1, FAKE_OTHER_CALLBACK);
    check(deliver(cpu) == 0, "a callback for another channel is not told it connected");
    set_callback(cpu, 0, 0);
    check(deliver(cpu) == 0, "a null callback is not called");
    set_callback(cpu, 0, FAKE_CALLBACK);
    check(deliver(cpu) == 1 && g_calls[0] == FAKE_CALLBACK && g_args[0][0] == 0 && g_args[0][1] == 0,
          "channel 0's callback is told (0, connected) once");
    set_callback(cpu, 0, FAKE_OTHER_CALLBACK);
    check(deliver(cpu) == 0, "the connect is posted only once");

    check(read_pad(cpu, 0, FAKE_SAMPLES, 16) == 1, "one sample once connected");
    check(mem_read32(cpu, FAKE_SAMPLES) == 0x800 && mem_read32(cpu, FAKE_SAMPLES + 4u) == 0x800 &&
              mem_read32(cpu, FAKE_SAMPLES + 8u) == 0,
          "hold, trigger and release of retrace 0");
    check(mem_read32(cpu, FAKE_SAMPLES + 0x5Cu) == 0x01000000u,
          "a Nunchuk is reported, error, pointer-valid and data format bytes zero");
    bool zero = true;
    for (u32 i = 12; i < SAMPLE_SIZE; i += 4u)
        zero = zero && (i == 0x5Cu || mem_read32(cpu, FAKE_SAMPLES + i) == 0);
    check(zero, "the rest of the sample is zero");
    check(mem_read32(cpu, FAKE_SAMPLES + SAMPLE_SIZE) == 0xDEADBEEFu, "only one sample is written");
    check(read_pad(cpu, 1, FAKE_SAMPLES, 16) == 0, "no sample on another channel");
    check(read_pad(cpu, 0, FAKE_SAMPLES, 0) == 0, "no sample into an empty buffer");
    check(read_pad(cpu, 0, 0, 16) == 0, "no sample into a null buffer");
    check(read_pad(cpu, 0, FAKE_SAMPLES, 0x80000000u) == 0, "no sample for a negative length");
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    test_parse();
    test_sample();
    test_hooks(&cpu);
    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    printf("pad test passed\n");
    return 0;
}
