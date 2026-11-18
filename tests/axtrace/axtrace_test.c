// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "axtrace.h"
#include "hooks.h"
#include "sym_map.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FAKE_ACQUIRE 0x80100000u
#define FAKE_SET_STATE 0x80100100u
#define FAKE_FRAME 0x80100200u
#define FAKE_EXTRA 0x80100600u
#define FAKE_CALLER 0x80100400u
#define FAKE_CALLER_INNER 0x80100500u
#define FAKE_STACK 0x80300000u
#define VOICE_A 0x80200000u
#define VOICE_B 0x80200100u
#define VOICE_C 0x80200400u
#define VOICE_D 0x80200500u
#define WINDOW_TEXT "80"
#define OUTPUT_MAX 32768u

#define FIELD_SMALL 0x10u
#define FIELD_FLAGS 0x14u
#define FIELD_OUTSIDE 0x20u
#define FIELD_REACQUIRE 0x30u
#define FIELD_OUTER 0x40u
#define FIELD_INNER 0x50u
#define FIELD_REACQUIRE_IN_FRAME 0x60u
#define FIELD_AFTER_ABANDONED 0x70u
#define ABANDONED_CALLS 9u

static int g_failures;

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

/** Enters the hooked function with r3 set, runs body in its place, then returns from it with result in r3. */
static void call(CPUState* cpu, u32 address, u32 r3, void (*body)(CPUState*), u32 result) {
    cpu->lr = FAKE_CALLER;
    cpu->gpr[1] = FAKE_STACK;
    cpu->gpr[3] = r3;
    hooks_dispatch(cpu, address);
    if (body)
        body(cpu);
    cpu->gpr[3] = result;
    cpu->pc = cpu->lr;
    hooks_return(cpu);
}

static void write_state(CPUState* cpu) {
    mem_write16(cpu, VOICE_A + FIELD_SMALL, 1);
    mem_write32(cpu, VOICE_A + FIELD_FLAGS, 0x2u);
}

static void write_reacquire(CPUState* cpu) {
    mem_write32(cpu, VOICE_D + FIELD_REACQUIRE, 0x1234u);
}

static void write_reacquire_in_frame(CPUState* cpu) {
    mem_write32(cpu, VOICE_D + FIELD_REACQUIRE_IN_FRAME, 0x4321u);
}

static void write_in_frame(CPUState* cpu) {
    mem_write32(cpu, VOICE_C + FIELD_FLAGS, 9);
}

static void write_after_abandoned(CPUState* cpu) {
    mem_write16(cpu, VOICE_C + FIELD_AFTER_ABANDONED, 7);
}

static void write_extra(CPUState* cpu) {
    mem_write32(cpu, VOICE_C + FIELD_OUTER, 5);
}

/** The frame function's own write, then a setter call made from inside the frame, as a callback would. */
static void write_inside(CPUState* cpu) {
    mem_write32(cpu, VOICE_A + FIELD_FLAGS, 0);
    const u32 lr = cpu->lr;
    call(cpu, FAKE_SET_STATE, VOICE_C, write_in_frame, 0);
    call(cpu, FAKE_ACQUIRE, 15, write_reacquire_in_frame, VOICE_D);
    cpu->lr = lr;
}

/** Returns the text of the output file. */
static const char* read_output(const char* path) {
    static char text[OUTPUT_MAX];
    FILE* f = fopen(path, "r");
    size_t n = f ? fread(text, 1, sizeof(text) - 1u, f) : 0u;
    text[n] = 0;
    if (f)
        fclose(f);
    return text;
}

/** Counts the occurrences of needle in text. */
static u32 count_of(const char* text, const char* needle) {
    u32 n = 0;
    for (const char* p = strstr(text, needle); p; p = strstr(p + 1, needle))
        n++;
    return n;
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    char path[] = "/tmp/thawmere-axtrace-test-XXXXXX";
    const int fd = mkstemp(path);
    if (fd < 0)
        return 2;
    close(fd);
    setenv("THAWMERE_AXTRACE", path, 1);
    setenv("THAWMERE_AXTRACE_WINDOW", WINDOW_TEXT, 1);
    setenv("THAWMERE_AXTRACE_AT", "80100600:extra_fn,0:zero_address,80100700:,garbage", 1);

    SymMap map = {0};
    map.capacity = 8;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    add(&map, FAKE_ACQUIRE, "AXAcquireVoice");
    add(&map, FAKE_SET_STATE, "AXSetVoiceState");
    add(&map, FAKE_FRAME, "__AXOutNewFrame");
    hooks_init(&map);
    axtrace_init(&map);

    call(&cpu, FAKE_ACQUIRE, 15, NULL, VOICE_A);
    call(&cpu, FAKE_ACQUIRE, 15, NULL, VOICE_B);
    call(&cpu, FAKE_ACQUIRE, 15, NULL, VOICE_C);
    call(&cpu, FAKE_ACQUIRE, 15, NULL, VOICE_D);
    call(&cpu, FAKE_SET_STATE, VOICE_A, write_state, 0);
    call(&cpu, FAKE_ACQUIRE, 15, write_reacquire, VOICE_D);
    call(&cpu, FAKE_EXTRA, VOICE_C, write_extra, 0);

    cpu.lr = FAKE_CALLER;
    cpu.gpr[1] = FAKE_STACK;
    cpu.gpr[3] = VOICE_A;
    hooks_dispatch(&cpu, FAKE_SET_STATE);
    mem_write32(&cpu, VOICE_A + FIELD_OUTER, 0x77u);
    cpu.lr = FAKE_CALLER_INNER;
    cpu.gpr[3] = VOICE_B;
    hooks_dispatch(&cpu, FAKE_SET_STATE);
    mem_write32(&cpu, VOICE_B + FIELD_INNER, 0x88u);
    cpu.pc = cpu.lr;
    hooks_return(&cpu);
    cpu.pc = cpu.lr;
    hooks_return(&cpu);

    const u32 mark = hooks_returns_mark();
    for (u32 i = 0; i < ABANDONED_CALLS; i++) {
        cpu.lr = FAKE_CALLER;
        cpu.gpr[3] = VOICE_C;
        hooks_dispatch(&cpu, FAKE_SET_STATE);
    }
    hooks_drop_returns(mark);
    call(&cpu, FAKE_SET_STATE, VOICE_C, write_after_abandoned, 0);

    mem_write32(&cpu, VOICE_A + FIELD_OUTSIDE, 0xAAAA0000u);
    call(&cpu, FAKE_FRAME, 0, write_inside, 0);
    axtrace_finish();
    axtrace_finish();

    const char* out = read_output(path);
    check(strstr(out, "CALL AXAcquireVoice #2") != NULL, "each call is logged with its number");
    check(strstr(out, "RET  AXAcquireVoice -> 80200100") != NULL, "the return value is logged");
    check(strstr(out, "voices seen 4") != NULL, "voices returned by acquire are remembered");
    check(strstr(out, "stride (gcd of differences) 0x100") != NULL,
          "the stride is the gcd of the voice pointer differences");
    check(strstr(out, "changed +0x011 len 1: 00 -> 01") != NULL, "a setter call logs the bytes it changed");
    check(strstr(out, "slot AXSetVoiceState") != NULL &&
              strstr(out, "touched: +0x011..+0x011 +0x017..+0x017 +0x043..+0x043 +0x053..+0x053 +0x071..+0x071") !=
                  NULL,
          "the summary lists the byte ranges a setter touched, including nested calls and a call made after abandoned "
          "ones");
    check(strstr(out, "slot AXQuit") == NULL, "functions missing from the map are not listed");
    check(strstr(out, "slot extra_fn") != NULL && strstr(out, "slot zero_address") == NULL,
          "a function listed by address and label is traced; an entry with address 0 or no label is skipped");
    check(count_of(out, "=== summary ===") == 1, "a second finish call writes nothing");
    check(strstr(out, "acquire changed a known voice (index 3)") != NULL &&
              strstr(out, "changed +0x032 len 2: 00 00 -> 12 34") != NULL,
          "acquiring a voice that is already known logs what the acquire changed");
    const char* outside = strstr(out, "changes seen at frame entry");
    const char* inside = strstr(out, "changes made inside the frame function");
    check(outside && inside && inside > outside, "both frame sections are written");
    const u32 outside_length = outside && inside ? (u32)(inside - outside) : 0u;
    char outside_text[OUTPUT_MAX];
    snprintf(outside_text, sizeof(outside_text), "%.*s", (int)outside_length, outside ? outside : "");
    check(strstr(outside_text, "+0x020 count 1: 00000000->aaaa0000") != NULL,
          "a write made outside the library calls is counted at frame entry");
    check(strstr(outside_text, "+0x010 count") == NULL && strstr(outside_text, "+0x014 count") == NULL,
          "what a setter call wrote is not counted at frame entry");
    check(strstr(outside_text, "+0x030 count") == NULL, "what a re-acquire changed is not counted at frame entry");
    check(strstr(outside_text, "+0x040 count") == NULL && strstr(outside_text, "+0x050 count") == NULL,
          "what two nested calls of one function wrote is not counted at frame entry");
    check(inside && strstr(inside, "+0x014 count 1: 00000002->00000000") != NULL,
          "a write made inside the frame function is counted there, and a setter call made from inside it is not");
    check(inside && strstr(inside, "+0x060 count") == NULL && strstr(inside, "+0x030 count") == NULL,
          "what an acquire of a known voice changed is not counted as made inside the frame function");
    check(inside && strstr(inside, "+0x020 count") == NULL,
          "a write made before the frame function is not counted as made inside it");

    free(map.entries);
    unlink(path);
    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("axtrace test: all checks passed\n");
    return 0;
}
