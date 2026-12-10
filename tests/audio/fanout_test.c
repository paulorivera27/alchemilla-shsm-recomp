// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BUFFER 0x80200000u
#define FRAMES 8u

static int g_failures;
static int16_t g_live[FRAMES * 2u * 4u];
static uint32_t g_live_frames;
static uint32_t g_live_calls;
static void* g_live_ctx;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

/** Records what the live output receives. */
static void live(void* ctx, const int16_t* samples, uint32_t frames) {
    g_live_ctx = ctx;
    if (g_live_frames + frames <= sizeof(g_live) / sizeof(g_live[0]) / 2u)
        memcpy(g_live + 2u * g_live_frames, samples, frames * 4u);
    g_live_frames += frames;
    g_live_calls++;
}

/** Fills the buffer with made-up pairs (right first, as the audio interface plays them) and plays one period. */
static void play(CPUState* cpu, int16_t base) {
    for (uint32_t i = 0; i < FRAMES; i++) {
        mem_write16(cpu, BUFFER + i * 4u, (u16)(int16_t)(base + (int16_t)(2 * i)));
        mem_write16(cpu, BUFFER + i * 4u + 2u, (u16)(int16_t)(base + (int16_t)(2 * i + 1)));
    }
    AudioSink* sink = audio_sink_for(cpu);
    audio_sink_arm(sink, BUFFER, FRAMES * 4u);
    audio_sink_period(sink);
}

/** Returns the size of a file, or -1. */
static long file_size(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fclose(f);
    return size;
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    char root[] = "fanout_test_XXXXXX";
    check(mkdtemp(root) != NULL, "F0 temporary directory");
    char path[256];
    snprintf(path, sizeof(path), "%s/capture.wav", root);

    AudioSink* sink = audio_sink_for(&cpu);
    audio_sink_start(sink);
    play(&cpu, 100);
    check(sink->output == NULL && sink->periods_sent == 1, "F1 with no output the period is counted and dropped");

    int marker = 0;
    audio_set_live(live, &marker);
    play(&cpu, 200);
    check(g_live_calls == 1 && g_live_frames == FRAMES && g_live_ctx == &marker, "F2 live alone receives the block");
    check(g_live[0] == 201 && g_live[1] == 200 && g_live[14] == 215 && g_live[15] == 214,
          "F3 live samples are left first in host order");

    check(audio_sink_to_wav(root, path), "F4 a capture opens next to live output");
    play(&cpu, 300);
    check(g_live_calls == 2 && g_live_frames == 2u * FRAMES, "F5 live still receives with a capture open");
    check(g_live[16] == 301 && g_live[17] == 300, "F6 the second block reaches live output in order");

    audio_set_live(NULL, &marker);
    play(&cpu, 400);
    check(g_live_calls == 2, "F7 a removed live output receives nothing more");
    audio_set_live(live, &marker);
    play(&cpu, 500);
    check(g_live_calls == 3 && g_live[32] == 501, "F8 live can be set again");

    audio_sink_finish();
    check(file_size(path) == 44 + 3 * (long)FRAMES * 4, "F9 the capture holds the three blocks played while open");
    play(&cpu, 600);
    check(g_live_calls == 4 && g_live[48] == 601, "F10 finishing the capture keeps live output");
    const long size = file_size(path);
    check(size == 44 + 3 * (long)FRAMES * 4, "F11 nothing reaches the closed capture");

    audio_set_live(NULL, NULL);
    play(&cpu, 700);
    check(g_live_calls == 4 && sink->output == NULL, "F12 with both outputs gone the sink has no output");

    remove(path);
    rmdir(root);
    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "fanout test: %d failed\n", g_failures);
        return 1;
    }
    puts("fanout test: all checks passed");
    return 0;
}
