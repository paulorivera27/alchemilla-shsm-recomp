// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"

#include "audio_sink.h"
#include "state_io.h"

#include <inttypes.h>
#include <stdio.h>

static AudioSink g_sink;
static bool g_sink_ready;
static FILE* g_sink_file;
static AudioSinkOutput g_live;
static void* g_live_ctx;

#define PHYSICAL_MEM1_SIZE 0x01800000u
#define PHYSICAL_MEM2_BASE 0x10000000u

/** Reads a big-endian halfword of a DMA buffer at a physical or cached virtual address. */
static uint16_t sink_load16(void* ctx, uint32_t address) {
    const uint32_t physical = address & 0x3FFFFFFFu;
    const uint32_t virtual_address = physical >= PHYSICAL_MEM2_BASE  ? 0x90000000u + (physical - PHYSICAL_MEM2_BASE)
                                     : physical < PHYSICAL_MEM1_SIZE ? 0x80000000u + physical
                                                                     : address;
    return mem_read16((CPUState*)ctx, virtual_address);
}

/** Sends a block to the WAV capture and to the live output, whichever are set. */
static void fan_out(void* ctx, const int16_t* samples, uint32_t frames) {
    (void)ctx;
    if (g_sink_file)
        audio_sink_write_wav(g_sink_file, samples, frames);
    if (g_live)
        g_live(g_live_ctx, samples, frames);
}

/** Points the sink at the fan-out while either output is set, and at nothing otherwise. */
static void update_output(void) {
    if (!g_sink_ready) {
        audio_sink_init(&g_sink, sink_load16);
        g_sink_ready = true;
    }
    audio_sink_set_output(&g_sink, g_sink_file || g_live ? fan_out : NULL, NULL);
}

AudioSink* audio_sink_for(CPUState* cpu) {
    if (!g_sink_ready) {
        audio_sink_init(&g_sink, sink_load16);
        g_sink_ready = true;
    }
    audio_sink_set_memory(&g_sink, cpu);
    return &g_sink;
}

bool audio_sink_to_wav(const char* private_dir, const char* path) {
    if (!audio_sink_path_allowed(private_dir, path)) {
        fprintf(stderr, "[audio] the sink file %s is not inside %s, no capture\n", path, private_dir);
        return false;
    }
    g_sink_file = audio_sink_open_wav_in(private_dir, path);
    if (!g_sink_file) {
        fprintf(stderr, "[audio] cannot open %s, no capture\n", path);
        return false;
    }
    update_output();
    return true;
}

void audio_set_live(AudioSinkOutput output, void* ctx) {
    g_live = output;
    g_live_ctx = output ? ctx : NULL;
    update_output();
}

void audio_sink_finish(void) {
    if (g_sink_file && !audio_sink_close_wav(g_sink_file))
        fprintf(stderr, "[audio] writing the capture failed, it is incomplete\n");
    g_sink_file = NULL;
    if (g_sink_ready)
        update_output();
}

void audio_report(void) {
    if (!g_sink_ready)
        return;
    printf("audio sink    : %" PRIu64 " periods sent (%" PRIu64 " frames), %" PRIu64 " unfed, %" PRIu64 " oversize%s\n",
           g_sink.periods_sent, g_sink.frames_sent, g_sink.periods_unfed, g_sink.oversize,
           g_sink_file ? ", capturing" : "");
}

void audio_state(StateIo* io) {
    state_begin(io, "audio-sink", 1);
    STATE_VALUE(io, g_sink.started);
    STATE_VALUE(io, g_sink.armed);
    STATE_VALUE(io, g_sink.address);
    STATE_VALUE(io, g_sink.length);
    state_end(io);
}
