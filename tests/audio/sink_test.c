// SPDX-License-Identifier: GPL-3.0-or-later
#define _DEFAULT_SOURCE
#define _FILE_OFFSET_BITS 64
#include "audio_sink.h"
#include "test_util.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BASE 0x80100000u
#define IMAGE_SIZE 0x20000u

static uint8_t g_image[IMAGE_SIZE];
static int16_t g_out[AUDIO_SINK_FRAMES_MAX * 2u];
static uint32_t g_out_frames;
static uint32_t g_out_calls;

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
    check(g_out_calls == 0 && s.periods_unfed == 0, "nothing is sent before the DMA has started");
    audio_sink_arm(&s, x, 0x180);
    audio_sink_start(&s);
    audio_sink_period(&s);
    check(g_out_calls == 1 && g_out_frames == 96 && g_out[0] == 2 && g_out[1] == 1 && g_out[190] == 2 &&
              g_out[191] == 1,
          "a buffer of (right 1, left 2) reaches the sink as (left 2, right 1), 96 frames");
    audio_sink_arm(&s, y, 0x180);
    audio_sink_period(&s);
    check(g_out_calls == 2 && g_out[0] == 4 && g_out[1] == -3,
          "the next period plays the next buffer, signed values kept");
    audio_sink_arm(&s, z, 0x180);
    audio_sink_arm(&s, w, 0x180);
    audio_sink_period(&s);
    check(g_out_calls == 3 && g_out[0] == -10 && g_out[1] == 9,
          "of two buffers armed in one period only the last plays");
    audio_sink_period(&s);
    check(g_out_calls == 3 && s.periods_unfed == 1,
          "a period with no new arm sends nothing and counts one unfed period");
    audio_sink_period(&s);
    check(s.periods_unfed == 2, "and again");
    audio_sink_arm(&s, x, 0x180);
    audio_sink_stop(&s);
    audio_sink_period(&s);
    check(g_out_calls == 3 && s.periods_unfed == 2, "after stop nothing is sent and nothing counted");
    audio_sink_start(&s);
    audio_sink_period(&s);
    check(g_out_calls == 3 && s.periods_unfed == 3, "the buffer armed before stop is forgotten");
    check(s.periods_sent == 3 && s.frames_sent == 288, "counters");
    check(audio_sink_last_armed(&s) == x, "the last armed buffer stays known after a period consumed it");
    audio_sink_arm(&s, z, 0x180);
    check(audio_sink_last_armed(&s) == z, "a new arm replaces it");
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
    check(g_out_frames == 192 && g_out[382] == 6 && g_out[383] == 5, "another length passes through at its own size");
    audio_sink_arm(&s, BASE, 3);
    audio_sink_period(&s);
    check(g_out_calls == 1 && s.periods_unfed == 1, "a length below one pair is not a buffer");
    audio_sink_arm(&s, BASE, 0);
    audio_sink_period(&s);
    check(g_out_calls == 1 && s.periods_unfed == 2, "neither is a length of 0");
    audio_sink_arm(&s, BASE, 0x180);
    audio_sink_set_output(&s, NULL, NULL);
    audio_sink_period(&s);
    check(g_out_calls == 1 && s.periods_sent == 2, "with no output the period is counted and dropped");
    audio_sink_set_output(&s, output, NULL);
    audio_sink_arm(&s, BASE, 0x20000);
    audio_sink_period(&s);
    check(g_out_frames == AUDIO_SINK_FRAMES_MAX && s.oversize == 1, "an oversize buffer is cut and counted");
}

static void test_paths(void) {
    char root[] = "audio_sink_test_XXXXXX";
    char other[] = "audio_sink_test_XXXXXX";
    check(mkdtemp(root) && mkdtemp(other), "temporary directories");
    char path[512];
    snprintf(path, sizeof(path), "%s/capture.wav", root);
    check(audio_sink_path_allowed(root, path), "a file inside the private directory is allowed");
    snprintf(path, sizeof(path), "%s/../%s/capture.wav", root, other);
    check(!audio_sink_path_allowed(root, path), "a path that climbs out of it is refused");
    snprintf(path, sizeof(path), "%s/capture.wav", other);
    check(!audio_sink_path_allowed(root, path), "a sibling directory is refused");
    check(!audio_sink_path_allowed(root, "/tmp/capture.wav"), "an unrelated directory is refused");
    check(!audio_sink_path_allowed(root, root), "the directory itself is refused");
    snprintf(path, sizeof(path), "%s/.", root);
    check(!audio_sink_path_allowed(root, path), "a dot is refused");
    snprintf(path, sizeof(path), "%s/..", root);
    check(!audio_sink_path_allowed(root, path), "a dot-dot name is refused");
    snprintf(path, sizeof(path), "%s/", root);
    check(!audio_sink_path_allowed(root, path), "a directory with a trailing slash is refused");
    snprintf(path, sizeof(path), "%s/missing/capture.wav", root);
    check(!audio_sink_path_allowed(root, path), "a directory that does not exist is refused");
    char link[512];
    snprintf(link, sizeof(link), "%s/link", root);
    char target[512];
    snprintf(target, sizeof(target), "%s", other);
    check(symlink(target, link) == 0, "symlink");
    snprintf(path, sizeof(path), "%s/link/capture.wav", root);
    check(!audio_sink_path_allowed(root, path), "a link out of the directory is refused");
    char sibling[256];
    snprintf(sibling, sizeof(sibling), "%s2", root);
    check(mkdir(sibling, 0700) == 0, "sibling with the same prefix");
    snprintf(path, sizeof(path), "%s/capture.wav", sibling);
    check(!audio_sink_path_allowed(root, path), "a directory whose name starts with the same text is refused");
    check(!audio_sink_path_allowed(root, ""), "an empty path is refused");

    snprintf(path, sizeof(path), "%s/capture.wav", root);
    char hidden[512];
    char other_real[256];
    check(realpath(other, other_real) != NULL, "the real path of the outside directory");
    snprintf(hidden, sizeof(hidden), "%s/escape.wav", other_real);
    char linked[512];
    snprintf(linked, sizeof(linked), "%s/escape.wav", root);
    check(symlink(hidden, linked) == 0, "a link inside the directory to a file outside it");
    check(audio_sink_path_allowed(root, linked), "the name passes the directory check");
    check(audio_sink_open_wav(linked) == NULL, "opening it is refused instead of following the link");
    check(access(hidden, F_OK) != 0, "nothing was created outside the directory");
    unlink(linked);
    FILE* f = audio_sink_open_wav(path);
    check(f != NULL, "the WAV opens");
    if (f) {
        const int16_t samples[6] = {1, -2, 300, -400, 5, 6};
        audio_sink_write_wav(f, samples, 3);
        check(audio_sink_close_wav(f), "a clean close reports success");
        uint8_t bytes[64];
        FILE* r = fopen(path, "rb");
        const size_t n = r ? fread(bytes, 1, sizeof(bytes), r) : 0;
        if (r)
            fclose(r);
        check(n == 44 + 12 && memcmp(bytes, "RIFF", 4) == 0 && memcmp(bytes + 8, "WAVEfmt ", 8) == 0 &&
                  memcmp(bytes + 36, "data", 4) == 0,
              "header and size");
        check(bytes[4] == 48 && bytes[40] == 12 && bytes[22] == 2 && bytes[24] == 0x00 && bytes[25] == 0x7D &&
                  bytes[34] == 16,
              "sizes patched, 2 channels, 32000 Hz, 16 bits");
        check(bytes[44] == 1 && bytes[45] == 0 && bytes[46] == 0xFE && bytes[47] == 0xFF && bytes[48] == 0x2C &&
                  bytes[49] == 0x01,
              "samples are little-endian, left first");
    }
    unlink(path);
    snprintf(path, sizeof(path), "%s/link", root);
    unlink(path);
    rmdir(sibling);
    rmdir(root);
    rmdir(other);
}

static void test_links(void) {
    char root[] = "audio_sink_test_XXXXXX";
    char other[] = "audio_sink_test_XXXXXX";
    check(mkdtemp(root) && mkdtemp(other), "temporary directories");
    char other_real[256];
    check(realpath(other, other_real) != NULL, "the real path of the outside directory");
    char path[512];
    char made[512];

    snprintf(path, sizeof(path), "%s/dangling.wav", root);
    snprintf(made, sizeof(made), "%s/created.wav", other_real);
    check(symlink(made, path) == 0, "a dangling link inside the directory");
    check(audio_sink_open_wav(path) == NULL && audio_sink_open_wav_in(root, path) == NULL,
          "a dangling link as the file name is refused");
    check(access(made, F_OK) != 0, "and its target was not created");

    snprintf(path, sizeof(path), "%s/dirlink.wav", root);
    check(symlink(other_real, path) == 0, "a link to a directory as the file name");
    check(audio_sink_open_wav(path) == NULL && audio_sink_open_wav_in(root, path) == NULL, "it is refused");

    snprintf(path, sizeof(path), "%s/inner.wav", root);
    FILE* inner = audio_sink_open_wav(path);
    check(inner != NULL && audio_sink_close_wav(inner), "a file inside the directory");
    char inner_link[512];
    snprintf(inner_link, sizeof(inner_link), "%s/inner_link.wav", root);
    check(symlink("inner.wav", inner_link) == 0, "a relative link to it");
    check(audio_sink_open_wav(inner_link) == NULL && audio_sink_open_wav_in(root, inner_link) == NULL,
          "a link to a file inside the same directory is refused as the file name");

    char sub[512];
    snprintf(sub, sizeof(sub), "%s/sub", root);
    check(mkdir(sub, 0700) == 0, "a nested directory");
    char sub_link[512];
    snprintf(sub_link, sizeof(sub_link), "%s/sub/out", root);
    check(symlink(other_real, sub_link) == 0, "a link in it that leads out of the directory");
    snprintf(path, sizeof(path), "%s/sub/out/capture.wav", root);
    snprintf(made, sizeof(made), "%s/capture.wav", other_real);
    check(!audio_sink_path_allowed(root, path), "a linked directory component is refused by the path check");
    check(audio_sink_open_wav_in(root, path) == NULL && access(made, F_OK) != 0,
          "and by the confined open, which creates nothing outside");
    snprintf(path, sizeof(path), "%s/link_up/capture.wav", root);
    char up_link[512];
    snprintf(up_link, sizeof(up_link), "%s/link_up", root);
    check(symlink(other_real, up_link) == 0, "a link in the directory itself");
    check(audio_sink_open_wav_in(root, path) == NULL && access(made, F_OK) != 0,
          "the confined open refuses it as well");

    snprintf(path, sizeof(path), "%s/sub/capture.wav", root);
    FILE* good = audio_sink_open_wav_in(root, path);
    check(good != NULL && audio_sink_close_wav(good), "the confined open accepts a file in a nested directory");
    snprintf(path, sizeof(path), "%s/capture.wav", other_real);
    check(audio_sink_open_wav_in(root, path) == NULL && access(path, F_OK) != 0,
          "and refuses a file in an unrelated directory");

    snprintf(path, sizeof(path), "%s/sub/capture.wav", root);
    unlink(path);
    unlink(sub_link);
    unlink(up_link);
    rmdir(sub);
    snprintf(path, sizeof(path), "%s/dangling.wav", root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/dirlink.wav", root);
    unlink(path);
    unlink(inner_link);
    snprintf(path, sizeof(path), "%s/inner.wav", root);
    unlink(path);
    rmdir(root);
    rmdir(other);
}

static void test_slots(void) {
    char root[] = "audio_sink_test_XXXXXX";
    check(mkdtemp(root) != NULL, "temporary directory");
    char path[512];
    FILE* open_files[4];
    for (uint32_t i = 0; i < 4; i++) {
        snprintf(path, sizeof(path), "%s/slot%u.wav", root, i);
        open_files[i] = audio_sink_open_wav_in(root, path);
        check(open_files[i] != NULL, "four sinks open at once");
    }
    char kept[512];
    snprintf(kept, sizeof(kept), "%s/kept.wav", root);
    FILE* made = fopen(kept, "wb");
    check(made != NULL && fwrite("0123456789", 1, 10, made) == 10 && fclose(made) == 0, "an existing file");
    check(audio_sink_open_wav(kept) == NULL && audio_sink_open_wav_in(root, kept) == NULL,
          "a fifth sink does not open");
    uint8_t bytes[32];
    FILE* r = fopen(kept, "rb");
    const size_t n = r ? fread(bytes, 1, sizeof(bytes), r) : 0;
    if (r)
        fclose(r);
    check(n == 10 && memcmp(bytes, "0123456789", 10) == 0, "and the existing file keeps its size and content");
    check(open_files[1] && audio_sink_close_wav(open_files[1]), "closing one sink");
    FILE* again = audio_sink_open_wav_in(root, kept);
    check(again != NULL, "frees a place for another");
    if (again)
        check(audio_sink_close_wav(again), "which closes clean");
    check(open_files[2] && fclose(open_files[2]) == 0, "a stream closed by fclose releases its place too");
    FILE* third = audio_sink_open_wav(kept);
    check(third != NULL, "so another sink opens");
    if (third)
        audio_sink_close_wav(third);
    for (uint32_t i = 0; i < 4; i++)
        if (open_files[i] && i != 1 && i != 2)
            audio_sink_close_wav(open_files[i]);
    for (uint32_t i = 0; i < 4; i++) {
        snprintf(path, sizeof(path), "%s/slot%u.wav", root, i);
        unlink(path);
    }
    unlink(kept);
    rmdir(root);
}

static uint32_t g_write_calls;
static uint32_t g_write_mode;
static uint32_t g_seek_fail;

/** A write that takes at most three bytes per call, fails once with EINTR, and returns 0 in mode 2. */
static ssize_t limited_write(int fd, const void* buffer, size_t size) {
    g_write_calls++;
    if (g_write_mode == 2)
        return 0;
    if (g_write_calls == 1) {
        errno = EINTR;
        return -1;
    }
    return write(fd, buffer, size < 3 ? size : 3);
}

/** A write that fails once with EIO when armed in mode 3, then passes through. */
static ssize_t flaky_write(int fd, const void* buffer, size_t size) {
    if (g_write_mode == 3) {
        g_write_mode = 0;
        errno = EIO;
        return -1;
    }
    return write(fd, buffer, size);
}

static int64_t failing_seek(int fd, int64_t offset, int whence) {
    return g_seek_fail ? (int64_t)-1 : (int64_t)lseek(fd, (off_t)offset, whence);
}

static void test_io_errors(void) {
    char root[] = "audio_sink_test_XXXXXX";
    check(mkdtemp(root) != NULL, "temporary directory");
    char path[512];
    snprintf(path, sizeof(path), "%s/io.wav", root);
    int16_t samples[8] = {1, -2, 300, -400, 5, 6, 7, 8};
    uint8_t bytes[64];

    alarm(20);
    g_write_calls = 0;
    g_write_mode = 1;
    audio_sink_set_io_hooks(limited_write, NULL);
    FILE* f = audio_sink_open_wav(path);
    check(f != NULL, "the WAV opens");
    if (f) {
        audio_sink_write_wav(f, samples, 4);
        check(audio_sink_close_wav(f), "partial writes and an interrupted call are retried to the end");
        FILE* r = fopen(path, "rb");
        const size_t n = r ? fread(bytes, 1, sizeof(bytes), r) : 0;
        if (r)
            fclose(r);
        check(n == 44 + 16 && bytes[40] == 16 && bytes[44] == 1 && bytes[45] == 0 && bytes[46] == 0xFE &&
                  bytes[59] == 0 && bytes[58] == 8,
              "and every byte arrives");
        check(g_write_calls > 10, "through many short writes");
    }

    g_write_calls = 0;
    g_write_mode = 2;
    f = audio_sink_open_wav(path);
    if (f) {
        audio_sink_write_wav(f, samples, 4);
        check(!audio_sink_close_wav(f), "a write call that returns 0 ends as an error, not a loop");
    } else {
        check(true, "the open itself failed on the zero-byte write");
    }
    audio_sink_set_io_hooks(NULL, NULL);
    alarm(0);

    g_seek_fail = 1;
    audio_sink_set_io_hooks(NULL, failing_seek);
    f = audio_sink_open_wav(path);
    if (f) {
        audio_sink_write_wav(f, samples, 4);
        check(!audio_sink_close_wav(f), "a stream whose position cannot be read drops its writes and closes false");
    }
    struct stat info;
    check(stat(path, &info) == 0 && info.st_size == 44, "and no sample reached the file");
    g_seek_fail = 0;
    audio_sink_set_io_hooks(NULL, failing_seek);
    f = audio_sink_open_wav(path);
    if (f) {
        audio_sink_write_wav(f, samples, 4);
        g_seek_fail = 1;
        check(!audio_sink_close_wav(f), "a header that cannot be written back closes false");
    }
    g_seek_fail = 0;
    g_write_mode = 0;
    audio_sink_set_io_hooks(flaky_write, NULL);
    f = audio_sink_open_wav(path);
    if (f) {
        const int16_t second[8] = {0x2222, 0x2222, 0x2222, 0x2222, 0x2222, 0x2222, 0x2222, 0x2222};
        const int16_t third[8] = {0x3333, 0x3333, 0x3333, 0x3333, 0x3333, 0x3333, 0x3333, 0x3333};
        audio_sink_write_wav(f, samples, 4);
        g_write_mode = 3;
        audio_sink_write_wav(f, second, 4);
        audio_sink_write_wav(f, third, 4);
        check(!audio_sink_close_wav(f), "a failed write is counted as a drop and the close reports it");
        uint8_t body[128];
        FILE* r = fopen(path, "rb");
        const size_t n = r ? fread(body, 1, sizeof(body), r) : 0;
        if (r)
            fclose(r);
        bool appended = false;
        for (size_t i = 44; i + 1 < n; i++)
            appended = appended || (body[i] == 0x33 && body[i + 1] == 0x33);
        check(n >= 44 && !appended, "and the write after it is not appended behind the gap");
    }
    g_write_mode = 0;
    f = audio_sink_open_wav(path);
    if (f) {
        audio_sink_write_wav(f, samples, 4);
        g_write_mode = 3;
        const uint8_t direct[16] = {0};
        fwrite(direct, 1, sizeof(direct), f);
        fflush(f);
        check(ferror(f) != 0, "a write failure made on the stream itself sets its error flag");
        g_write_mode = 0;
        audio_sink_write_wav(f, samples, 4);
        check(!audio_sink_close_wav(f), "and the close reports it although every later step succeeds");
    }
    g_write_mode = 0;
    audio_sink_set_io_hooks(NULL, NULL);
    f = audio_sink_open_wav(path);
    check(f != NULL, "the hooks are restored");
    if (f)
        audio_sink_close_wav(f);

    unlink(path);
    rmdir(root);
}

/** Opens path as a sink with stderr redirected to a file and returns whether the refusal message was printed. */
static bool refusal_reported(const char* path, FILE** opened) {
    char name[] = "audio_sink_stderr_XXXXXX";
    const int capture = mkstemp(name);
    const int saved = capture < 0 ? -1 : dup(2);
    if (capture < 0 || saved < 0) {
        if (capture >= 0) {
            close(capture);
            unlink(name);
        }
        return false;
    }
    fflush(stderr);
    dup2(capture, 2);
    *opened = audio_sink_open_wav(path);
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    char text[256] = "";
    const ssize_t n = pread(capture, text, sizeof(text) - 1, 0);
    close(capture);
    unlink(name);
    return n > 0 && strstr(text, "is not a regular file") != NULL;
}

static void test_non_regular(void) {
    alarm(20);
    FILE* device = NULL;
    check(refusal_reported("/dev/null", &device) && device == NULL, "a device is refused, with the reason");
    char root[] = "audio_sink_test_XXXXXX";
    check(mkdtemp(root) != NULL, "temporary directory");
    char path[512];
    snprintf(path, sizeof(path), "%s/pipe.wav", root);
    check(mkfifo(path, 0600) == 0, "a FIFO");
    check(audio_sink_open_wav(path) == NULL && audio_sink_open_wav_in(root, path) == NULL,
          "a FIFO without a reader is refused without blocking");
    const int reader = open(path, O_RDONLY | O_NONBLOCK);
    check(reader >= 0, "a reader on the FIFO");
    FILE* pipe_sink = NULL;
    check(refusal_reported(path, &pipe_sink) && pipe_sink == NULL && audio_sink_open_wav_in(root, path) == NULL,
          "a FIFO with a reader is refused as not regular, with the reason, without blocking");
    FILE* f = NULL;
    snprintf(path, sizeof(path), "%s/regular.wav", root);
    f = audio_sink_open_wav(path);
    check(f != NULL && audio_sink_close_wav(f), "a regular file still opens after the refusals");
    if (reader >= 0)
        close(reader);
    alarm(0);
    unlink(path);
    snprintf(path, sizeof(path), "%s/pipe.wav", root);
    unlink(path);
    rmdir(root);
}

static uint32_t le32(const uint8_t* bytes);
static bool read_header(const char* path, uint8_t header[44]);

static void test_long_write(void) {
    char root[] = "audio_sink_test_XXXXXX";
    check(mkdtemp(root) != NULL, "temporary directory");
    char path[512];
    snprintf(path, sizeof(path), "%s/long_write.wav", root);
    const uint32_t frames = 2u * AUDIO_SINK_FRAMES_MAX + 5u;
    int16_t* samples = (int16_t*)malloc((size_t)frames * 2u * sizeof(int16_t));
    check(samples != NULL, "sample memory");
    FILE* f = samples ? audio_sink_open_wav(path) : NULL;
    if (f) {
        for (uint32_t i = 0; i < frames * 2u; i++)
            samples[i] = (int16_t)(i & 0x7FFFu);
        audio_sink_write_wav(f, samples, frames);
        check(audio_sink_close_wav(f), "a write of more frames than one piece closes clean");
        struct stat info;
        uint8_t header[44];
        check(stat(path, &info) == 0 && info.st_size == 44 + (off_t)frames * 4 && read_header(path, header) &&
                  le32(header + 40) == frames * 4u,
              "and every frame is in the file");
    } else if (f == NULL && samples) {
        check(false, "the WAV opens");
    }
    free(samples);
    unlink(path);
    rmdir(root);
}

static void test_truncation(void) {
    char root[] = "audio_sink_test_XXXXXX";
    check(mkdtemp(root) != NULL, "temporary directory");
    char path[512];
    snprintf(path, sizeof(path), "%s/long.wav", root);
    FILE* made = fopen(path, "wb");
    uint8_t filler[100];
    memset(filler, 'x', sizeof(filler));
    check(made != NULL && fwrite(filler, 1, sizeof(filler), made) == sizeof(filler) && fclose(made) == 0,
          "an existing file of 100 bytes");
    FILE* f = audio_sink_open_wav(path);
    check(f != NULL && audio_sink_close_wav(f), "it opens and closes");
    struct stat info;
    check(stat(path, &info) == 0 && info.st_size == 44, "and holds only the header of the new capture");
    unlink(path);
    rmdir(root);
}

static uint32_t le32(const uint8_t* bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/** Reads the 44-byte header of the file at path into header; false when it is shorter. */
static bool read_header(const char* path, uint8_t header[44]) {
    FILE* r = fopen(path, "rb");
    const size_t n = r ? fread(header, 1, 44, r) : 0;
    if (r)
        fclose(r);
    return n == 44;
}

/** Returns true when a file in the current directory that skips 64 MB with a seek does not take that space on disk. */
static bool sparse_files_work(void) {
    char name[] = "audio_sink_probe_XXXXXX";
    const int fd = mkstemp(name);
    if (fd < 0)
        return false;
    struct stat info;
    const bool sparse = lseek(fd, 64 * 1024 * 1024, SEEK_SET) >= 0 && write(fd, "x", 1) == 1 && fstat(fd, &info) == 0 &&
                        (uint64_t)info.st_blocks * 512u < 1024u * 1024u;
    close(fd);
    unlink(name);
    return sparse;
}

static void test_size_limit(void) {
    char root[] = "audio_sink_test_XXXXXX";
    check(mkdtemp(root) != NULL, "temporary directory");
    char path[512];
    snprintf(path, sizeof(path), "%s/limit.wav", root);
    static int16_t samples[4 * 2 * 100];
    for (uint32_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++)
        samples[i] = (int16_t)(i + 1u);
    uint8_t header[44];

    audio_sink_set_wav_limit(1000);
    FILE* f = audio_sink_open_wav(path);
    check(f != NULL, "the WAV opens");
    if (f) {
        audio_sink_write_wav(f, samples, 100);
        audio_sink_write_wav(f, samples, 100);
        audio_sink_write_wav(f, samples, 60);
        audio_sink_write_wav(f, samples, 1);
        check(ftell(f) == 44 + 800, "a write that would pass the limit is dropped whole, and so are later ones");
        check(!audio_sink_close_wav(f), "closing reports the dropped pieces");
        check(read_header(path, header) && le32(header + 40) == 800 && le32(header + 4) == 836,
              "the header holds the size actually written");
    }

    audio_sink_set_wav_limit(800);
    f = audio_sink_open_wav(path);
    check(f != NULL, "the WAV opens again");
    if (f) {
        audio_sink_write_wav(f, samples, 100);
        audio_sink_write_wav(f, samples, 100);
        check(ftell(f) == 44 + 800 && audio_sink_close_wav(f), "data up to exactly the limit is kept and closes clean");
        check(read_header(path, header) && le32(header + 40) == 800, "with a matching header");
    }

    audio_sink_set_wav_limit(0);
    f = audio_sink_open_wav(path);
    check(f != NULL, "the WAV opens with the default limit");
    const uint32_t largest = 0xFFFFFFFFu - 36u;
    const bool sparse = sparse_files_work();
    if (!sparse)
        fprintf(stderr,
                "note: a 64 MB seek is not sparse in this directory, the checks at the 4 GB limit are skipped\n");
    if (f && sparse && fseeko(f, (off_t)(44 + (uint64_t)largest - 8u), SEEK_SET) == 0) {
        audio_sink_write_wav(f, samples, 1);
        audio_sink_write_wav(f, samples, 1);
        audio_sink_write_wav(f, samples, 1);
        check(ftello(f) == (off_t)(44 + (uint64_t)largest), "the default limit keeps the sizes inside 32 bits");
        check(!audio_sink_close_wav(f), "and closing reports the dropped write");
        check(read_header(path, header) && le32(header + 40) == largest && le32(header + 4) == 0xFFFFFFFFu,
              "the header sizes are the largest a 32-bit field holds");
        f = audio_sink_open_wav(path);
        const uint32_t aligned = largest & ~3u;
        if (f && fseeko(f, (off_t)(44 + (uint64_t)aligned - 4u), SEEK_SET) == 0) {
            audio_sink_write_wav(f, samples, 1);
            audio_sink_write_wav(f, samples, 1);
            check(ftello(f) == (off_t)(44 + (uint64_t)aligned),
                  "a frame that ends on the largest frame-aligned size is kept and the next one is dropped");
            check(!audio_sink_close_wav(f), "closing reports the dropped frame");
            check(read_header(path, header) && le32(header + 40) == aligned && le32(header + 4) == aligned + 36u,
                  "the header sizes follow the data actually written");
        } else {
            check(false, "the file opens and seeks");
            if (f)
                audio_sink_close_wav(f);
        }
    } else if (f) {
        audio_sink_close_wav(f);
        if (sparse)
            fprintf(stderr, "note: the seek to 4 GB failed, the checks at the 4 GB limit are skipped\n");
    }
    audio_sink_set_wav_limit(0);
    unlink(path);
    rmdir(root);
}

int main(void) {
    test_periods();
    test_lengths();
    test_paths();
    test_links();
    test_slots();
    test_io_errors();
    test_non_regular();
    test_long_write();
    test_truncation();
    test_size_limit();
    return test_finish("audio sink test: all checks passed");
}
