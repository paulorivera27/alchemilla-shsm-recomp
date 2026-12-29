// SPDX-License-Identifier: GPL-3.0-or-later
#include "realtime.h"

#include "audio.h"
#include "pace.h"
#include "player_options.h"
#include "wpad.h"

#include <SDL3/SDL.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BYTES_PER_FRAME 4u
#define GUARD_STEP_NS 1000000ull
#define GUARD_MAX_NS 50000000ull
#define MIX_FRAMES 4096u

static bool g_started;
static bool g_paced;
static bool g_opened;
static Pace g_pace;
static SDL_AudioStream* g_stream;
static uint64_t g_blocks;
static uint64_t g_frames;
static uint64_t g_period_ns;
static uint64_t g_extra_ns;
static uint64_t g_level_ns;
static float g_ratio;
static float g_slowest;
static uint32_t g_volume = 100;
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

/** Queues frames of the block on the device stream with the Remote speaker mixed into a copy; false on a failure. */
static bool put_mixed(const int16_t* samples, uint32_t frames) {
    static int16_t mixed[MIX_FRAMES * 2u];
    for (uint32_t done = 0; done < frames;) {
        const uint32_t n = frames - done < MIX_FRAMES ? frames - done : MIX_FRAMES;
        memcpy(mixed, samples + done * 2u, n * BYTES_PER_FRAME);
        wpad_speaker_mix(mixed, n, AUDIO_SINK_RATE_HZ);
        if (!SDL_PutAudioStreamData(g_stream, mixed, (int)(n * BYTES_PER_FRAME)))
            return false;
        done += n;
    }
    return true;
}

/** Queues ns of silence on the device stream; false on a failure. */
static bool put_silence(uint64_t ns) {
    static const int16_t silence[MIX_FRAMES * 2u];
    for (uint64_t frames = ns * AUDIO_SINK_RATE_HZ / 1000000000ull; frames;) {
        const uint64_t n = frames < MIX_FRAMES ? frames : MIX_FRAMES;
        if (!SDL_PutAudioStreamData(g_stream, silence, (int)(n * BYTES_PER_FRAME)))
            return false;
        frames -= n;
    }
    return true;
}

/**
 * Keeps paced sound whole while the game falls short of the wall clock by up to the slowest playback speed: plays
 * slightly slower or faster while the mean queue is short or long. A larger shortfall or a stall still runs the queue
 * dry, which is then refilled with one stretch of silence.
 */
static void steady_queue(uint64_t queued) {
    const uint64_t cushion = pace_cushion_ns(queued, g_period_ns);
    if (cushion) {
        if (g_blocks)
            g_starved++;
        if (!put_silence(cushion))
            g_put_failures++;
        g_level_ns = PACE_CUSHION_NS + g_extra_ns;
    } else {
        g_level_ns = pace_queue_level(g_level_ns, queued);
    }
    const float ratio = pace_playback_ratio(g_level_ns, g_extra_ns);
    if (ratio != g_ratio && SDL_SetAudioStreamFrequencyRatio(g_stream, ratio))
        g_ratio = ratio;
    if (g_ratio < g_slowest)
        g_slowest = g_ratio;
}

/**
 * Live output of the sink: queues the block, with the Remote speaker mixed in, on the device stream. Paced, a full
 * queue is waited on for at most GUARD_MAX_NS and the block is then queued anyway; unpaced, the block is dropped when
 * pace_queue_action says so. The block itself is not changed, so a capture of the sink stays without the speaker.
 */
static void put_block(void* ctx, const int16_t* samples, uint32_t frames) {
    (void)ctx;
    const uint64_t queued = queued_ns();
    if (g_paced)
        steady_queue(queued);
    else if (queued < g_period_ns && g_blocks)
        g_starved++;
    PaceQueueAction action = pace_queue_action(g_paced, queued, g_extra_ns);
    for (uint64_t waited = 0; action == PACE_QUEUE_WAIT && waited < GUARD_MAX_NS; waited += GUARD_STEP_NS) {
        if (waited == 0)
            g_guard_waits++;
        pace_sleep_ns(GUARD_STEP_NS);
        action = pace_queue_action(g_paced, queued_ns(), g_extra_ns);
    }
    if (action == PACE_QUEUE_DROP) {
        g_dropped++;
        return;
    }
    if (!put_mixed(samples, frames)) {
        g_put_failures++;
        return;
    }
    g_blocks++;
    g_frames += frames;
}

void realtime_start(void) {
    const char* pace = getenv("ALCHEMILLA_PACE");
    g_paced = true;
    if (pace && strcmp(pace, "0") == 0)
        g_paced = false;
    else if (pace && *pace && strcmp(pace, "1") != 0)
        fprintf(stderr, "ALCHEMILLA_PACE=%s is not 0 or 1; pacing to the wall clock\n", pace);
    pace_init(&g_pace);
    g_volume = player_volume();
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
    if (g_volume != 100 && !SDL_SetAudioStreamGain(g_stream, (float)g_volume / 100.0f)) {
        fprintf(stderr, "[realtime] cannot set the volume (%s); playing at 100%%\n", SDL_GetError());
        g_volume = 100;
    }
    SDL_AudioSpec device = {0};
    int period = 0;
    g_period_ns = PACE_PERIOD_NS;
    if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(g_stream), &device, &period) && device.freq > 0 && period > 0)
        g_period_ns = (uint64_t)period * 1000000000ull / (uint64_t)device.freq;
    g_extra_ns = pace_queue_extra_ns(g_period_ns);
    g_level_ns = PACE_CUSHION_NS + g_extra_ns;
    g_ratio = 1.0f;
    g_slowest = 1.0f;
    g_opened = true;
    audio_set_live(put_block, NULL);
    wpad_speaker_set_live(true);
}

void realtime_set_volume(uint32_t percent) {
    if (g_stream && SDL_SetAudioStreamGain(g_stream, (float)percent / 100.0f))
        g_volume = percent;
}

void realtime_retrace(uint64_t retrace) {
    if (!g_started || !g_paced)
        return;
    const uint64_t rebases = g_pace.rebases;
    pace_sleep_ns(pace_retrace(&g_pace, retrace, pace_now_ns()));
    if (g_pace.rebases != rebases) {
        char queued[48] = "no audio";
        if (g_stream)
            snprintf(queued, sizeof(queued), "%" PRIu64 " ms of audio queued", queued_ns() / (uint64_t)1000000);
        fprintf(stderr,
                "[pace] r%" PRIu64 " restart, %" PRIu64 " ms behind, %s, %" PRIu64 " waits for a full queue so far\n",
                retrace, g_pace.last_late_ns / (uint64_t)1000000, queued, g_guard_waits);
    }
}

void realtime_stop(void) {
    if (!g_stream)
        return;
    audio_set_live(NULL, NULL);
    wpad_speaker_set_live(false);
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
    printf("live audio    : %s, %" PRIu64 " blocks (%" PRIu64 " frames), %" PRIu64
           " found the queue running dry, %" PRIu64 " dropped, %" PRIu64 " waits for a full queue, %" PRIu64
           " failed, slowest playback %.3f, volume %u%%\n",
           g_opened ? "on" : "off", g_blocks, g_frames, g_starved, g_dropped, g_guard_waits, g_put_failures,
           g_opened ? (double)g_slowest : 1.0, g_volume);
}

void realtime_restart(void) {
    if (!g_started)
        return;
    const uint64_t waits = g_pace.waits;
    const uint64_t rebases = g_pace.rebases;
    pace_init(&g_pace);
    g_pace.waits = waits;
    g_pace.rebases = rebases;
    if (g_stream)
        SDL_ClearAudioStream(g_stream);
    g_level_ns = PACE_CUSHION_NS + g_extra_ns;
}
