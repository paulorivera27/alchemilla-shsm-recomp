// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"

#include "audio_sink.h"

#include <inttypes.h>
#include <stdio.h>

static AudioSink g_sink;
static bool g_sink_ready;
static FILE* g_sink_file;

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
    if (!g_sink_ready) {
        audio_sink_init(&g_sink, sink_load16);
        g_sink_ready = true;
    }
    audio_sink_set_output(&g_sink, audio_sink_write_wav, g_sink_file);
    return true;
}

void audio_sink_finish(void) {
    if (g_sink_file && !audio_sink_close_wav(g_sink_file))
        fprintf(stderr, "[audio] writing the capture failed, it is incomplete\n");
    g_sink_file = NULL;
    if (g_sink_ready)
        audio_sink_set_output(&g_sink, NULL, NULL);
}

void audio_report(void) {
    if (!g_sink_ready)
        return;
    printf("audio sink    : %" PRIu64 " periods sent (%" PRIu64 " frames), %" PRIu64 " unfed, %" PRIu64 " oversize%s\n",
           g_sink.periods_sent, g_sink.frames_sent, g_sink.periods_unfed, g_sink.oversize,
           g_sink_file ? ", capturing" : "");
}
