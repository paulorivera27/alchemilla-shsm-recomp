// SPDX-License-Identifier: GPL-3.0-or-later
#include "realtime.h"

#include "audio.h"
#include "pace.h"

#include <SDL3/SDL.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BYTES_PER_FRAME 4u
#define GUARD_STEP_NS 1000000ull
#define GUARD_MAX_NS 50000000ull

static bool g_started;
static bool g_paced;
static bool g_opened;
static Pace g_pace;
static SDL_AudioStream* g_stream;
static uint64_t g_blocks;
static uint64_t g_frames;
static uint64_t g_starved;
static uint64_t g_dropped;
static uint64_t g_guard_waits;
static uint64_t g_put_failures;

/** Returns how long the queued input of the stream lasts at the sink's rate. */
static uint64_t queued_ns(void) {
    const int bytes = SDL_GetAudioStreamQueued(g_stream);
    if (bytes <= 0)
        return 0;
    return (uint64_t)bytes / BYTES_PER_FRAME * 1000000000ull / AUDIO_SINK_RATE_HZ;
}

/**
 * Live output of the sink: queues the block on the device stream. Paced, a full queue is waited on for at most
 * GUARD_MAX_NS and the block is then queued anyway; unpaced, the block is dropped when pace_queue_action says so.
 */
static void put_block(void* ctx, const int16_t* samples, uint32_t frames) {
    (void)ctx;
    uint64_t queued = queued_ns();
    if (queued == 0 && g_blocks)
        g_starved++;
    PaceQueueAction action = pace_queue_action(g_paced, queued);
    for (uint64_t waited = 0; action == PACE_QUEUE_WAIT && waited < GUARD_MAX_NS; waited += GUARD_STEP_NS) {
        if (waited == 0)
            g_guard_waits++;
        pace_sleep_ns(GUARD_STEP_NS);
        action = pace_queue_action(g_paced, queued_ns());
    }
    if (action == PACE_QUEUE_DROP) {
        g_dropped++;
        return;
    }
    if (!SDL_PutAudioStreamData(g_stream, samples, (int)(frames * BYTES_PER_FRAME))) {
        g_put_failures++;
        return;
    }
    g_blocks++;
    g_frames += frames;
}

void realtime_start(void) {
    const char* pace = getenv("THAWMERE_PACE");
    g_paced = true;
    if (pace && strcmp(pace, "0") == 0)
        g_paced = false;
    else if (pace && *pace && strcmp(pace, "1") != 0)
        fprintf(stderr, "THAWMERE_PACE=%s is not 0 or 1; pacing to the wall clock\n", pace);
    pace_init(&g_pace);
    g_started = true;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        fprintf(stderr, "[realtime] no audio (%s); running silent\n", SDL_GetError());
        return;
    }
    const SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, (int)AUDIO_SINK_RATE_HZ};
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!g_stream || !SDL_ResumeAudioStreamDevice(g_stream)) {
        fprintf(stderr, "[realtime] cannot open the playback device (%s); running silent\n", SDL_GetError());
        if (g_stream)
            SDL_DestroyAudioStream(g_stream);
        g_stream = NULL;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return;
    }
    g_opened = true;
    audio_set_live(put_block, NULL);
}

void realtime_retrace(uint64_t retrace) {
    if (g_started && g_paced)
        pace_sleep_ns(pace_retrace(&g_pace, retrace, pace_now_ns()));
}

void realtime_stop(void) {
    if (!g_stream)
        return;
    audio_set_live(NULL, NULL);
    SDL_DestroyAudioStream(g_stream);
    g_stream = NULL;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void realtime_report(void) {
    if (!g_started)
        return;
    printf("pace          : %s, %" PRIu64 " waits, %" PRIu64 " restarts after falling more than %" PRIu64
           " ms behind\n",
           g_paced ? "wall clock" : "off", g_pace.waits, g_pace.rebases, (uint64_t)(PACE_LATE_NS / 1000000ull));
    printf("live audio    : %s, %" PRIu64 " blocks (%" PRIu64 " frames), %" PRIu64 " found the queue empty, %" PRIu64
           " dropped, %" PRIu64 " waits for a full queue, %" PRIu64 " failed\n",
           g_opened ? "on" : "off", g_blocks, g_frames, g_starved, g_dropped, g_guard_waits, g_put_failures);
}
