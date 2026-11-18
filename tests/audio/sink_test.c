// SPDX-License-Identifier: GPL-3.0-or-later
#define _DEFAULT_SOURCE
#include "audio_sink.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BASE 0x80100000u
#define IMAGE_SIZE 0x20000u

static int g_failures;
static uint8_t g_image[IMAGE_SIZE];
static int16_t g_out[AUDIO_SINK_FRAMES_MAX * 2u];
static uint32_t g_out_frames;
static uint32_t g_out_calls;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

static uint16_t load16(void* ctx, uint32_t address) {
    (void)ctx;
    return (uint16_t)((g_image[address - BASE] << 8) | g_image[address - BASE + 1u]);
}

static void output(void* ctx, const int16_t* samples, uint32_t frames) {
    (void)ctx;
    memcpy(g_out, samples, (size_t)frames * 4u);
    g_out_frames = frames;
    g_out_calls++;
}

/** Fills count pairs at address with (right, left) big-endian s16 values. */
static void fill(uint32_t address, uint32_t count, int16_t right, int16_t left) {
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t o = address - BASE + i * 4u;
        g_image[o] = (uint8_t)((uint16_t)right >> 8);
        g_image[o + 1u] = (uint8_t)right;
        g_image[o + 2u] = (uint8_t)((uint16_t)left >> 8);
        g_image[o + 3u] = (uint8_t)left;
    }
}

static void test_periods(void) {
    AudioSink s;
    audio_sink_init(&s, load16);
    audio_sink_set_output(&s, output, NULL);
    const uint32_t x = BASE, y = BASE + 0x400, z = BASE + 0x800, w = BASE + 0xC00;
    fill(x, 96, 1, 2);
    fill(y, 96, -3, 4);
    fill(z, 96, 7, 8);
    fill(w, 96, 9, -10);
    g_out_calls = 0;

    audio_sink_arm(&s, x, 0x180);
    audio_sink_period(&s);
    check(g_out_calls == 0 && s.periods_unfed == 0, "V1 nothing is sent before the DMA has started");
    audio_sink_arm(&s, x, 0x180);
    audio_sink_start(&s);
    audio_sink_period(&s);
    check(g_out_calls == 1 && g_out_frames == 96 && g_out[0] == 2 && g_out[1] == 1 && g_out[190] == 2 &&
              g_out[191] == 1,
          "V2 a buffer of (right 1, left 2) reaches the sink as (left 2, right 1), 96 frames");
    audio_sink_arm(&s, y, 0x180);
    audio_sink_period(&s);
    check(g_out_calls == 2 && g_out[0] == 4 && g_out[1] == -3,
          "V3 the next period plays the next buffer, signed values kept");
    audio_sink_arm(&s, z, 0x180);
    audio_sink_arm(&s, w, 0x180);
    audio_sink_period(&s);
    check(g_out_calls == 3 && g_out[0] == -10 && g_out[1] == 9,
          "V4 of two buffers armed in one period only the last plays");
    audio_sink_period(&s);
    check(g_out_calls == 3 && s.periods_unfed == 1,
          "V5 a period with no new arm sends nothing and counts one unfed period");
    audio_sink_period(&s);
    check(s.periods_unfed == 2, "V6 and again");
    audio_sink_arm(&s, x, 0x180);
    audio_sink_stop(&s);
    audio_sink_period(&s);
    check(g_out_calls == 3 && s.periods_unfed == 2, "V7 after stop nothing is sent and nothing counted");
    audio_sink_start(&s);
    audio_sink_period(&s);
    check(g_out_calls == 3 && s.periods_unfed == 3, "V8 the buffer armed before stop is forgotten");
    check(s.periods_sent == 3 && s.frames_sent == 288, "V9 counters");
    check(audio_sink_last_armed(&s) == x, "V9b the last armed buffer stays known after a period consumed it");
    audio_sink_arm(&s, z, 0x180);
    check(audio_sink_last_armed(&s) == z, "V9c a new arm replaces it");
}

static void test_lengths(void) {
    AudioSink s;
    audio_sink_init(&s, load16);
    audio_sink_set_output(&s, output, NULL);
    audio_sink_start(&s);
    fill(BASE, 192, 5, 6);
    g_out_calls = 0;
    audio_sink_arm(&s, BASE, 0x300);
    audio_sink_period(&s);
    check(g_out_frames == 192 && g_out[382] == 6 && g_out[383] == 5,
          "V10 another length passes through at its own size");
    audio_sink_arm(&s, BASE, 3);
    audio_sink_period(&s);
    check(g_out_calls == 1 && s.periods_unfed == 1, "V11 a length below one pair is not a buffer");
    audio_sink_arm(&s, BASE, 0);
    audio_sink_period(&s);
    check(g_out_calls == 1 && s.periods_unfed == 2, "V12 neither is a length of 0");
    audio_sink_arm(&s, BASE, 0x180);
    audio_sink_set_output(&s, NULL, NULL);
    audio_sink_period(&s);
    check(g_out_calls == 1 && s.periods_sent == 2, "V13 with no output the period is counted and dropped");
    audio_sink_set_output(&s, output, NULL);
    audio_sink_arm(&s, BASE, 0x20000);
    audio_sink_period(&s);
    check(g_out_frames == AUDIO_SINK_FRAMES_MAX && s.oversize == 1, "V14 an oversize buffer is cut and counted");
}

static void test_paths(void) {
    char root[] = "audio_sink_test_XXXXXX";
    char other[] = "audio_sink_test_XXXXXX";
    check(mkdtemp(root) && mkdtemp(other), "P0 temporary directories");
    char path[512];
    snprintf(path, sizeof(path), "%s/capture.wav", root);
    check(audio_sink_path_allowed(root, path), "P1 a file inside the private directory is allowed");
    snprintf(path, sizeof(path), "%s/../%s/capture.wav", root, other);
    check(!audio_sink_path_allowed(root, path), "P2 a path that climbs out of it is refused");
    snprintf(path, sizeof(path), "%s/capture.wav", other);
    check(!audio_sink_path_allowed(root, path), "P3 a sibling directory is refused");
    check(!audio_sink_path_allowed(root, "/tmp/capture.wav"), "P4 an unrelated directory is refused");
    check(!audio_sink_path_allowed(root, root), "P5 the directory itself is refused");
    snprintf(path, sizeof(path), "%s/.", root);
    check(!audio_sink_path_allowed(root, path), "P6 a dot is refused");
    snprintf(path, sizeof(path), "%s/..", root);
    check(!audio_sink_path_allowed(root, path), "P6b a dot-dot name is refused");
    snprintf(path, sizeof(path), "%s/", root);
    check(!audio_sink_path_allowed(root, path), "P6c a directory with a trailing slash is refused");
    snprintf(path, sizeof(path), "%s/missing/capture.wav", root);
    check(!audio_sink_path_allowed(root, path), "P7 a directory that does not exist is refused");
    char link[512];
    snprintf(link, sizeof(link), "%s/link", root);
    char target[512];
    snprintf(target, sizeof(target), "%s", other);
    check(symlink(target, link) == 0, "P8 symlink");
    snprintf(path, sizeof(path), "%s/link/capture.wav", root);
    check(!audio_sink_path_allowed(root, path), "P9 a link out of the directory is refused");
    char sibling[256];
    snprintf(sibling, sizeof(sibling), "%s2", root);
    check(mkdir(sibling, 0700) == 0, "P10 sibling with the same prefix");
    snprintf(path, sizeof(path), "%s/capture.wav", sibling);
    check(!audio_sink_path_allowed(root, path), "P11 a directory whose name starts with the same text is refused");
    check(!audio_sink_path_allowed(root, ""), "P12 an empty path is refused");

    snprintf(path, sizeof(path), "%s/capture.wav", root);
    char hidden[512];
    char other_real[256];
    check(realpath(other, other_real) != NULL, "W00 the real path of the outside directory");
    snprintf(hidden, sizeof(hidden), "%s/escape.wav", other_real);
    char linked[512];
    snprintf(linked, sizeof(linked), "%s/escape.wav", root);
    check(symlink(hidden, linked) == 0, "W0 a link inside the directory to a file outside it");
    check(audio_sink_path_allowed(root, linked), "W0b the name passes the directory check");
    check(audio_sink_open_wav(linked) == NULL, "W0c opening it is refused instead of following the link");
    check(access(hidden, F_OK) != 0, "W0d nothing was created outside the directory");
    unlink(linked);
    FILE* f = audio_sink_open_wav(path);
    check(f != NULL, "W1 the WAV opens");
    if (f) {
        const int16_t samples[6] = {1, -2, 300, -400, 5, 6};
        audio_sink_write_wav(f, samples, 3);
        check(audio_sink_close_wav(f), "W1b a clean close reports success");
        uint8_t bytes[64];
        FILE* r = fopen(path, "rb");
        const size_t n = r ? fread(bytes, 1, sizeof(bytes), r) : 0;
        if (r)
            fclose(r);
        check(n == 44 + 12 && memcmp(bytes, "RIFF", 4) == 0 && memcmp(bytes + 8, "WAVEfmt ", 8) == 0 &&
                  memcmp(bytes + 36, "data", 4) == 0,
              "W2 header and size");
        check(bytes[4] == 48 && bytes[40] == 12 && bytes[22] == 2 && bytes[24] == 0x00 && bytes[25] == 0x7D &&
                  bytes[34] == 16,
              "W3 sizes patched, 2 channels, 32000 Hz, 16 bits");
        check(bytes[44] == 1 && bytes[45] == 0 && bytes[46] == 0xFE && bytes[47] == 0xFF && bytes[48] == 0x2C &&
                  bytes[49] == 0x01,
              "W4 samples are little-endian, left first");
    }
    unlink(path);
    snprintf(path, sizeof(path), "%s/link", root);
    unlink(path);
    rmdir(sibling);
    rmdir(root);
    rmdir(other);
}

int main(void) {
    test_periods();
    test_lengths();
    test_paths();
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("audio sink test: all checks passed\n");
    return 0;
}
