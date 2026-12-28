// SPDX-License-Identifier: GPL-3.0-or-later
#include "ai.h"
#include "audio.h"
#include "events.h"
#include "gx.h"
#include "gx_aurora.h"
#include "gx_sync.h"
#include "gxfifo.h"
#include "hooks.h"
#include "inflate_hooks.h"
#include "interp.h"
#include "kpad_hooks.h"
#include "locked_cache.h"
#include "nand.h"
#include "realtime.h"
#include "rvlax_hooks.h"
#include "state.h"
#include "state_file.h"
#include "test_util.h"
#include "timers.h"
#include "vi.h"
#include "wpad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(condition) check((condition), #condition)
#define PATH_MAX_TEST 512

static u32 g_module;
static u32 g_last_module;
static u32 g_memory;
static bool g_refuse_last_module;
static bool g_refuse_memory;
static bool g_busy;
static bool g_no_display;
static u64 g_retraces;
static u32 g_restarts;
static char g_notice[256];
static char g_folder[] = "/tmp/thawmere-requests-XXXXXX";

/** Moves value in a section; a load of a section told to refuse fails after it changed the value. */
static void move_value(StateIo* io, const char* name, u32* value, bool refuse) {
    state_begin(io, name, 1);
    STATE_VALUE(io, *value);
    if (state_loading(io) && refuse)
        state_fail(io);
    state_end(io);
}

void timers_state(StateIo* io) {
    move_value(io, "timers", &g_module, false);
}

/** Refuses once, so that putting the earlier values back works. */
void gx_aurora_state(StateIo* io) {
    const bool refuse = g_refuse_last_module;
    if (state_loading(io))
        g_refuse_last_module = false;
    move_value(io, "aurora", &g_last_module, refuse);
}

/** The runner's own part; refuses once, as gx_aurora_state. */
static void runner_state(StateIo* io) {
    const bool refuse = g_refuse_memory;
    if (state_loading(io))
        g_refuse_memory = false;
    move_value(io, "memory", &g_memory, refuse);
}

#define EMPTY_STATE(name)                                                                                              \
    void name(StateIo* io) {                                                                                           \
        (void)io;                                                                                                      \
    }
EMPTY_STATE(events_state)
EMPTY_STATE(hooks_state)
EMPTY_STATE(interp_state)
EMPTY_STATE(locked_cache_state)
EMPTY_STATE(ai_state)
EMPTY_STATE(audio_state)
EMPTY_STATE(rvlax_hooks_state)
EMPTY_STATE(vi_state)
EMPTY_STATE(kpad_hooks_state)
EMPTY_STATE(wpad_state)
EMPTY_STATE(nand_state)
EMPTY_STATE(gxfifo_state)
EMPTY_STATE(gx_sync_state)
EMPTY_STATE(gx_state)

bool events_busy(void) {
    return g_busy;
}

bool hooks_busy(void) {
    return false;
}

bool rvlax_hooks_busy(void) {
    return false;
}

bool nand_busy(void) {
    return false;
}

bool inflate_hooks_busy(void) {
    return false;
}

bool gx_aurora_state_ready(void) {
    return true;
}

u64 gx_aurora_presents(void) {
    return 0;
}

void gx_aurora_notice(const char* text) {
    snprintf(g_notice, sizeof(g_notice), "%s", text);
}

void realtime_restart(void) {
    g_restarts++;
}

bool timers_retrace_running(void) {
    return !g_no_display;
}

u64 timers_retraces(void) {
    return g_retraces;
}

/** Runs count frames of one step each. */
static void run_frames(u32 count) {
    for (u32 i = 0; i < count; i++) {
        g_retraces++;
        if (g_state_wanted)
            state_poll();
    }
}

/** Sets the values the three parts hold. */
static void set_values(u32 module, u32 last_module, u32 memory) {
    g_module = module;
    g_last_module = last_module;
    g_memory = memory;
}

/** Returns whether the three parts hold these values. */
static bool values_are(u32 module, u32 last_module, u32 memory) {
    return g_module == module && g_last_module == last_module && g_memory == memory;
}

/** Writes the path of a file of the states folder. */
static void state_path(char* path, const char* name) {
    snprintf(path, PATH_MAX_TEST, "%s/Thawmere/states/%s", g_folder, name);
}

/** A save and a load give the values back and start the clock again. */
static void test_save_and_load(void) {
    set_values(1, 2, 3);
    state_request_save();
    CHECK(g_state_wanted);
    run_frames(1);
    CHECK(!g_state_wanted);
    set_values(4, 5, 6);
    state_request_load();
    run_frames(1);
    CHECK(!g_state_wanted);
    CHECK(values_are(1, 2, 3));
    CHECK(g_restarts == 1);
}

/** A load that fails in the last module or in the memory puts every part back. */
static void test_failed_load(void) {
    set_values(4, 5, 6);
    g_refuse_last_module = true;
    state_request_load();
    run_frames(1);
    CHECK(!g_state_wanted);
    CHECK(values_are(4, 5, 6));
    g_refuse_memory = true;
    state_request_load();
    run_frames(1);
    CHECK(!g_state_wanted);
    CHECK(values_are(4, 5, 6));
    CHECK(strncmp(g_notice, "cannot load", 11) == 0);
    CHECK(g_restarts == 1);
}

/** A second save keeps the first state beside the new one; a failed write leaves the slot as it was. */
static void test_previous(void) {
    char slot[PATH_MAX_TEST];
    char before[PATH_MAX_TEST];
    char part[PATH_MAX_TEST];
    state_path(slot, "ABCD01-1.state");
    state_path(before, "ABCD01-1-before.state");
    snprintf(part, sizeof(part), "%s.part", slot);
    set_values(7, 8, 9);
    state_request_save();
    run_frames(1);
    uint8_t* old = NULL;
    uint8_t* latest = NULL;
    size_t old_size = 0;
    size_t latest_size = 0;
    CHECK(state_file_read(before, "ABCD01", &old, &old_size) == NULL);
    CHECK(state_file_read(slot, "ABCD01", &latest, &latest_size) == NULL);
    CHECK(old && latest && old_size == latest_size && memcmp(old, latest, latest_size) != 0);
    CHECK(mkdir(part, 0700) == 0);
    set_values(10, 11, 12);
    state_request_save();
    run_frames(1);
    CHECK(strncmp(g_notice, "cannot save", 11) == 0);
    uint8_t* kept = NULL;
    size_t kept_size = 0;
    CHECK(state_file_read(slot, "ABCD01", &kept, &kept_size) == NULL);
    CHECK(kept && latest && kept_size == latest_size && memcmp(kept, latest, latest_size) == 0);
    free(kept);
    free(latest);
    CHECK(state_file_read(before, "ABCD01", &kept, &kept_size) == NULL);
    CHECK(kept && kept_size == old_size && memcmp(kept, old, old_size) == 0);
    free(kept);
    free(old);
    rmdir(part);
}

/** A request waits for a quiet moment, refuses another one meanwhile and gives up in the end. */
static void test_waiting(void) {
    set_values(13, 14, 15);
    g_busy = true;
    state_request_save();
    run_frames(5);
    CHECK(g_state_wanted);
    state_request_load();
    CHECK(strcmp(g_notice, "a save is still waiting") == 0);
    g_busy = false;
    run_frames(1);
    CHECK(!g_state_wanted);
    CHECK(values_are(13, 14, 15));
    g_busy = true;
    state_request_load();
    state_request_save();
    CHECK(strcmp(g_notice, "a load is still waiting") == 0);
    run_frames(700);
    CHECK(!g_state_wanted);
    g_busy = false;
}

/** A save that waits keeps its own slot's earlier state when the slot changes meanwhile. */
static void test_slot_change(void) {
    char path[PATH_MAX_TEST];
    state_path(path, "ABCD01-1-before.state");
    CHECK(unlink(path) == 0);
    g_busy = true;
    state_request_save();
    state_next_slot();
    g_busy = false;
    run_frames(1);
    CHECK(access(path, F_OK) == 0);
    state_path(path, "ABCD01-2-before.state");
    CHECK(access(path, F_OK) != 0);
    for (u32 i = 0; i < 8u; i++)
        state_next_slot();
}

/** A save asked for at a later retrace leaves the slots usable. */
static void test_timed_save(void) {
    char path[PATH_MAX_TEST];
    char setting[PATH_MAX_TEST + 32];
    state_path(path, "timed.state");
    snprintf(setting, sizeof(setting), "%llu:%s", (unsigned long long)g_retraces + 3u, path);
    setenv("THAWMERE_STATE_SAVE", setting, 1);
    state_init("ABCD01", runner_state);
    unsetenv("THAWMERE_STATE_SAVE");
    set_values(20, 21, 22);
    state_request_load();
    run_frames(1);
    CHECK(values_are(13, 14, 15));
    CHECK(access(path, F_OK) != 0);
    run_frames(2);
    CHECK(access(path, F_OK) == 0);
    CHECK(!g_state_wanted);
}

/** An empty slot is reported at once. */
static void test_empty_slot(void) {
    state_next_slot();
    state_request_load();
    CHECK(!g_state_wanted);
    CHECK(strncmp(g_notice, "cannot load", 11) == 0);
}

/** A state asked for at the start waits while a module refuses it, but not when it has other sections. */
static void test_at_start(void) {
    char path[PATH_MAX_TEST];
    state_path(path, "ABCD01-1.state");
    setenv("THAWMERE_STATE_LOAD", path, 1);
    set_values(1, 1, 1);
    g_no_display = true;
    state_init("ABCD01", runner_state);
    run_frames(1);
    CHECK(g_state_wanted);
    g_no_display = false;
    g_refuse_last_module = true;
    run_frames(1);
    CHECK(g_state_wanted);
    CHECK(values_are(1, 1, 1));
    run_frames(30);
    CHECK(!g_state_wanted);
    CHECK(values_are(13, 14, 15));
    StateIo other;
    state_io_save(&other);
    move_value(&other, "timers", &g_module, false);
    state_path(path, "other.state");
    CHECK(state_file_write(path, "ABCD01", other.data, other.size) == NULL);
    state_io_free(&other);
    setenv("THAWMERE_STATE_LOAD", path, 1);
    state_init("ABCD01", runner_state);
    CHECK(g_state_wanted);
    run_frames(1);
    CHECK(!g_state_wanted);
    CHECK(values_are(13, 14, 15));
}

/** A path too long for a request is ignored. */
static void test_long_path(void) {
    static char path[6000];
    memset(path, 'a', sizeof(path) - 1);
    setenv("THAWMERE_STATE_LOAD", path, 1);
    state_init("ABCD01", runner_state);
    CHECK(!g_state_wanted);
    unsetenv("THAWMERE_STATE_LOAD");
}

/** A file is loaded and a slot saved by number, patiently or not; a refusal keeps the current slot. */
static void test_load_file(void) {
    char path[PATH_MAX_TEST];
    state_path(path, "ABCD01-1.state");
    set_values(1, 1, 1);
    CHECK(state_request_load_file(path, 0, false));
    CHECK(g_state_wanted);
    CHECK(!state_request_load_file(path, 7, false));
    CHECK(strcmp(g_notice, "a load is still waiting") == 0);
    CHECK(!state_request_save_slot(7));
    CHECK(strcmp(state_last_notice(), "a load is still waiting") == 0);
    run_frames(1);
    CHECK(!g_state_wanted);
    CHECK(values_are(13, 14, 15));
    set_values(1, 1, 1);
    g_refuse_last_module = true;
    CHECK(state_request_load_file(path, 0, true));
    run_frames(1);
    CHECK(g_state_wanted);
    run_frames(30);
    CHECK(!g_state_wanted);
    CHECK(values_are(13, 14, 15));
    state_path(path, "ABCD01-7.state");
    CHECK(!state_request_load_file(path, 7, false));
    CHECK(!g_state_wanted);
    CHECK(strncmp(state_last_notice(), "cannot load ABCD01-7.state", 26) == 0);
    state_request_save();
    run_frames(1);
    CHECK(access(path, F_OK) != 0);
    CHECK(state_request_save_slot(7));
    run_frames(1);
    CHECK(access(path, F_OK) == 0);
    unlink(path);
    char other[PATH_MAX_TEST];
    state_path(other, "ABCD01-1.state");
    CHECK(state_request_load_file(other, 0, false));
    run_frames(1);
    state_request_save();
    run_frames(1);
    CHECK(access(path, F_OK) == 0);
}

/** Removes the files and folders the test made. */
static void clean_up(void) {
    static const char* const files[] = {"ABCD01-1.state", "ABCD01-1-before.state", "other.state",
                                        "timed.state",    "ABCD01-2.state",        "ABCD01-7.state"};
    char path[PATH_MAX_TEST];
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        state_path(path, files[i]);
        unlink(path);
    }
    state_path(path, "");
    rmdir(path);
    snprintf(path, sizeof(path), "%s/Thawmere", g_folder);
    rmdir(path);
    CHECK(rmdir(g_folder) == 0);
}

int main(void) {
    CHECK(mkdtemp(g_folder) != NULL);
    setenv("XDG_DATA_HOME", g_folder, 1);
    unsetenv("THAWMERE_STATE_LOAD");
    unsetenv("THAWMERE_STATE_SAVE");
    state_init("ABCD01", runner_state);
    test_save_and_load();
    test_failed_load();
    test_previous();
    test_waiting();
    test_slot_change();
    test_timed_save();
    test_empty_slot();
    test_at_start();
    test_load_file();
    test_long_path();
    clean_up();
    return test_finish("state requests test: all checks passed");
}
