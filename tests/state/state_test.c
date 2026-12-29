// SPDX-License-Identifier: GPL-3.0-or-later
#include "events.h"
#include "state_file.h"
#include "state_io.h"
#include "test_util.h"
#include "timers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(condition) check((condition), #condition)

static u32 g_order[2];
static u32 g_order_count;

typedef struct Sample {
    uint32_t number;
    uint8_t bytes[5];
} Sample;

/** Moves two sections, the way a pair of modules does. */
static void move_samples(StateIo* io, Sample* first, Sample* second, uint32_t version) {
    state_begin(io, "first", 1);
    STATE_VALUE(io, first->number);
    STATE_VALUE(io, first->bytes);
    state_end(io);
    state_begin(io, "second", version);
    STATE_VALUE(io, second->number);
    state_end(io);
}

/** A state gives back every value and is read to its end. */
static void test_round_trip(void) {
    Sample a = {7, {1, 2, 3, 4, 5}};
    Sample b = {9, {0}};
    StateIo save;
    state_io_save(&save);
    move_samples(&save, &a, &b, 1);
    CHECK(state_ok(&save));
    CHECK(!state_loading(&save));
    Sample c = {0};
    Sample d = {0};
    StateIo load;
    state_io_load(&load, save.data, save.size);
    move_samples(&load, &c, &d, 1);
    CHECK(state_ok(&load));
    CHECK(state_loading(&load));
    CHECK(load.at == load.size);
    CHECK(c.number == 7 && d.number == 9 && memcmp(a.bytes, c.bytes, sizeof(a.bytes)) == 0);
    state_io_free(&save);
}

/** A cut state, another version and an incomplete read are refused without touching the value read. */
static void test_refusals(void) {
    Sample a = {7, {1, 2, 3, 4, 5}};
    Sample b = {9, {0}};
    StateIo save;
    state_io_save(&save);
    move_samples(&save, &a, &b, 1);
    for (size_t size = 0; size < save.size; size++) {
        Sample c = {0};
        Sample d = {1, {0}};
        StateIo load;
        state_io_load(&load, save.data, size);
        move_samples(&load, &c, &d, 1);
        CHECK(!state_ok(&load));
        CHECK(d.number == 1);
    }
    Sample c = {0};
    Sample d = {1, {0}};
    StateIo load;
    state_io_load(&load, save.data, save.size);
    move_samples(&load, &c, &d, 2);
    CHECK(!state_ok(&load));
    CHECK(d.number == 1);
    state_io_load(&load, save.data, save.size);
    state_begin(&load, "first", 1);
    STATE_VALUE(&load, c.number);
    state_end(&load);
    CHECK(!state_ok(&load));
    state_io_free(&save);
}

/** Writes size bytes of data over the file at path. */
static void put_file(const char* path, const void* data, size_t size) {
    FILE* file = fopen(path, "wb");
    CHECK(file && fwrite(data, 1, size, file) == size);
    if (file)
        fclose(file);
}

/** A state file reads back, replaces an earlier one and is refused for another game or when it was changed or cut. */
static void test_file(void) {
    char folder[] = "/tmp/alchemilla-state-XXXXXX";
    CHECK(mkdtemp(folder) != NULL);
    char path[256];
    snprintf(path, sizeof(path), "%s/a/b/slot.state", folder);
    static uint8_t data[100000];
    for (size_t i = 0; i < sizeof(data); i++)
        data[i] = (uint8_t)(i * 7u ^ i >> 9);
    uint8_t* read = NULL;
    size_t size = 0;
    CHECK(state_file_read(path, "ABCD01", &read, &size) != NULL);
    CHECK(state_file_write(path, "ABCD01", data, 10) == NULL);
    CHECK(state_file_write(path, "ABCD01", data, sizeof(data)) == NULL);
    CHECK(state_file_read(path, "ABCD02", &read, &size) != NULL);
    CHECK(read == NULL);
    CHECK(state_file_read(path, "ABCD01", &read, &size) == NULL);
    CHECK(read && size == sizeof(data) && memcmp(read, data, size) == 0);
    free(read);
    read = NULL;
    static uint8_t raw[200000];
    FILE* file = fopen(path, "rb");
    const size_t length = file ? fread(raw, 1, sizeof(raw), file) : 0;
    if (file)
        fclose(file);
    CHECK(length > 64);
    put_file(path, raw, length - 1);
    CHECK(state_file_read(path, "ABCD01", &read, &size) != NULL);
    raw[length / 2] ^= 1u;
    put_file(path, raw, length);
    CHECK(state_file_read(path, "ABCD01", &read, &size) != NULL);
    put_file(path, raw, 3);
    CHECK(state_file_read(path, "ABCD01", &read, &size) != NULL);
    CHECK(read == NULL);
    unlink(path);
    char* cut = strrchr(path, '/');
    while (cut && strlen(path) >= strlen(folder)) {
        *cut = '\0';
        rmdir(path);
        cut = strrchr(path, '/');
    }
}

/** Records a delivered callback instead of running guest code. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    (void)args;
    (void)argc;
    g_order[g_order_count++ % 2u] = fn;
    return true;
}

/** Delivers the queued callbacks and returns how many ran. */
static u32 deliver(CPUState* cpu) {
    g_order_count = 0;
    events_deliver(cpu);
    return g_order_count;
}

/** A loaded bool is 0 or 1; anything else is refused. */
static void test_bool(void) {
    StateIo save;
    state_io_save(&save);
    bool value = true;
    state_begin(&save, "flag", 1);
    STATE_VALUE(&save, value);
    state_end(&save);
    for (u32 byte = 0; byte < 3u; byte++) {
        save.data[save.size - 1u] = (uint8_t)byte;
        StateIo load;
        state_io_load(&load, save.data, save.size);
        value = byte == 0;
        state_begin(&load, "flag", 1);
        STATE_VALUE(&load, value);
        state_end(&load);
        CHECK(state_ok(&load) == (byte < 2u));
        CHECK(byte == 2u || value == (byte == 1u));
    }
    state_io_free(&save);
}

/** Two states have the same sections when names, versions and count agree. */
static void test_same_sections(void) {
    Sample a = {7, {0}};
    Sample b = {9, {0}};
    StateIo one;
    StateIo two;
    state_io_save(&one);
    state_io_save(&two);
    move_samples(&one, &a, &b, 1);
    move_samples(&two, &b, &a, 2);
    CHECK(state_same_sections(&one, one.data, one.size));
    CHECK(!state_same_sections(&one, two.data, two.size));
    CHECK(!state_same_sections(&one, one.data, one.size - 1u));
    CHECK(!state_same_sections(&one, one.data, 0));
    move_samples(&two, &a, &b, 1);
    CHECK(!state_same_sections(&one, two.data, two.size));
    state_io_free(&one);
    state_io_free(&two);
}

/** Queued callbacks come back in their order, also when the queue has wrapped. */
static void test_events(CPUState* cpu) {
    const u32 args[2] = {11, 22};
    StateIo save;
    events_set_runner(record_call);
    cpu->msr |= PPC_MSR_EE;
    cpu->gpr[1] = 0x80300000u;
    for (u32 i = 0; i < 1023u; i++)
        events_post(0x80003000u, NULL, 0);
    CHECK(deliver(cpu) == 1023u);
    events_post(0x80001000u, args, 2);
    events_post(0x80002000u, args, 1);
    state_io_save(&save);
    events_state(&save);
    CHECK(state_ok(&save));
    events_cancel(0x80001000u);
    events_cancel(0x80002000u);
    CHECK(!events_pending());
    StateIo load;
    state_io_load(&load, save.data, save.size);
    events_state(&load);
    CHECK(state_ok(&load));
    CHECK(events_pending());
    StateIo again;
    state_io_save(&again);
    events_state(&again);
    CHECK(again.size == save.size && memcmp(again.data, save.data, save.size) == 0);
    CHECK(deliver(cpu) == 2u && g_order[0] == 0x80001000u && g_order[1] == 0x80002000u);
    state_io_free(&again);
    state_io_free(&save);
}

/** Timers refuse a state while the retrace tick never started here. */
static void test_timers_not_started(void) {
    StateIo save;
    state_io_save(&save);
    timers_state(&save);
    StateIo load;
    state_io_load(&load, save.data, save.size);
    timers_state(&load);
    CHECK(!state_ok(&load));
    state_io_free(&save);
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    test_round_trip();
    test_refusals();
    test_file();
    test_bool();
    test_same_sections();
    test_events(&cpu);
    test_timers_not_started();
    cpu_free(&cpu);
    return test_finish("state test: all checks passed");
}
