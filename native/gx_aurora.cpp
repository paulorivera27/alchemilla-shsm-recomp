// SPDX-License-Identifier: GPL-3.0-or-later
#include "gx_aurora.h"

#include "game_menu.hpp"
#include "texture_pack.hpp"

extern "C" {
#include "dvd.h"
#include "pace.h"
#include "camera.h"
#include "gx.h"
#include "gx_hooks.h"
#include "gx_sync.h"
#include "locked_cache.h"
#include "gxfifo.h"
#include "hooks.h"
#include "host_sdl.h"
#include "picture.h"
#include "player_options.h"
#include "realtime.h"
#include "sc.h"
#include "state.h"
#include "timers.h"
}

#include <aurora/aurora.h>
#include <aurora/event.h>
#include <aurora/gfx.h>
#include <aurora/rmlui.hpp>
#include <dolphin/vi.h>
#include <imgui.h>

#include <RmlUi/Core/Context.h>
#include <SDL3/SDL_events.h>

#include "gx/fifo.hpp"
#include "gx/recomp.hpp"
#include "webgpu/gpu.hpp"

#include <png.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

constexpr u32 kMem2Base = 0x10000000u;
constexpr u32 kLogShown = 20u;
constexpr auto kReadbackWait = std::chrono::seconds(5);
constexpr int kMenuShortestWait = 8;
constexpr int kMenuLongestWait = 100;

CPUState* g_cpu;
/** Whether the game draws in the window. */
bool g_open;
/** The window, what it was opened with, and whether it is fullscreen now. */
struct Window {
    bool open = false;
    bool menu = false;
    AuroraBackend backend = BACKEND_AUTO;
    PlayerWindowSize size{};
    bool fullscreen = false;
    u16 anisotropy = 0;
};
Window g_window;
bool g_frame_open;
bool g_closed;
bool (*g_stopped)(void);
u64 g_frames;
u64 g_copies;
u64 g_frames_skipped;
u64 g_bytes;
u64 g_log[LOG_FATAL + 1];
std::map<std::string, u32> g_log_shown;
std::mutex g_log_mutex;
u32 g_peak_draws;
u64 g_draws;
bool g_thread;
u32 g_frame_submitted;
uint64_t g_copy_readbacks_up_to;
u64 g_copy_readbacks[GX_READ_BACK_OUTCOMES];

/** Counts one reason for the game thread to stop for the decoder, and the time it took. */
struct WaitStat {
    u64 count;
    std::chrono::steady_clock::duration time;
};

u64 g_flush_submits;
u64 g_token_submits;
u64 g_stress_submits;
u32 g_stress_span;
u32 g_stress_state = 2463534242u;
WaitStat g_wait_sync;
WaitStat g_wait_dma;
bool g_token_wait;
WaitStat g_wait_token;
u64 g_token_short;
constexpr auto kPumpGap = std::chrono::milliseconds(100);
std::chrono::steady_clock::time_point g_last_pump;
WaitStat g_wait_pump;
WaitStat g_wait_copy_readback;
u64 g_submits_in_draw;
u64 g_waits_in_draw;
u64 g_tokens_held;
bool g_token_held;
u32 g_held_token;
std::chrono::steady_clock::time_point g_first_present;
std::chrono::steady_clock::time_point g_last_present;
std::chrono::steady_clock::duration g_drain_time;
std::chrono::steady_clock::duration g_present_time;
std::chrono::steady_clock::duration g_peak_drain;
std::string g_shot_dir;
bool g_capture_requested;
bool g_capture_open;
u64 g_burst_count = 1;
u64 g_burst_stride = 1;
u64 g_burst_left;
u64 g_burst_wait;
std::vector<u64> g_shot_retraces;
size_t g_shot_next;
u64 g_dump_retrace = ~0ull;
u64 g_drawlog_retrace = ~0ull;
u32 g_drawlog_copy = UINT32_MAX;
u64 g_skip_first = ~0ull;
u64 g_skip_last = 0;
u64 g_frames_forced;
u64 g_skip_token_mismatches;
/** THAWMERE_HITCH: the threshold, the running totals each frame is measured against, and the slow frames seen. */
struct Hitch {
    u64 threshold_ms = 0;
    u64 reads = 0;
    u64 read_bytes = 0;
    u64 slept_ns = 0;
    std::chrono::steady_clock::duration waits{};
    u32 pipelines = 0;
    u64 retrace = 0;
    u64 count = 0;
    u64 worst_retrace = 0;
    std::chrono::steady_clock::duration worst{};
};
Hitch g_hitch;
/** THAWMERE_MENU_TEST: the retrace after which the menu opens by itself, and the pictures shown until it closes. */
struct MenuTest {
    u64 retrace = ~0ull;
    u64 pictures = 0;
};
MenuTest g_menu_test;
u64 g_menu_holds;
/** Whether the game ran behind a menu that waits for Play at the last present. */
bool g_behind_menu;
/** The FPS counter: whether it is shown, and the frames rendered since the start of the current measurement. */
struct FpsCounter {
    bool shown = false;
    std::chrono::steady_clock::time_point since{};
    u32 frames = 0;
    double rate = 0.0;
};
FpsCounter g_fps;
/** The size the window had last while it was not fullscreen, in the desktop's units. */
PlayerWindowSize g_window_size;
u32 g_shots_written;
/** A short text over the picture and the time it goes away. */
struct Notice {
    std::string text;
    std::chrono::steady_clock::time_point until{};
};
Notice g_notice;
u64 g_presents;
constexpr u32 kKinds = 7u;
u64 g_resolved[kKinds];
u64 g_unresolved[kKinds];

/** Returns the number of guest bytes from a physical address to the end of its memory region, 0 outside RAM. */
u32 available_at(u32 phys) {
    if (phys < g_cpu->ram_size)
        return g_cpu->ram_size - phys;
    if (g_cpu->exram && phys >= kMem2Base && phys - kMem2Base < g_cpu->exram_size)
        return g_cpu->exram_size - (phys - kMem2Base);
    return 0;
}

/**
 * Resolves a guest virtual or physical address for Aurora's display lists, arrays and textures. A range outside RAM or
 * running past the end of its memory region is refused, and the first few of each kind are reported.
 */
bool resolve(void*, std::uint32_t address, std::uint32_t size, aurora::gx::recomp::AddressSpace,
             aurora::gx::recomp::ResourceKind kind, const void** data, std::uint32_t* available) {
    const u32 k = static_cast<u32>(kind) < kKinds ? static_cast<u32>(kind) : 0u;
    const u32 phys = address & 0x3FFFFFFFu;
    const u32 avail = available_at(phys);
    const u8* host =
        avail != 0 && avail >= size ? get_ram_ptr(g_cpu, phys | 0x80000000u, size ? size : 1u, nullptr) : nullptr;
    if (!host) {
        if (g_unresolved[k]++ < 8)
            std::fprintf(stderr, "[gx] unresolved %u: address %08x size %u available %u\n", k, address, size, avail);
        return false;
    }
    g_resolved[k]++;
    *data = host;
    *available = avail;
    return true;
}

/** Returns the command bytes written for the frame so far, handed to the decode thread or not. */
u32 queued_bytes() {
    return g_frame_submitted + static_cast<u32>(aurora::gx::fifo::get_buffer_size());
}

/** Writes a draw sync token into Aurora's command buffer as the pixel engine token register write (BP 0x48). */
void write_token(u32 token) {
    const u8 bytes[5] = {0x61, 0x48, 0, static_cast<u8>(token >> 8), static_cast<u8>(token)};
    aurora::gx::fifo::write_data(bytes, sizeof bytes);
}

/** Writes the token send_token held back inside a by-name draw, if there is one. */
void write_held_token() {
    if (g_token_held) {
        g_token_held = false;
        write_token(g_held_token);
    }
}

/**
 * Sends a draw sync token to the decoder. Inside a by-name draw, whose vertex bytes it would split, the token is held
 * (a later one replaces it), counted, and written at the next hand-over or wait outside a draw.
 */
void send_token(u32 token) {
    if (gx_byname_draw_open()) {
        g_held_token = token;
        g_token_held = true;
        g_tokens_held++;
        return;
    }
    g_token_held = false;
    write_token(token);
}

/** Hands the buffered commands to the decode thread and counts the hand-over. Commands may end mid-way: the decoder
 * keeps the unfinished one until the rest arrives. While a by-name draw is open the buffer stays (Aurora's GXEnd
 * measures the draw in it) and the deferral is counted; otherwise a held token is written and the by-name mode first
 * decodes the bytes it sent. */
void submit_buffer(u64& counter) {
    if (aurora::gx::fifo::get_buffer_size() == 0 && !g_token_held)
        return;
    if (gx_byname_draw_open()) {
        g_submits_in_draw++;
        return;
    }
    write_held_token();
    gx_byname_buffer_consumed();
    const u32 size = static_cast<u32>(aurora::gx::fifo::get_buffer_size());
    g_frame_submitted += size;
    counter++;
    aurora::gx::fifo::set_retrace(timers_retraces());
    aurora::gx::fifo::submit();
}

/** At GXFlush: hands the buffered commands to the decoder. */
void flush_to_decoder() {
    submit_buffer(g_flush_submits);
}

/**
 * Returns once the decode thread has finished every command written so far and returns true; counts the time spent
 * waiting. While a by-name draw is open the buffer stays (see submit_buffer): it waits only for the commands already
 * handed over, counts the call and returns false.
 */
bool wait_for_decoder(WaitStat& stat) {
    const auto start = std::chrono::steady_clock::now();
    if (gx_byname_draw_open()) {
        g_waits_in_draw++;
        aurora::gx::fifo::wait_submitted();
        stat.time += std::chrono::steady_clock::now() - start;
        return false;
    }
    write_held_token();
    gx_byname_buffer_consumed();
    g_frame_submitted += static_cast<u32>(aurora::gx::fifo::get_buffer_size());
    aurora::gx::fifo::set_retrace(timers_retraces());
    aurora::gx::fifo::sync();
    stat.count++;
    stat.time += std::chrono::steady_clock::now() - start;
    return true;
}

/** At GXDrawDone and a break point: waits for the decoder. */
void wait_at_sync() {
    wait_for_decoder(g_wait_sync);
}

/** Before a locked-cache DMA writes guest memory: waits for the decoder, which may still read what it overwrites. */
void wait_at_dma() {
    wait_for_decoder(g_wait_dma);
}

/**
 * The draw sync token the decoder has reached. While the reached token trails the one the game set, the buffered
 * commands go to the decoder so the game never waits for commands nobody decodes; with THAWMERE_GX_TOKEN_WAIT the game
 * then waits until the decoder has decoded every command written so far, and a read still short of the token set after
 * that wait is counted (a wait cut short inside a by-name draw is counted as such, not as short).
 */
u32 decoder_token(u32 last_set) {
    const u32 reached = aurora::gx::fifo::reached_token();
    if (reached == last_set)
        return reached;
    if (g_token_wait) {
        if (!wait_for_decoder(g_wait_token))
            return aurora::gx::fifo::reached_token();
        const u32 after = aurora::gx::fifo::reached_token();
        if (after != last_set)
            g_token_short++;
        return after;
    }
    submit_buffer(g_token_submits);
    return reached;
}

/** The decode thread as THAWMERE_GX_THREAD asks for it: the default (unset, empty or not understood), on or off. */
enum class ThreadChoice { Default, On, Off };

/** Reads THAWMERE_GX_THREAD: on decodes the command stream on its own thread, off decodes at each present; unset, empty
 * or any other value (reported) is the default, the thread. */
ThreadChoice thread_from_env() {
    const char* text = std::getenv("THAWMERE_GX_THREAD");
    if (!text || !*text)
        return ThreadChoice::Default;
    if (std::strcmp(text, "off") == 0)
        return ThreadChoice::Off;
    if (std::strcmp(text, "on") == 0)
        return ThreadChoice::On;
    std::fprintf(stderr, "[gx] THAWMERE_GX_THREAD \"%s\" is not on or off; using the default\n", text);
    return ThreadChoice::Default;
}

/** Decides whether the decode thread runs: the default gives way to a dump and a draw log, which need the decode at
 * the present; an explicit on drops the dump and turns the draw log into a capture of the frame after its retrace. */
bool thread_decided(ThreadChoice choice) {
    if (choice == ThreadChoice::Off)
        return false;
    const bool explicit_on = choice == ThreadChoice::On;
    if (!explicit_on && (g_dump_retrace != ~0ull || g_drawlog_retrace != ~0ull)) {
        const bool both = g_dump_retrace != ~0ull && g_drawlog_retrace != ~0ull;
        std::printf("[gx] %s: commands are decoded at the present, without the decode thread\n",
                    both ? "THAWMERE_GX_DUMP and THAWMERE_GX_DRAWLOG"
                         : (g_dump_retrace != ~0ull ? "THAWMERE_GX_DUMP" : "THAWMERE_GX_DRAWLOG"));
        return false;
    }
    if (g_dump_retrace != ~0ull) {
        std::fprintf(stderr, "[gx] THAWMERE_GX_DUMP needs THAWMERE_GX_THREAD=off; no dump is written\n");
        g_dump_retrace = ~0ull;
    }
    if (g_drawlog_retrace != ~0ull)
        std::printf(
            "[gx] THAWMERE_GX_DRAWLOG with the decode thread: the frame after that retrace is captured, without "
            "a copy readback\n");
    return true;
}

/** Counts Aurora's log lines by level and prints the first warnings and errors of each module; the packet peak,
 * staging, texel hash, hash check, array size check, draw merge check and skipped short draw lines are always printed
 * (the last matched by the wording of Aurora patch 0022's warning, which must stay in step). */
void on_log(AuroraLogLevel level, const char* module, const char* message, unsigned int len) {
    if (level < LOG_DEBUG || level > LOG_FATAL)
        return;
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        g_log[level]++;
        if (level >= LOG_WARNING) {
            const std::string_view line(message, len);
            const bool always = level == LOG_FATAL || line.starts_with("staging: ") ||
                                line.starts_with("packet peak: ") || line.starts_with("texel hashes ") ||
                                line.starts_with("texture hash check: ") || line.starts_with("array size check: ") ||
                                line.starts_with("draw merge check: ") ||
                                line.find(" draws nothing; skipped ") != std::string_view::npos;
            if (always || g_log_shown[module ? module : ""]++ < kLogShown)
                std::fprintf(stderr, "[aurora] %s: %.*s\n", module ? module : "", static_cast<int>(len), message);
        }
    }
    if (level == LOG_FATAL)
        std::abort();
}

/** Writes an RGBA image as a PNG file. Returns false on any failure. */
bool write_png(const std::string& path, const uint8_t* rgba, uint32_t width, uint32_t height) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file)
        return false;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png ? png_create_info_struct(png) : nullptr;
    bool ok = false;
    if (png && info && setjmp(png_jmpbuf(png)) == 0) {
        png_init_io(png, file);
        png_set_IHDR(png, info, width, height, 8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                     PNG_FILTER_TYPE_DEFAULT);
        png_write_info(png, info);
        for (uint32_t y = 0; y < height; y++)
            png_write_row(png, const_cast<png_bytep>(rgba + static_cast<size_t>(y) * width * 4u));
        png_write_end(png, nullptr);
        ok = true;
    }
    png_destroy_write_struct(png ? &png : nullptr, info ? &info : nullptr);
    return std::fclose(file) == 0 && ok;
}

/** Reads THAWMERE_GX_SHOTS, a comma-separated list of retrace numbers, skipping entries that are not numbers. */
void parse_shots() {
    const char* list = std::getenv("THAWMERE_GX_SHOTS");
    for (const char* p = list; p && *p;) {
        char* end = nullptr;
        const unsigned long long retrace = std::strtoull(p, &end, 10);
        if (end != p)
            g_shot_retraces.push_back(retrace);
        p = (end != p && *end) ? end + 1 : (end != p ? end : p + 1);
    }
    std::sort(g_shot_retraces.begin(), g_shot_retraces.end());
}

/** Reads the number in the environment variable name into out; any other value is reported and ignored. */
void parse_number(const char* name, u64& out) {
    const char* text = std::getenv(name);
    if (!text || !*text)
        return;
    char* end = nullptr;
    errno = 0;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (*text >= '0' && *text <= '9' && !*end && errno != ERANGE)
        out = value;
    else
        std::fprintf(stderr, "[gx] %s \"%s\" is not a number; ignored\n", name, text);
}

/** Returns value when it is 1 to 240; otherwise reports it for the variable name and returns 1. */
u64 clamp_burst_setting(const char* name, u64 value) {
    if (value >= 1 && value <= 240)
        return value;
    std::fprintf(stderr, "[gx] %s %" PRIu64 " is out of range 1 to 240; using 1\n", name, value);
    return 1;
}

/**
 * Reads THAWMERE_GX_DUMP (write the frame's command bytes), THAWMERE_GX_DRAWLOG (log its copies and draws),
 * THAWMERE_GX_DRAWLOG_COPY (the logged frame's shot shows that copy, counted from 0, instead of the picture) and
 * THAWMERE_GX_CAPTURE_BURST / THAWMERE_GX_CAPTURE_STRIDE (captures per trigger, 1 to 240, and the gap between them in
 * presents; a value out of range is reported and falls back to 1). The trigger is the capture key or
 * THAWMERE_GX_DRAWLOG with the decode thread; THAWMERE_GX_DRAWLOG without the thread captures one frame.
 */
void parse_dump() {
    u64 burst = 1;
    u64 stride = 1;
    parse_number("THAWMERE_GX_CAPTURE_BURST", burst);
    parse_number("THAWMERE_GX_CAPTURE_STRIDE", stride);
    g_burst_count = clamp_burst_setting("THAWMERE_GX_CAPTURE_BURST", burst);
    g_burst_stride = clamp_burst_setting("THAWMERE_GX_CAPTURE_STRIDE", stride);
    parse_number("THAWMERE_GX_DUMP", g_dump_retrace);
    parse_number("THAWMERE_GX_DRAWLOG", g_drawlog_retrace);
    u64 copy = ~0ull;
    parse_number("THAWMERE_GX_DRAWLOG_COPY", copy);
    if (copy == ~0ull)
        return;
    if (copy >= UINT32_MAX)
        std::fprintf(stderr, "[gx] THAWMERE_GX_DRAWLOG_COPY %llu is too large; ignored\n",
                     static_cast<unsigned long long>(copy));
    else if (g_drawlog_retrace == ~0ull)
        std::fprintf(stderr, "[gx] THAWMERE_GX_DRAWLOG_COPY needs THAWMERE_GX_DRAWLOG; ignored\n");
    else
        g_drawlog_copy = static_cast<u32>(copy);
}

/**
 * Reads THAWMERE_GX_SKIP, a retrace or a range of retraces "first-last": the frames that follow the presents at those
 * retraces are not begun, as when no frame can be opened (a test of state-only decoding).
 */
void parse_skip() {
    const char* text = std::getenv("THAWMERE_GX_SKIP");
    if (!text || !*text)
        return;
    char* end = nullptr;
    errno = 0;
    const unsigned long long first = std::strtoull(text, &end, 10);
    unsigned long long last = first;
    bool valid = *text >= '0' && *text <= '9' && end != text && errno != ERANGE;
    if (valid && *end == '-') {
        const char* second = end + 1;
        last = std::strtoull(second, &end, 10);
        valid = *second >= '0' && *second <= '9' && errno != ERANGE && last >= first;
    }
    if (!valid || *end) {
        std::fprintf(stderr, "[gx] THAWMERE_GX_SKIP \"%s\" is not a retrace or a range first-last; ignored\n", text);
        return;
    }
    g_skip_first = first;
    g_skip_last = last;
    std::printf("[gx] frames after the presents at retraces %llu to %llu are not begun\n", first, last);
}

/** Reads THAWMERE_MENU_TEST, "<retrace>:<pictures>"; an invalid value is reported and ignored. */
void parse_menu_test() {
    const char* text = std::getenv("THAWMERE_MENU_TEST");
    if (!text || !*text)
        return;
    unsigned long long retrace = 0;
    unsigned pictures = 0;
    char rest = 0;
    const char* colon = std::strchr(text, ':');
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    if (digit(*text) && colon && digit(colon[1]) &&
        std::sscanf(text, "%19llu:%5u%c", &retrace, &pictures, &rest) == 2 && pictures > 0)
        g_menu_test = {retrace, pictures};
    else
        std::fprintf(stderr, "[gx] THAWMERE_MENU_TEST \"%s\" is not <retrace>:<pictures>; ignored\n", text);
}

/**
 * Measures the frame that ends with this present: from the end of the previous present to end. When it took longer than
 * THAWMERE_HITCH milliseconds, prints one [hitch] line: the frame time, the game's retraces signalled since the
 * previous present (a count, not wall time), the end time in seconds of the monotonic clock (the clock of `perf record
 * -k CLOCK_MONOTONIC`), then that time split into the time between presents (the game, less the sleeps and waits that
 * follow), the pacing and audio-queue sleeps, with the decode thread its waits at syncs, locked-cache DMA, window
 * events and token reads, then the decode (with the decode thread: the wait for it at the present) and the rest of the
 * present; then the disc reads and bytes of the interval, the pipelines Aurora finished building in it and those still
 * queued, and the draws, textures created, texture upload bytes and guest texel bytes hashed of the frame (none for a
 * skipped frame, which is marked). The line is printed after end, so its cost falls in the next frame.
 */
void note_hitch(u64 retrace, bool skipped, std::chrono::steady_clock::time_point start,
                std::chrono::steady_clock::time_point end, std::chrono::steady_clock::duration drain) {
    u64 reads = 0;
    u64 read_bytes = 0;
    dvd_read_totals(&reads, &read_bytes);
    const u64 slept_ns = pace_slept_ns();
    const auto waits = g_wait_sync.time + g_wait_dma.time + g_wait_pump.time + g_wait_token.time;
    const AuroraStats* stats = aurora_get_stats();
    const u32 pipelines = stats ? __atomic_load_n(&stats->createdPipelines, __ATOMIC_RELAXED) : 0;
    const u32 queued = stats ? __atomic_load_n(&stats->queuedPipelines, __ATOMIC_RELAXED) : 0;
    const u64 new_reads = reads - g_hitch.reads;
    const u64 new_read_bytes = read_bytes - g_hitch.read_bytes;
    const u64 new_slept_ns = slept_ns - g_hitch.slept_ns;
    const auto new_waits = waits - g_hitch.waits;
    const u32 new_pipelines = pipelines - g_hitch.pipelines;
    g_hitch.reads = reads;
    g_hitch.read_bytes = read_bytes;
    g_hitch.slept_ns = slept_ns;
    g_hitch.waits = waits;
    g_hitch.pipelines = pipelines;
    const u64 retraces = retrace - g_hitch.retrace;
    g_hitch.retrace = retrace;
    const auto game_start = g_last_present;
    const auto frame = end - game_start;
    if (g_hitch.threshold_ms == 0 || game_start.time_since_epoch().count() == 0 ||
        frame <= std::chrono::milliseconds(g_hitch.threshold_ms))
        return;
    g_hitch.count++;
    if (frame > g_hitch.worst) {
        g_hitch.worst = frame;
        g_hitch.worst_retrace = retrace;
    }
    using ms = std::chrono::duration<double, std::milli>;
    const double sleep_ms = static_cast<double>(new_slept_ns) / 1e6;
    const double wait_ms = ms(new_waits).count();
    std::fprintf(stderr,
                 "[hitch] r%" PRIu64 " frame %.1f ms, game retraces %" PRIu64
                 ", ends at %.3f s: between presents %.1f, pacing and audio-queue sleeps %.1f",
                 retrace, ms(frame).count(), retraces, std::chrono::duration<double>(end.time_since_epoch()).count(),
                 ms(start - game_start).count() - sleep_ms - wait_ms, sleep_ms);
    if (g_thread)
        std::fprintf(stderr, ", decode-thread waits %.1f", wait_ms);
    std::fprintf(stderr,
                 ", %s %.1f, present %.1f; disc reads %" PRIu64 " (%" PRIu64 " bytes), pipelines built %u, queued %u",
                 g_thread ? "decode wait" : "decode", ms(drain).count(), ms(end - start - drain).count(), new_reads,
                 new_read_bytes, new_pipelines, queued);
    if (skipped) {
        std::fprintf(stderr, "; skipped frame\n");
        return;
    }
    const AuroraFrameTotals* totals = aurora_get_frame_totals();
    std::fprintf(
        stderr, "; draws %u, textures created %u, texture upload %" PRIu64 " bytes, texels hashed %" PRIu64 " bytes\n",
        totals->drawCallCount, totals->createdTextureCount, totals->textureUploadBytes, totals->texelHashBytes);
}

/** Waits for the framebuffer readback requested for this frame and writes it to the shot folder; suffix ends its name.
 */
void write_shot(u64 retrace, const std::string& suffix = "") {
    const uint8_t* rgba = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    bool got = false;
    const auto deadline = std::chrono::steady_clock::now() + kReadbackWait;
    while (!(got = aurora_take_framebuffer_readback(&rgba, &width, &height)) &&
           std::chrono::steady_clock::now() < deadline) {
        aurora_pump_framebuffer_readback();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const std::string path = g_shot_dir + "/retrace-" + std::to_string(retrace) + suffix + ".png";
    if (!got)
        std::fprintf(stderr, "[gx] readback for retrace %" PRIu64 " never completed\n", retrace);
    else if (!write_png(path, rgba, width, height))
        std::fprintf(stderr, "[gx] cannot write %s\n", path.c_str());
    else {
        g_shots_written++;
        std::printf("[gx] retrace %" PRIu64 ": %ux%u -> %s\n", retrace, width, height, path.c_str());
    }
}

/** Writes a texture copy Aurora read back to guest memory and counts how it went. */
void write_copy_read_back(const void* dest, const uint8_t* tiles, uint32_t row_bytes, uint32_t rows,
                          uint32_t stride_bytes, uint32_t packed_bytes, void*) {
    const int outcome = gx_hooks_copy_read_back(g_cpu, dest, tiles, row_bytes, rows, stride_bytes, packed_bytes);
    if (outcome >= 0 && outcome < GX_READ_BACK_OUTCOMES)
        g_copy_readbacks[outcome]++;
}

/**
 * Waits up to kReadbackWait for the read-backs of the texture copies made up to the last rendered frame and writes
 * them to guest memory. After one wait times out, writes only the read-backs already done and waits no more.
 */
void apply_copy_readbacks() {
    static bool waiting = true;
    const uint64_t up_to = g_copy_readbacks_up_to;
    if (aurora_copy_readbacks_pending(up_to))
        aurora_pump_framebuffer_readback();
    if (waiting && aurora_copy_readbacks_pending(up_to)) {
        const auto start = std::chrono::steady_clock::now();
        const auto deadline = start + kReadbackWait;
        while (aurora_copy_readbacks_pending(up_to) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
            aurora_pump_framebuffer_readback();
        }
        g_wait_copy_readback.count++;
        g_wait_copy_readback.time += std::chrono::steady_clock::now() - start;
        if (aurora_copy_readbacks_pending(up_to)) {
            std::fprintf(stderr, "[gx] a copy read-back never completed; no longer waiting for them\n");
            waiting = false;
        }
    }
    aurora_take_copy_readbacks(up_to, write_copy_read_back, nullptr);
}

/** Returns the next number of a fixed pseudo-random sequence, so a stress run repeats exactly. */
u32 stress_next() {
    g_stress_state ^= g_stress_state << 13;
    g_stress_state ^= g_stress_state >> 17;
    g_stress_state ^= g_stress_state << 5;
    return g_stress_state;
}

/** Hands command bytes to the decoder in pieces of 1 to g_stress_span bytes, ending anywhere in a command. */
void write_in_pieces(const u8* data, u32 size) {
    u32 position = 0;
    while (position < size) {
        const u32 piece = std::min(1u + stress_next() % g_stress_span, size - position);
        aurora::gx::fifo::write_data(data + position, piece);
        submit_buffer(g_stress_submits);
        position += piece;
    }
}

/**
 * Whether the environment variable name asks for a test mode: set, not empty and not "0".
 */
bool env_asks(const char* name) {
    const char* text = std::getenv(name);
    return text && *text && std::strcmp(text, "0") != 0;
}

/**
 * Reads THAWMERE_GX_TOKEN_WAIT: 1 makes a draw sync token read wait for the decoder while the token it has reached
 * trails the one the game set, so the game sees the token as it does without the decode thread; 0, unset or empty is
 * off; any other value is reported and ignored.
 */
bool token_wait_from_env() {
    const char* text = std::getenv("THAWMERE_GX_TOKEN_WAIT");
    if (!text || !*text || std::strcmp(text, "0") == 0)
        return false;
    if (std::strcmp(text, "1") == 0) {
        std::printf("[gx] draw sync token reads wait for the decoder\n");
        return true;
    }
    std::fprintf(stderr, "[gx] THAWMERE_GX_TOKEN_WAIT \"%s\" is not 0 or 1; ignored\n", text);
    return false;
}

/**
 * Reads THAWMERE_GX_THREAD_STRESS: the longest piece, 1 to 4096 bytes, in which the command bytes are handed to the
 * decode thread, to prove that a command may be split anywhere. Returns 0 (off) for an unset, empty or invalid value.
 */
u32 stress_from_env() {
    const char* text = std::getenv("THAWMERE_GX_THREAD_STRESS");
    if (!text || !*text)
        return 0;
    char* end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (*end || value < 1 || value > 4096) {
        std::fprintf(stderr, "[gx] THAWMERE_GX_THREAD_STRESS \"%s\" is not a number from 1 to 4096; using off\n", text);
        return 0;
    }
    return static_cast<u32>(value);
}

/** Appends one pipe store to Aurora's command buffer, with constant lengths for the store sizes so the copy inlines. */
void write_pipe(const u8* data, u32 size) {
    switch (size) {
    case 1:
        aurora::gx::fifo::write_data(data, 1);
        break;
    case 2:
        aurora::gx::fifo::write_data(data, 2);
        break;
    case 4:
        aurora::gx::fifo::write_data(data, 4);
        break;
    case 8:
        aurora::gx::fifo::write_data(data, 8);
        break;
    default:
        aurora::gx::fifo::write_data(data, size);
        break;
    }
}

/** Passes one pipe store to Aurora's command buffer. */
void on_pipe(void*, const u8* data, u32 size) {
    if (!gx_byname_pipe(data, size)) {
        if (g_stress_span) {
            write_in_pieces(data, size);
        } else {
            write_pipe(data, size);
        }
    }
    g_bytes += size;
}

/** Maps THAWMERE_GX_BACKEND to an Aurora backend, auto for an unset or unknown value. */
AuroraBackend backend_from_env() {
    const char* name = std::getenv("THAWMERE_GX_BACKEND");
    if (!name || !*name || std::strcmp(name, "auto") == 0)
        return BACKEND_AUTO;
    if (std::strcmp(name, "vulkan") == 0)
        return BACKEND_VULKAN;
    if (std::strcmp(name, "null") == 0)
        return BACKEND_NULL;
    std::fprintf(stderr, "[gx] unknown THAWMERE_GX_BACKEND \"%s\", using auto\n", name);
    return BACKEND_AUTO;
}

/** Returns whether the menu is open, and then tells the player to close it first. */
bool refused_by_menu() {
    if (!game_menu_open())
        return false;
    gx_aurora_notice("close the menu first");
    return true;
}

/** Shows the picture fullscreen or in the window. */
void set_fullscreen(bool fullscreen) {
    VISetWindowFullscreen(fullscreen);
    g_window.fullscreen = fullscreen;
}

/** Switches between the window and fullscreen, and tells the menu. */
void switch_fullscreen() {
    const bool fullscreen = !VIGetWindowFullscreen();
    set_fullscreen(fullscreen);
    game_menu_set_mode(fullscreen);
}

/**
 * Handles the runner's own keys: the press of F9 asks for a capture of the next frame (and of the frames of a burst),
 * the press of F11 switches between the window and fullscreen, and F5, F6 and F8 save a state, change its slot and load
 * it; while the menu is open, saving and loading only tell the player to close it first. Returns whether the event
 * belongs to one of them, their repeats and releases included.
 */
bool handle_runner_key(const SDL_Event& event) {
    if (event.type != SDL_EVENT_KEY_DOWN && event.type != SDL_EVENT_KEY_UP)
        return false;
    const bool pressed = event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat;
    switch (event.key.scancode) {
    case SDL_SCANCODE_F9:
        if (pressed) {
            g_capture_requested = true;
            g_burst_left = g_burst_count - 1;
            g_burst_wait = 0;
            std::printf("[capture] requested at retrace %" PRIu64 "\n", timers_retraces());
        }
        return true;
    case SDL_SCANCODE_F5:
        if (pressed && !refused_by_menu())
            state_request_save();
        return true;
    case SDL_SCANCODE_F6:
        if (pressed)
            state_next_slot();
        return true;
    case SDL_SCANCODE_F8:
        if (pressed && !refused_by_menu())
            state_request_load();
        return true;
    case SDL_SCANCODE_F11:
        if (pressed)
            switch_fullscreen();
        return true;
    default:
        return false;
    }
}

/** Ends the run the way an interrupt does. */
void stop_run() {
    g_closed = true;
    std::raise(SIGINT);
}

/** Notes the size of the window; closing it stops the run the way an interrupt does. */
void follow_window(const AuroraEvent& event) {
    if (event.type == AURORA_WINDOW_RESIZED && !VIGetWindowFullscreen())
        g_window_size = {event.windowSize.width, event.windowSize.height};
    if (event.type == AURORA_EXIT && !g_closed) {
        std::printf("[gx] window closed; stopping\n");
        stop_run();
    }
}

/**
 * Handles pending window events: keyboard, mouse and gamepad events go to the host input layer, except the runner's own
 * keys (handle_runner_key) and what follow_window() does.
 */
void pump_events() {
    g_last_pump = std::chrono::steady_clock::now();
    for (const AuroraEvent* event = aurora_update(); event && event->type != AURORA_NONE; event++) {
        if (event->type == AURORA_SDL_EVENT && !game_menu_event(event->sdl) && !handle_runner_key(event->sdl))
            host_sdl_event(&event->sdl);
        follow_window(*event);
    }
}

/** Handles pending window events while there is no game: those of the menu, F11 and what follow_window() does. */
void pump_menu_events() {
    for (const AuroraEvent* event = aurora_update(); event && event->type != AURORA_NONE; event++) {
        if (event->type == AURORA_SDL_EVENT && !game_menu_event(event->sdl) && event->sdl.type == SDL_EVENT_KEY_DOWN &&
            event->sdl.key.scancode == SDL_SCANCODE_F11 && !event->sdl.key.repeat)
            switch_fullscreen();
        follow_window(*event);
    }
}

/**
 * Starts a capture asked for by the capture key (or, with the decode thread, by THAWMERE_GX_DRAWLOG) once a frame is
 * open: the decoder is idle after the present, so the draw log is switched on for the whole next frame, which the next
 * present logs to stderr and saves as a screenshot. A burst (THAWMERE_GX_CAPTURE_BURST captures, one every
 * THAWMERE_GX_CAPTURE_STRIDE presents, skipped frames counted) repeats the capture after the trigger; a new key press
 * or trigger restarts it.
 */
void start_capture(u64 retrace) {
    if (g_burst_left > 0 && g_burst_wait > 0 && !g_capture_requested && --g_burst_wait == 0) {
        g_burst_left--;
        g_capture_requested = true;
    }
    if (g_thread && retrace >= g_drawlog_retrace) {
        g_drawlog_retrace = ~0ull;
        g_capture_requested = true;
        g_burst_left = g_burst_count - 1;
        g_burst_wait = 0;
    }
    if (!g_capture_requested || !g_frame_open)
        return;
    g_capture_requested = false;
    g_capture_open = true;
    g_burst_wait = g_burst_left > 0 ? g_burst_stride : 0;
    std::fprintf(stderr, "[drawlog] capture of the frame after retrace %" PRIu64 "\n", retrace);
    aurora::gx::fifo::set_draw_log(true);
}

/** Ends a capture after the present's decode: switches the draw log off; returns whether a capture was open. */
bool end_capture() {
    if (!g_capture_open)
        return false;
    g_capture_open = false;
    aurora::gx::fifo::set_draw_log(false);
    return true;
}

/**
 * Opens the next frame if none is open, unless THAWMERE_GX_SKIP names the retrace of the present before it. Without a
 * frame the decoder runs in state-only mode until the next present.
 */
void begin_frame(u64 retrace) {
    if (!g_frame_open && retrace >= g_skip_first && retrace <= g_skip_last)
        g_frames_forced++;
    else if (!g_frame_open)
        g_frame_open = aurora_begin_frame();
    if (!g_frame_open)
        g_frames_skipped++;
    aurora::gx::fifo::set_state_only(!g_frame_open);
}

/** Draws text over the picture and outside every screenshot, with a shadow, its top left corner at x and y. */
void draw_text(const char* text, float x, float y, float size) {
    const float shadow = size / 16.0f;
    ImDrawList* list = ImGui::GetForegroundDrawList();
    list->AddText(ImGui::GetFont(), size, ImVec2(x + shadow, y + shadow), IM_COL32(0, 0, 0, 255), text);
    list->AddText(ImGui::GetFont(), size, ImVec2(x, y), IM_COL32(255, 255, 255, 255), text);
}

/** Returns the size of the text drawn over the picture. */
float overlay_text_size() {
    return std::max(16.0f, ImGui::GetIO().DisplaySize.y / 45.0f);
}

/**
 * Counts a rendered frame and, with THAWMERE_FPS, draws the frames per second in the top left corner of the window,
 * over the picture and outside every screenshot. The number is the mean of the last half second or more; none is drawn
 * before the first one. Call while a frame is open.
 */
void draw_fps_counter() {
    if (!g_fps.shown)
        return;
    const auto now = std::chrono::steady_clock::now();
    if (g_fps.since.time_since_epoch().count() == 0) {
        g_fps.since = now;
        return;
    }
    g_fps.frames++;
    const double seconds = std::chrono::duration<double>(now - g_fps.since).count();
    if (seconds >= 0.5) {
        g_fps.rate = g_fps.frames / seconds;
        g_fps.frames = 0;
        g_fps.since = now;
    }
    if (g_fps.rate <= 0.0)
        return;
    char text[32];
    std::snprintf(text, sizeof text, "%.1f FPS", g_fps.rate);
    const float size = overlay_text_size();
    draw_text(text, size / 2.0f, size / 2.0f, size);
}

/** Draws the notice in the bottom left corner until its time is over. Call while a frame is open. */
void draw_notice() {
    if (g_notice.text.empty())
        return;
    if (std::chrono::steady_clock::now() >= g_notice.until) {
        g_notice.text.clear();
        return;
    }
    const float size = overlay_text_size();
    draw_text(g_notice.text.c_str(), size / 2.0f, ImGui::GetIO().DisplaySize.y - size * 1.5f, size);
}

/** Turns a whole percentage of the launcher's settings into a factor. */
float percent_of(const std::string& value) {
    return static_cast<float>(std::atoi(value.c_str())) / 100.f;
}

/** The finish of the picture in force. */
AuroraPictureFinish g_finish = {false, 0.f, 1.f};

/** Puts a finish into force from the next picture on. */
void set_finish(const AuroraPictureFinish& finish) {
    g_finish = finish;
    aurora_set_picture_finish(&g_finish);
}

/** Switches the texture pack on or off and tells the player. */
void set_texture_pack(bool on) {
    const std::string text = texture_pack_set(on);
    std::printf("[gx] %s\n", text.c_str());
    gx_aurora_notice(text.c_str());
}

/** Puts an option of the menu that applies at once into force; the values are those of the launcher's settings. */
void apply_option(std::string_view key, const std::string& value) {
    std::printf("[menu] %.*s = %s\n", static_cast<int>(key.size()), key.data(), value.c_str());
    if (key == "display.mode")
        set_fullscreen(value == "fullscreen");
    else if (key == "display.vsync")
        aurora_enable_vsync(value == "1");
    else if (key == "display.fps")
        g_fps = {value == "1"};
    else if (key == "graphics.scaling")
        aurora_set_resampler(value == "area" ? SAMPLER_AREA : SAMPLER_BILINEAR);
    else if (key == "graphics.resolution")
        VISetFrameBufferScale(picture_scale_of(value.c_str()));
    else if (key == "graphics.msaa")
        aurora_set_msaa(value == "4x" ? 4 : 1);
    else if (key == "graphics.shadows")
        aurora_set_shadow_map_size(static_cast<uint32_t>(std::atoi(value.c_str())));
    else if (key == "graphics.pack")
        set_texture_pack(value == "on");
    else if (key == "graphics.antialiasing")
        set_finish({value == "fxaa", g_finish.sharpness, g_finish.gamma});
    else if (key == "graphics.sharpening")
        set_finish({g_finish.smoothEdges, percent_of(value), g_finish.gamma});
    else if (key == "graphics.gamma")
        set_finish({g_finish.smoothEdges, g_finish.sharpness, percent_of(value)});
    else if (key == "graphics.fov")
        camera_set_view_scale(percent_of(value));
    else if (key == "graphics.grain")
        gx_hooks_set_film_grain(percent_of(value));
    else if (key == "audio.volume")
        realtime_set_volume(static_cast<uint32_t>(std::atoi(value.c_str())));
}

/** Saves a state to slot, which becomes the current one. Returns why that is refused, else an empty text. */
std::string save_state(int slot) {
    return state_request_save_slot(static_cast<uint32_t>(slot)) ? "" : state_last_notice();
}

/**
 * Loads the state in file and makes slot the current one, unless it is 0; starting: the game may still be starting.
 * Returns why that is refused, else an empty text.
 */
std::string load_state(const std::string& file, int slot, bool starting) {
    return state_request_load_file(file.c_str(), static_cast<uint32_t>(slot), starting) ? "" : state_last_notice();
}

/** Moves a time on by held, unless it was never set. */
void move_time(std::chrono::steady_clock::time_point& time, std::chrono::steady_clock::duration held) {
    if (time.time_since_epoch().count() != 0)
        time += held;
}

/** Sleeps until there is an event or the menu needs its next picture. */
void wait_for_menu() {
    const double delay = aurora::rmlui::get_context()->GetNextUpdateDelay() * 1000.0;
    const int longest = game_menu_repeat() ? kMenuShortestWait : kMenuLongestWait;
    SDL_WaitEventTimeout(nullptr, static_cast<int>(std::clamp<double>(delay, kMenuShortestWait, longest)));
}

/** Keeps the input from the game while it runs behind a menu that waits for Play, and gives it back afterwards. */
void follow_waiting_menu(u64 retrace) {
    const bool waiting = game_menu_waiting();
    if (waiting) {
        host_sdl_set_away(true);
        game_menu_repeat();
    } else if (g_behind_menu) {
        host_sdl_set_away(false);
        std::printf("[menu] play at retrace %" PRIu64 "\n", retrace);
    }
    g_behind_menu = waiting;
}

/**
 * While the menu is open and does not wait for Play, shows the last picture with the menu over it and handles events.
 * No game code runs and no game time passes, so call it between two frames. Afterwards the pace and the sound start
 * anew and the measurements go on as if the time had not passed; it is added to start.
 */
void hold_for_menu(u64 retrace, std::chrono::steady_clock::time_point& start) {
    const bool test = retrace >= g_menu_test.retrace;
    if (test) {
        g_menu_test.retrace = ~0ull;
        game_menu_set_open(true);
    }
    if (!game_menu_open() || game_menu_waiting())
        return;
    const auto opened = std::chrono::steady_clock::now();
    u64 pictures = 0;
    host_sdl_set_away(true);
    game_menu_set_mode(VIGetWindowFullscreen());
    while (game_menu_open() && !g_closed && !g_stopped()) {
        if (aurora_begin_repeated_frame()) {
            if (test)
                aurora_request_framebuffer_readback();
            draw_notice();
            aurora_end_frame();
            pictures++;
            if (test)
                write_shot(retrace, "-menu-" + std::to_string(pictures));
        }
        if (test && pictures >= g_menu_test.pictures)
            game_menu_set_open(false);
        else
            wait_for_menu();
        pump_events();
    }
    host_sdl_set_away(false);
    realtime_restart();
    g_menu_holds++;
    const auto held = std::chrono::steady_clock::now() - opened;
    for (auto* time : {&start, &g_last_present, &g_first_present, &g_fps.since})
        move_time(*time, held);
    std::printf("[menu] open for %.1f s after retrace %" PRIu64 ", %" PRIu64 " pictures\n",
                std::chrono::duration<double>(held).count(), retrace, pictures);
}

/** Decodes every queued command, stamped with the retrace, and adds the time it took to the drain totals. */
std::chrono::steady_clock::duration timed_drain(u64 retrace) {
    const auto start = std::chrono::steady_clock::now();
    aurora::gx::fifo::set_retrace(retrace);
    aurora::gx::fifo::drain();
    const auto time = std::chrono::steady_clock::now() - start;
    g_drain_time += time;
    g_peak_drain = std::max(g_peak_drain, time);
    return time;
}

/**
 * Decodes the queued bytes (a draw sync token held inside a by-name draw is written first), writes the texture copies
 * read back since the last rendered frame to guest memory, presents the frame, saves a screenshot if one is due, holds
 * the game while the menu is open and opens the next frame. While no frame is open the queued bytes are decoded in
 * state-only mode: register state, tokens and invalidations apply, draws and copies are skipped.
 */
void present(u64 retrace) {
    auto present_start = std::chrono::steady_clock::now();
    std::chrono::steady_clock::duration drain_time{};
    const bool rendered = g_frame_open;
    if (g_first_present.time_since_epoch().count() == 0)
        g_first_present = present_start;
    if (g_frame_open) {
        if (retrace >= g_dump_retrace && !g_thread) {
            g_dump_retrace = ~0ull;
            const std::string path = g_shot_dir + "/frame-" + std::to_string(retrace) + ".bin";
            FILE* file = std::fopen(path.c_str(), "wb");
            const size_t size = aurora::gx::fifo::get_buffer_size();
            bool written = file && std::fwrite(aurora::gx::fifo::get_buffer_data(), 1, size, file) == size;
            if (file && std::fclose(file) != 0)
                written = false;
            if (written)
                std::printf("[gx] retrace %" PRIu64 ": %zu command bytes -> %s\n", retrace, size, path.c_str());
            else
                std::fprintf(stderr, "[gx] cannot write %s\n", path.c_str());
        }
        write_held_token();
        gx_byname_buffer_consumed();
        gx_hooks_frame_end(queued_bytes());
        const bool drawlog = retrace >= g_drawlog_retrace && !g_thread;
        if (drawlog) {
            g_drawlog_retrace = ~0ull;
            std::fprintf(stderr, "[drawlog] retrace %" PRIu64 "\n", retrace);
            u32 copy = g_drawlog_copy;
            const bool shot_due = g_shot_next < g_shot_retraces.size() && g_shot_retraces[g_shot_next] <= retrace;
            if (copy != UINT32_MAX && !shot_due) {
                std::fprintf(stderr, "[gx] no shot is due at retrace %" PRIu64 "; copy %u is not read back\n", retrace,
                             copy);
                copy = UINT32_MAX;
            }
            aurora::gx::fifo::set_draw_log(true, copy);
        }
        drain_time = timed_drain(retrace);
        apply_copy_readbacks();
        if (drawlog)
            aurora::gx::fifo::set_draw_log(false);
        g_frame_submitted = 0;
        bool shot = end_capture();
        while (g_shot_next < g_shot_retraces.size() && g_shot_retraces[g_shot_next] <= retrace) {
            shot = true;
            g_shot_next++;
        }
        if (shot)
            aurora_request_framebuffer_readback();
        draw_fps_counter();
        draw_notice();
        aurora_end_frame();
        g_copy_readbacks_up_to = aurora_copy_readbacks_requested();
        g_frame_open = false;
        g_frames++;
        if (const AuroraStats* stats = aurora_get_stats()) {
            const u32 draws = __atomic_load_n(&stats->drawCallCount, __ATOMIC_RELAXED);
            g_peak_draws = std::max(g_peak_draws, draws);
            g_draws += draws;
        }
        if (shot)
            write_shot(retrace);
    } else {
        write_held_token();
        gx_byname_buffer_consumed();
        gx_hooks_frame_end(queued_bytes());
        drain_time = timed_drain(retrace);
        apply_copy_readbacks();
        g_frame_submitted = 0;
        if (aurora::gx::fifo::reached_token() != gx_hooks_last_draw_sync())
            g_skip_token_mismatches++;
    }
    g_presents++;
    pump_events();
    follow_waiting_menu(retrace);
    hold_for_menu(retrace, present_start);
    host_sdl_frame();
    begin_frame(retrace);
    start_capture(retrace);
    const auto present_end = std::chrono::steady_clock::now();
    note_hitch(retrace, !rendered, present_start, present_end, drain_time);
    g_last_present = present_end;
    g_present_time += g_last_present - present_start;
}

/** Presents the frame once the game's display copy has been written to the pipe. */
void display_copied(CPUState*, void*) {
    g_copies++;
    present(timers_retraces());
}

/** Names how finished frames reach the screen. */
const char* present_mode_name() {
    switch (aurora::webgpu::g_graphicsConfig.surfaceConfiguration.presentMode) {
    case wgpu::PresentMode::Fifo:
        return "a wait for each refresh (fifo)";
    case wgpu::PresentMode::FifoRelaxed:
        return "a wait for each refresh, late frames at once (relaxed fifo)";
    case wgpu::PresentMode::Immediate:
        return "no wait, may tear (immediate)";
    case wgpu::PresentMode::Mailbox:
        return "the newest frame at each refresh (mailbox)";
    default:
        return "unknown";
    }
}

/** Starts Aurora with its window and, when start names a beginning, the menu; false when there is no window. */
bool open_window(std::optional<GameMenuStart> start) {
    AuroraConfig config{};
    config.appName = "Thawmere";
    config.desiredBackend = backend_from_env();
    config.allowCpuAdapter = true;
    const PlayerWindowSize size = player_window_size();
    config.windowWidth = size.width;
    config.windowHeight = size.height;
    config.startFullscreen = player_fullscreen();
    config.vsync = player_vsync();
    config.maxTextureAnisotropy = player_anisotropy();
    config.msaa = player_multisampling() ? 4 : 1;
    config.allowTextureDumps = player_texture_dumps();
    aurora_set_shadow_map_size(player_shadow_size());
    config.logCallback = on_log;
    config.logLevel = LOG_WARNING;
    config.mem1Size = 0;
    config.mem2Size = 0;
    if (start) {
        config.enableRmlUi = true;
        config.resourcesPath = game_menu_resources();
    }
    char arg0[] = "thawmere-native";
    char* argv[] = {arg0, nullptr};
    const AuroraInfo info = aurora_initialize(1, argv, &config);
    if (!info.window) {
        std::fprintf(stderr, "error: Aurora could not start\n");
        return false;
    }
    g_window = {true, false, info.backend, size, config.startFullscreen, config.maxTextureAnisotropy};
    g_window_size = config.startFullscreen ? size : PlayerWindowSize{info.windowSize.width, info.windowSize.height};
    g_window.menu = start && game_menu_load(aurora::rmlui::get_context(), info.window,
                                            {apply_option, host_sdl_reload, state_disc_id, save_state, load_state,
                                             texture_pack_blank_grain, stop_run},
                                            *start);
    return true;
}

/** The launcher reads the window's size from this line. */
void report_window_size() {
    std::printf("window size at the end: %ux%u\n", g_window_size.width, g_window_size.height);
}

/** Lets GXCopyDisp run and presents the frame when it returns. */
bool copy_display(CPUState* cpu) {
    if (!hooks_after(cpu, display_copied, nullptr))
        std::fprintf(stderr, "[gx] too many pending returns; display copy not presented\n");
    return false;
}

} // namespace

GxFirstRun gx_aurora_first_run(bool (*stopped)(void)) {
    if (player_menu() != PLAYER_MENU_START || !game_menu_only_disc_missing())
        return GX_FIRST_RUN_GO_ON;
    g_stopped = stopped;
    if (!open_window(GameMenuStart::Import) || !g_window.menu)
        return GX_FIRST_RUN_FAILED;
    std::printf("[menu] the game's files are missing; the menu asks for the disc image\n");
    while (game_menu_importing() && !g_closed && !g_stopped()) {
        if (aurora_begin_frame())
            aurora_end_frame();
        wait_for_menu();
        pump_menu_events();
    }
    if (g_closed || g_stopped()) {
        report_window_size();
        return GX_FIRST_RUN_ENDED;
    }
    game_menu_end_import();
    std::printf("[menu] the game's files are there; starting the game\n");
    return GX_FIRST_RUN_GO_ON;
}

bool gx_aurora_init(CPUState* cpu, const SymMap* map, const char* shot_dir, bool (*stopped)(void)) {
    g_cpu = cpu;
    g_stopped = stopped;
    g_shot_dir = shot_dir;
    parse_shots();
    parse_dump();
    parse_skip();
    parse_menu_test();
    parse_number("THAWMERE_HITCH", g_hitch.threshold_ms);
    if (g_hitch.threshold_ms > 60000) {
        std::fprintf(stderr, "[gx] THAWMERE_HITCH %" PRIu64 " is over 60000 ms; ignored\n", g_hitch.threshold_ms);
        g_hitch.threshold_ms = 0;
    }
    const PlayerMenu menu = player_menu();
    if (!g_window.open) {
        std::optional<GameMenuStart> start;
        if (menu != PLAYER_MENU_OFF)
            start = menu == PLAYER_MENU_START ? GameMenuStart::Waiting : GameMenuStart::Closed;
        if (!open_window(start))
            return false;
    }
    g_open = true;
    if (!(g_window.menu && menu == PLAYER_MENU_ON) && g_menu_test.pictures > 0) {
        std::fprintf(stderr, "[gx] THAWMERE_MENU_TEST needs the menu (THAWMERE_MENU=1); ignored\n");
        g_menu_test = {};
    }
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    const bool area_scaling = player_area_scaling();
    aurora_set_resampler(area_scaling ? SAMPLER_AREA : SAMPLER_BILINEAR);
    set_finish({player_edge_smoothing(), static_cast<float>(player_sharpening()) / 100.f,
                static_cast<float>(player_gamma()) / 100.f});
    gx_hooks_set_film_grain(static_cast<float>(player_film_grain()) / 100.f);
    camera_set_view_scale(static_cast<float>(player_field_of_view()) / 100.f);
    if (player_texture_pack())
        set_texture_pack(true);
    g_fps.shown = player_fps_counter();
    const bool wide = sc_aspect_wide();
    picture_init(wide);
    const PictureAspect aspect = picture_aspect();
    VILockAspectRatio(aspect.width, aspect.height);
    const float scale = picture_render_scale();
    VISetFrameBufferScale(scale);
    aurora::gx::recomp::set_guest_address_resolver(resolve, nullptr);
    g_thread = thread_decided(thread_from_env());
    GxDecodeOps ops{queued_bytes, nullptr, nullptr, nullptr, nullptr};
    if (g_thread) {
        aurora::gx::fifo::start_worker();
        ops.flush = flush_to_decoder;
        ops.wait = wait_at_sync;
        ops.token = decoder_token;
        ops.send_token = send_token;
        locked_cache_set_write_barrier(wait_at_dma);
        g_token_wait = token_wait_from_env();
        g_stress_span = stress_from_env();
        if (g_stress_span && gx_byname_active()) {
            std::fprintf(stderr, "[gx] THAWMERE_GX_THREAD_STRESS needs the game's own GX code (THAWMERE_GX_BYNAME=0); "
                                 "ignored\n");
            g_stress_span = 0;
        }
        if (g_stress_span)
            std::printf("[gx] decode stress: command bytes go to the decoder in pieces of 1 to %u bytes\n",
                        g_stress_span);
    } else {
        if (env_asks("THAWMERE_GX_THREAD_STRESS"))
            std::fprintf(stderr, "[gx] THAWMERE_GX_THREAD_STRESS needs the decode thread; ignored\n");
        if (env_asks("THAWMERE_GX_TOKEN_WAIT"))
            std::fprintf(stderr, "[gx] THAWMERE_GX_TOKEN_WAIT needs the decode thread; ignored\n");
    }
    gx_hooks_set_decode(&ops);
    gx_sync_set_decode(&ops);
    gxfifo_enable(on_pipe, nullptr);
    const u32 copy = sym_map_address_of(map, "GXCopyDisp");
    if (copy && hooks_has_handler(copy))
        std::printf("[gx] GXCopyDisp is replaced by name; frames are presented there\n");
    else if (!hooks_filter(map, "GXCopyDisp", copy_display))
        std::fprintf(stderr, "[gx] GXCopyDisp is not in the map; frames are presented at each retrace\n");
    pump_events();
    begin_frame(0);
    if (scale > 0.f)
        std::printf("gx: Aurora started (backend %d, picture %s, %d of %d samples wide, render scale %.3g)\n",
                    static_cast<int>(g_window.backend), wide ? "16:9" : "4:3", picture_line_width(),
                    PICTURE_LINE_SAMPLES, static_cast<double>(scale));
    else
        std::printf("gx: Aurora started (backend %d, picture %s, %d of %d samples wide, render size of the window)\n",
                    static_cast<int>(g_window.backend), wide ? "16:9" : "4:3", picture_line_width(),
                    PICTURE_LINE_SAMPLES);
    std::printf("gx: window %ux%u, %s, presents with %s, texture filtering %ux, %s output scaling\n",
                g_window.size.width, g_window.size.height, g_window.fullscreen ? "fullscreen" : "windowed",
                present_mode_name(), g_window.anisotropy, area_scaling ? "area" : "smooth");
    std::printf("gx: picture finish: edge smoothing %s, sharpening %.0f%%, gamma %.0f%%\n",
                g_finish.smoothEdges ? "on" : "off", static_cast<double>(g_finish.sharpness) * 100.0,
                static_cast<double>(g_finish.gamma) * 100.0);
    return true;
}

void gx_aurora_configure(u32 tv_mode, u32 fb_width, u32 efb_height) {
    if (!g_open)
        return;
    GXRenderModeObj mode{};
    mode.viTVmode = static_cast<decltype(mode.viTVmode)>(tv_mode);
    mode.fbWidth = static_cast<decltype(mode.fbWidth)>(fb_width);
    mode.efbHeight = static_cast<decltype(mode.efbHeight)>(efb_height);
    VIConfigure(&mode);
}

void gx_aurora_display_copied(void) {
    if (g_open)
        display_copied(nullptr, nullptr);
}

bool gx_aurora_capturing(void) {
    return g_capture_open;
}

void gx_aurora_frame(u64 retrace) {
    if (!g_open)
        return;
    if (g_copies == 0 && !gx_byname_draw_open())
        present(retrace);
    else if (!g_thread)
        pump_events();
    else if (std::chrono::steady_clock::now() - g_last_pump > kPumpGap && wait_for_decoder(g_wait_pump)) {
        pump_events();
    }
}

u64 gx_aurora_presents(void) {
    return g_presents;
}

bool gx_aurora_state_ready(void) {
    WaitStat wait{};
    return !g_open || (wait_for_decoder(wait) && !gx_hooks_busy());
}

void gx_aurora_state(StateIo* io) {
    if (!g_open)
        return;
    if (!state_loading(io))
        apply_copy_readbacks();
    gx_hooks_state(g_cpu, io);
    if (!state_loading(io) || !state_ok(io))
        return;
    g_token_held = false;
    const uint64_t requested = aurora_copy_readbacks_requested();
    const auto deadline = std::chrono::steady_clock::now() + kReadbackWait;
    while (aurora_copy_readbacks_pending(requested) && std::chrono::steady_clock::now() < deadline)
        aurora_pump_framebuffer_readback();
    aurora_take_copy_readbacks(
        requested, [](const void*, const uint8_t*, uint32_t, uint32_t, uint32_t, uint32_t, void*) {}, nullptr);
    g_copy_readbacks_up_to = requested;
    const u64 retrace = timers_retraces();
    g_shot_next = static_cast<size_t>(std::lower_bound(g_shot_retraces.begin(), g_shot_retraces.end(), retrace) -
                                      g_shot_retraces.begin());
    g_hitch.retrace = retrace;
}

void gx_aurora_notice(const char* text) {
    g_notice = {text, std::chrono::steady_clock::now() + std::chrono::seconds(3)};
}

void gx_aurora_report(void) {
    if (!g_open)
        return;
    if (g_thread) {
        WaitStat last{};
        if (!wait_for_decoder(last))
            std::fprintf(stderr, "[gx] the run ended inside a by-name draw; its commands were not decoded\n");
    }
    std::printf("\nGX (Aurora)   : %" PRIu64 " pipe bytes, %" PRIu64 " frames presented, %" PRIu64
                " not begun, %" PRIu64 " display copies\n",
                g_bytes, g_frames, g_frames_skipped, g_copies);
    report_window_size();
    const aurora::gx::fifo::StateOnlyCounts state_only = aurora::gx::fifo::state_only_counts();
    std::printf(
        "Without frame : %" PRIu64 " not begun by THAWMERE_GX_SKIP; skipped %" PRIu64 " draws, %" PRIu64
        " copies, %" PRIu64 " Aurora commands; %" PRIu64 " presents without frame where the reached token differs from "
        "the last set\n",
        g_frames_forced, state_only.draws, state_only.copies, state_only.auroraCommands, g_skip_token_mismatches);
    std::printf("Guest memory  : MEM1 host base %p, MEM2 host base %p\n", static_cast<const void*>(g_cpu->ram),
                static_cast<const void*>(g_cpu->exram));
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::printf("Aurora log    : %" PRIu64 " debug, %" PRIu64 " info, %" PRIu64 " warning, %" PRIu64 " error, %" PRIu64
                " fatal\n",
                g_log[LOG_DEBUG], g_log[LOG_INFO], g_log[LOG_WARNING], g_log[LOG_ERROR], g_log[LOG_FATAL]);
    std::printf("Aurora draws  : %" PRIu64 " in all, at most %u in a frame; %u screenshots written\n", g_draws,
                g_peak_draws, g_shots_written);
    if (g_menu_holds)
        std::printf("Menu          : opened %" PRIu64 " times\n", g_menu_holds);
    const aurora::gx::fifo::DrawGuardCounts guards = aurora::gx::fifo::draw_guard_counts();
    std::printf("Short draws   : skipped quads %" PRIu64 ", triangles %" PRIu64 ", strips %" PRIu64 ", fans %" PRIu64
                ", lines %" PRIu64 ", line strips %" PRIu64 ", points %" PRIu64 ", other %" PRIu64 "; %" PRIu64
                " lists with %" PRIu64 " leftover vertices; merges refused: %" PRIu64 " for 16-bit indices, %" PRIu64
                " after a line or point draw, %" PRIu64 " for another vertex format, %" PRIu64 " for an array upload\n",
                guards.skippedQuads, guards.skippedTriangles, guards.skippedStrips, guards.skippedFans,
                guards.skippedLines, guards.skippedLineStrips, guards.skippedPoints, guards.skippedOther,
                guards.leftoverDraws, guards.leftoverVertices, guards.mergesRefused, guards.mergesRefusedAfterLines,
                guards.mergesRefusedOtherFormat, guards.mergesRefusedArrayUpload);
    if (g_first_present.time_since_epoch().count() != 0 && g_last_present > g_first_present) {
        using seconds = std::chrono::duration<double>;
        const double wall = seconds(g_last_present - g_first_present).count();
        const double drain_s = seconds(g_drain_time).count();
        const double present_s = seconds(g_present_time).count();
        std::printf(
            "Frame timing  : drain %.2f s (%.1f%% of %.2f s from first to last present, longest %.1f ms), whole "
            "present incl. drain %.2f s (%.1f%%)\n",
            drain_s, 100.0 * drain_s / wall, wall, seconds(g_peak_drain).count() * 1000.0, present_s,
            100.0 * present_s / wall);
    }
    if (g_hitch.threshold_ms != 0)
        std::printf("Hitches       : %" PRIu64 " frames over %" PRIu64 " ms, longest %.1f ms at retrace %" PRIu64 "\n",
                    g_hitch.count, g_hitch.threshold_ms,
                    std::chrono::duration<double, std::milli>(g_hitch.worst).count(), g_hitch.worst_retrace);
    if (g_thread)
        std::printf("GX decode     : own thread; %" PRIu64 " chunks handed over at flushes, %" PRIu64
                    " at token reads, %" PRIu64 " by the stress mode; waits: %" PRIu64
                    " at draw done or break point %.2f s, %" PRIu64 " before locked-cache DMA %.2f s, %" PRIu64
                    " before window events %.2f s, %" PRIu64 " at token reads %.2f s (%" PRIu64
                    " still short of the token set); inside a by-name draw: %" PRIu64 " hand-overs deferred, %" PRIu64
                    " waits for the handed-over commands only, %" PRIu64 " tokens held until the draw closed\n",
                    g_flush_submits, g_token_submits, g_stress_submits, g_wait_sync.count,
                    std::chrono::duration<double>(g_wait_sync.time).count(), g_wait_dma.count,
                    std::chrono::duration<double>(g_wait_dma.time).count(), g_wait_pump.count,
                    std::chrono::duration<double>(g_wait_pump.time).count(), g_wait_token.count,
                    std::chrono::duration<double>(g_wait_token.time).count(), g_token_short, g_submits_in_draw,
                    g_waits_in_draw, g_tokens_held);
    std::printf("copy readback : %" PRIu64 " written to guest memory, %" PRIu64 " refused outside it, %" PRIu64
                " not written over memory the game wrote after the copy; waited %" PRIu64 " times %.2f s\n",
                g_copy_readbacks[GX_READ_BACK_WRITTEN], g_copy_readbacks[GX_READ_BACK_REFUSED],
                g_copy_readbacks[GX_READ_BACK_REWRITTEN], g_wait_copy_readback.count,
                std::chrono::duration<double>(g_wait_copy_readback.time).count());
    static const char* names[kKinds] = {"generic", "fifo", "display list", "vertex array",
                                        "texture", "tlut", "copy dest"};
    std::printf("guest lookups :");
    for (u32 k = 0; k < kKinds; k++)
        std::printf(" %s %" PRIu64 "/%" PRIu64, names[k], g_resolved[k], g_resolved[k] + g_unresolved[k]);
    std::printf("\nFIFO redirects: %" PRIu64 "\n", gxfifo_redirects());
}

void gx_aurora_shutdown(void) {
    if (!g_window.open)
        return;
    if (g_open)
        aurora::gx::fifo::clear_buffer();
    if (g_thread)
        aurora::gx::fifo::stop_worker();
    if (g_frame_open) {
        aurora_end_frame();
        g_frame_open = false;
    }
    game_menu_unload();
    aurora_shutdown();
    g_open = false;
    g_window = {};
}
