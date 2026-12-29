// SPDX-License-Identifier: GPL-3.0-or-later
#include "state.h"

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
#include "state_file.h"
#include "timers.h"
#include "vi.h"
#include "wpad.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PATH_SIZE 4400
#define FRAMES_PATIENT 120u
#define FRAMES_MAX 600u
#define FRAMES_MAX_AT_START 7200u
#define FRAMES_BETWEEN_TRIES 30u

typedef enum LoadResult {
    LOAD_DONE,
    LOAD_REFUSED,
    LOAD_NEVER,
    LOAD_NO_COPY,
} LoadResult;

typedef struct Request {
    bool wanted;
    bool at_start;
    bool in_slot;
    bool fits;
    u64 from_retrace;
    char path[PATH_SIZE];
    u32 frames;
    u32 next_try;
} Request;

bool g_state_wanted;

static char g_disc_id[8];
static void (*g_runner_state)(StateIo* io);
static u32 g_slot = 1;
static char g_notice[PATH_SIZE + 128];
static Request g_save;
static Request g_timed_save;
static Request g_load;
static uint8_t* g_loaded;
static size_t g_loaded_size;
static u64 g_frame_seen;
static u64 g_saves;
static u64 g_loads;

/** Shows a line on the terminal and over the picture. */
static void tell(const char* text) {
    printf("[state] %s\n", text);
    fflush(stdout);
    snprintf(g_notice, sizeof(g_notice), "%s", text);
    gx_aurora_notice(text);
}

/** Writes the path of the file of the current slot; false without a home folder. */
static bool slot_path(char* path) {
    const char* data = getenv("XDG_DATA_HOME");
    const char* home = getenv("HOME");
    int n = -1;
    if (data && data[0] == '/')
        n = snprintf(path, PATH_SIZE, "%s/Alchemilla/states/%s-%u.state", data, g_disc_id, g_slot);
    else if (home && home[0] == '/')
        n = snprintf(path, PATH_SIZE, "%s/.local/share/Alchemilla/states/%s-%u.state", home, g_disc_id, g_slot);
    return n > 0 && n < PATH_SIZE;
}

/** Returns the file name in path. */
static const char* file_name(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/** Recomputes g_state_wanted after a request came or went. */
static void refresh_wanted(void) {
    g_state_wanted = g_save.wanted || g_timed_save.wanted || g_load.wanted;
}

/** Ends a request. */
static void finish(Request* request) {
    request->wanted = false;
    refresh_wanted();
}

/** Reads the file of a load; ends the request with the reason when it cannot be used. */
static void read_load(void) {
    free(g_loaded);
    g_loaded = NULL;
    const char* problem = state_file_read(g_load.path, g_disc_id, &g_loaded, &g_loaded_size);
    if (!problem)
        return;
    char text[PATH_SIZE + 128];
    snprintf(text, sizeof(text), "cannot load %s: %s", file_name(g_load.path), problem);
    tell(text);
    finish(&g_load);
}

/** Sets the path of a request from the setting name; false, with a line on stderr, when it is too long. */
static bool set_path(Request* request, const char* name, const char* path) {
    if (strlen(path) >= sizeof(request->path)) {
        fprintf(stderr, "%s: the path is too long; ignored\n", name);
        request->wanted = false;
        return false;
    }
    memcpy(request->path, path, strlen(path) + 1u);
    return true;
}

/** Reads ALCHEMILLA_STATE_LOAD and ALCHEMILLA_STATE_SAVE. */
static void read_settings(void) {
    const char* load = getenv("ALCHEMILLA_STATE_LOAD");
    if (load && *load) {
        g_load = (Request){.wanted = true, .at_start = true};
        if (set_path(&g_load, "ALCHEMILLA_STATE_LOAD", load))
            read_load();
    }
    const char* save = getenv("ALCHEMILLA_STATE_SAVE");
    if (save && *save) {
        char* end = NULL;
        const u64 retrace = strtoull(save, &end, 10);
        if (end == save || *end != ':' || !end[1]) {
            fprintf(stderr, "ALCHEMILLA_STATE_SAVE=%s is not retrace:file; ignored\n", save);
        } else {
            g_timed_save = (Request){.wanted = true, .from_retrace = retrace};
            set_path(&g_timed_save, "ALCHEMILLA_STATE_SAVE", end + 1);
        }
    }
    refresh_wanted();
}

void state_init(const char* disc_id, void (*runner_state)(StateIo* io)) {
    snprintf(g_disc_id, sizeof(g_disc_id), "%.6s", disc_id);
    g_runner_state = runner_state;
    read_settings();
}

/** Returns whether no load and no save to a slot is waiting; tells the player when one is. */
static bool may_request(void) {
    if (!g_load.wanted && !g_save.wanted)
        return true;
    tell(g_load.wanted ? "a load is still waiting" : "a save is still waiting");
    return false;
}

/** Starts a request for the current slot unless a load or a save to a slot is waiting; returns whether it started. */
static bool request_slot(Request* request) {
    if (!may_request())
        return false;
    *request = (Request){.wanted = true, .in_slot = true};
    if (!slot_path(request->path)) {
        tell("no folder for save states: HOME is not set");
        request->wanted = false;
    }
    refresh_wanted();
    return request->wanted;
}

void state_request_save(void) {
    request_slot(&g_save);
}

void state_request_load(void) {
    if (request_slot(&g_load))
        read_load();
}

/** Makes slot the current one if there is such a slot. */
static void select_slot(uint32_t slot) {
    if (slot >= 1u && slot <= STATE_SLOTS)
        g_slot = slot;
}

bool state_request_save_slot(uint32_t slot) {
    const u32 before = g_slot;
    select_slot(slot);
    if (request_slot(&g_save))
        return true;
    g_slot = before;
    return false;
}

bool state_request_load_file(const char* path, uint32_t slot, bool patient) {
    if (!may_request())
        return false;
    g_load = (Request){.wanted = true, .at_start = patient};
    if (set_path(&g_load, "state", path))
        read_load();
    else
        tell("cannot load the state: its path is too long");
    refresh_wanted();
    if (g_load.wanted)
        select_slot(slot);
    return g_load.wanted;
}

const char* state_last_notice(void) {
    return g_notice;
}

const char* state_disc_id(void) {
    return g_disc_id;
}

void state_next_slot(void) {
    g_slot = g_slot % STATE_SLOTS + 1u;
    char text[32];
    snprintf(text, sizeof(text), "state slot %u", g_slot);
    tell(text);
}

/** Moves everything but the console's memory, which runner_state moves last. */
static void modules_state(StateIo* io) {
    timers_state(io);
    events_state(io);
    hooks_state(io);
    interp_state(io);
    locked_cache_state(io);
    ai_state(io);
    audio_state(io);
    rvlax_hooks_state(io);
    vi_state(io);
    kpad_hooks_state(io);
    wpad_state(io);
    nand_state(io);
    gxfifo_state(io);
    gx_sync_state(io);
    gx_state(io);
    gx_aurora_state(io);
}

/** Returns what keeps a state from being saved or loaded now, or NULL; waits for the decoder when all else is quiet. */
static const char* busy_reason(void) {
    if (!timers_retrace_running())
        return "the game has not started its display";
    if (events_busy())
        return "a callback of the game is running";
    if (hooks_busy())
        return "a watched call has not returned";
    if (rvlax_hooks_busy())
        return "the audio library is at work";
    if (nand_busy())
        return "a save file is open";
    if (inflate_hooks_busy())
        return "the game is unpacking data";
    if (!gx_aurora_state_ready())
        return "a drawing command is unfinished";
    return NULL;
}

/**
 * Sets the state a slot holds aside under a passing name written to aside, or leaves aside empty when there is none to
 * keep.
 */
static void set_aside(const Request* request, char* aside) {
    aside[0] = '\0';
    if (!request->in_slot || access(request->path, F_OK) != 0 ||
        snprintf(aside, PATH_SIZE, "%s.old", request->path) >= PATH_SIZE)
        return;
    unlink(aside);
    if (link(request->path, aside) != 0 && rename(request->path, aside) != 0)
        aside[0] = '\0';
}

/** Gives the state set aside its lasting name after a save that went well, or puts it back in the slot. */
static void keep_previous(const Request* request, const char* aside, bool saved) {
    if (!aside[0])
        return;
    char previous[PATH_SIZE + 16];
    const int stem = (int)(strlen(request->path) - strlen(".state"));
    snprintf(previous, sizeof(previous), "%.*s-before.state", stem, request->path);
    if (rename(aside, saved ? previous : request->path) == 0)
        unlink(aside);
}

/** Saves a state to the path of the request. */
static void save_now(Request* request) {
    StateIo io;
    state_io_save(&io);
    modules_state(&io);
    g_runner_state(&io);
    const char* problem = "the moment cannot be kept, or memory ran out";
    if (state_ok(&io)) {
        char aside[PATH_SIZE];
        set_aside(request, aside);
        problem = state_file_write(request->path, g_disc_id, io.data, io.size);
        keep_previous(request, aside, !problem);
    }
    char text[PATH_SIZE + 128];
    if (problem)
        snprintf(text, sizeof(text), "cannot save %s: %s", file_name(request->path), problem);
    else
        snprintf(text, sizeof(text), "saved %s", file_name(request->path));
    state_io_free(&io);
    if (!problem) {
        g_saves++;
        printf("[state] retrace %" PRIu64 " -> %s\n", timers_retraces(), request->path);
    }
    tell(text);
    finish(request);
}

/** Compares the parts of the state read with those a save made now would have. */
static LoadResult compare_parts(void) {
    StateIo now;
    state_io_save(&now);
    modules_state(&now);
    g_runner_state(&now);
    LoadResult result = LOAD_NO_COPY;
    if (state_ok(&now))
        result = state_same_sections(&now, g_loaded, g_loaded_size) ? LOAD_DONE : LOAD_NEVER;
    state_io_free(&now);
    return result;
}

/** Puts back what move saved in before; the run cannot go on when that fails. */
static void put_back(const StateIo* before, void (*move)(StateIo* io)) {
    StateIo back;
    state_io_load(&back, before->data, before->size);
    move(&back);
    if (state_ok(&back))
        return;
    fprintf(stderr, "error: the run cannot go on after a failed load\n");
    exit(1);
}

/** Loads the part move takes from io, or leaves that part as it was. */
static LoadResult load_part(StateIo* io, StateIo* before, void (*move)(StateIo* io)) {
    state_io_save(before);
    move(before);
    if (!state_ok(before))
        return LOAD_NO_COPY;
    move(io);
    if (state_ok(io))
        return LOAD_DONE;
    put_back(before, move);
    return LOAD_REFUSED;
}

/** Loads the state read for the request, all of it or nothing. */
static LoadResult load_now(void) {
    if (!g_load.fits) {
        const LoadResult parts = compare_parts();
        if (parts != LOAD_DONE)
            return parts;
        g_load.fits = true;
    }
    StateIo io;
    StateIo modules;
    StateIo runner;
    state_io_load(&io, g_loaded, g_loaded_size);
    LoadResult result = load_part(&io, &modules, modules_state);
    if (result == LOAD_DONE) {
        result = load_part(&io, &runner, g_runner_state);
        if (result != LOAD_DONE)
            put_back(&modules, modules_state);
        if (result == LOAD_REFUSED)
            result = LOAD_NEVER;
        state_io_free(&runner);
    }
    state_io_free(&modules);
    return result;
}

/** Ends a load that went well. */
static void loaded(void) {
    realtime_restart();
    g_loads++;
    printf("[state] retrace %" PRIu64 " <- %s\n", timers_retraces(), g_load.path);
    char text[PATH_SIZE + 128];
    snprintf(text, sizeof(text), "loaded %s", file_name(g_load.path));
    tell(text);
    free(g_loaded);
    g_loaded = NULL;
    finish(&g_load);
}

/** Gives up a request that found no quiet moment. */
static void give_up(Request* request, const char* what, const char* why) {
    char text[256];
    snprintf(text, sizeof(text), "cannot %s now: %s", what, why);
    tell(text);
    finish(request);
}

/** Carries out a request at a quiet moment; returns NULL when it is over, else why it has to wait. */
static const char* carry_out(Request* request) {
    if (request != &g_load) {
        save_now(request);
        return NULL;
    }
    const LoadResult result = load_now();
    if (result == LOAD_REFUSED && request->at_start) {
        request->next_try = request->frames + FRAMES_BETWEEN_TRIES;
        return "the game has not started its libraries, or the state does not fit this run";
    }
    if (result == LOAD_DONE)
        loaded();
    else
        give_up(request, "load",
                result == LOAD_NO_COPY ? "the moment cannot be kept, or memory ran out"
                                       : "the state does not fit this run");
    return NULL;
}

/** Tries a request once; new_frame tells the first step after a present. */
static void try_request(Request* request, bool new_frame) {
    if (!request->wanted || timers_retraces() < request->from_retrace)
        return;
    request->frames += new_frame;
    if (!new_frame && (request->at_start || request->frames < FRAMES_PATIENT))
        return;
    if (request->frames < request->next_try)
        return;
    const char* why = busy_reason();
    if (!why)
        why = carry_out(request);
    if (why && request->frames >= (request->at_start ? FRAMES_MAX_AT_START : FRAMES_MAX))
        give_up(request, request == &g_load ? "load" : "save", why);
}

void state_poll(void) {
    const u64 presents = gx_aurora_presents();
    const u64 frame = presents ? presents : timers_retraces();
    const bool new_frame = frame != g_frame_seen;
    g_frame_seen = frame;
    try_request(&g_load, new_frame);
    if (g_load.wanted)
        return;
    try_request(&g_save, new_frame);
    try_request(&g_timed_save, new_frame);
}

void state_report(void) {
    if (g_saves || g_loads)
        printf("save states   : %" PRIu64 " saved, %" PRIu64 " loaded\n", g_saves, g_loads);
    if (g_load.wanted)
        printf("save states   : the state to load was not loaded; the run ended before a quiet moment\n");
    if (g_save.wanted || g_timed_save.wanted)
        printf("save states   : a state asked for was not saved; the run ended before its moment\n");
    free(g_loaded);
    g_loaded = NULL;
}
