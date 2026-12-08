// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"

#include "audio_sink.h"
#include "hooks.h"
#include "timers.h"

#include <inttypes.h>
#include <stdio.h>

static u32 g_frame_callback;
static u32 g_post_frame_slot;
static u32 g_dma_callback;
static u32 g_resume_callback;
static u32 g_dma_length;
static bool g_dma_started;
static AudioSink g_sink;
static bool g_sink_ready;
static FILE* g_sink_file;

#define AUDIO_RATE_HZ 32000ull
#define AUDIO_BYTES_PER_SAMPLE_PAIR 4ull

/** Returns the timebase ticks the audio interface takes to play length bytes of 16-bit stereo samples at 32 kHz. */
static u64 period_for(u32 length) {
    return (u64)length * TIMERS_TIMEBASE_HZ / (AUDIO_BYTES_PER_SAMPLE_PAIR * AUDIO_RATE_HZ);
}

/** Runs the audio clock while a DMA with a length is started, and stops it otherwise. */
static void apply_clock(CPUState* cpu) {
    timers_audio_set(cpu, g_dma_started ? period_for(g_dma_length) : 0, g_resume_callback, g_dma_callback);
}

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

/** Makes sure the sink exists and reads guest memory through cpu. */
static AudioSink* sink_for(CPUState* cpu) {
    if (!g_sink_ready) {
        audio_sink_init(&g_sink, sink_load16);
        g_sink_ready = true;
    }
    audio_sink_set_memory(&g_sink, cpu);
    return &g_sink;
}

/** AIInitDMA observed: records the buffer length, which sets the period of the audio clock, and arms the sink. */
static void dma_init(CPUState* cpu) {
    audio_sink_arm(sink_for(cpu), hook_arg(cpu, 0), hook_arg(cpu, 1));
    g_dma_length = hook_arg(cpu, 1);
    apply_clock(cpu);
}

/** AIStartDMA observed: starts the audio clock. */
static void dma_start(CPUState* cpu) {
    audio_sink_start(sink_for(cpu));
    g_dma_started = true;
    apply_clock(cpu);
}

/** AIStopDMA observed: stops the audio clock. */
static void dma_stop(CPUState* cpu) {
    audio_sink_stop(sink_for(cpu));
    g_dma_started = false;
    timers_audio_stop(cpu);
}

/** __AXOutInitDSP: returns 0 without booting the DSP task. */
static void ax_out_init_dsp(CPUState* cpu) {
    hook_return(cpu, 0);
}

/** __AXOutQuit: stops the audio clock, clears the frame callback, the second callback slot and the AI DMA callback,
 * then returns 0. */
static void ax_out_quit(CPUState* cpu) {
    g_dma_started = false;
    timers_audio_stop(cpu);
    mem_write32(cpu, g_frame_callback, 0);
    mem_write32(cpu, g_post_frame_slot, 0);
    mem_write32(cpu, g_dma_callback, 0);
    hook_return(cpu, 0);
}

void audio_hooks_init(const SymMap* map) {
    g_dma_started = false;
    g_dma_length = 0;
    g_resume_callback = sym_map_address_of(map, "__AXDSPResumeCallback");
    hooks_register(map, "__AXOutInitDSP", ax_out_init_dsp);
    g_frame_callback = sym_map_address_of(map, "ax_frame_callback");
    g_post_frame_slot = sym_map_address_of(map, "ax_post_frame_slot");
    g_dma_callback = sym_map_address_of(map, "ax_dma_callback");
    bool quit_hooked = false;
    if (g_frame_callback && g_post_frame_slot && g_dma_callback)
        quit_hooked = hooks_register(map, "__AXOutQuit", ax_out_quit);
    else
        fprintf(stderr, "[audio] AX callback slots missing from the map, __AXOutQuit not hooked\n");
    if (quit_hooked && g_resume_callback && sym_map_address_of(map, "AIInitDMA") &&
        sym_map_address_of(map, "AIStartDMA") && sym_map_address_of(map, "AIStopDMA")) {
        hooks_observe(map, "AIInitDMA", dma_init);
        hooks_observe(map, "AIStartDMA", dma_start);
        hooks_observe(map, "AIStopDMA", dma_stop);
    } else {
        fprintf(stderr, "[audio] AI DMA names, the DSP resume callback or the quit hook missing, no audio clock\n");
    }
}

/**
 * AIGetDMAStartAddr: returns the physical address of the last armed buffer masked to 0x03FFFFE0, which assumes the
 * buffer lies in MEM1 (the library reserves its output buffers in MEM1); the mask is unverified for MEM2 and for
 * unaligned values. The movie player calls it right after the AX frame armed its buffer, to find that buffer and mix
 * into its own.
 */
static void ai_get_dma_start_addr(CPUState* cpu) {
    hook_return(cpu, audio_sink_last_armed(sink_for(cpu)) & 0x03FFFFE0u);
}

void audio_hooks_init_native(const SymMap* map) {
    hooks_register(map, "AIGetDMAStartAddr", ai_get_dma_start_addr);
    g_dma_started = false;
    g_dma_length = 0;
    g_resume_callback = sym_map_address_of(map, "__AXDSPResumeCallback");
    if (!g_resume_callback)
        fprintf(stderr, "[audio] the DSP resume callback is not in the map, no period notification for the sink\n");
    g_dma_callback = sym_map_address_of(map, "ax_dma_callback");
    if (g_dma_callback && sym_map_address_of(map, "AIInitDMA") && sym_map_address_of(map, "AIStartDMA") &&
        sym_map_address_of(map, "AIStopDMA")) {
        hooks_observe(map, "AIInitDMA", dma_init);
        hooks_observe(map, "AIStartDMA", dma_start);
        hooks_observe(map, "AIStopDMA", dma_stop);
    } else {
        fprintf(stderr, "[audio] AI DMA names or the AI DMA callback slot missing, no audio clock\n");
    }
}

void audio_period(CPUState* cpu) {
    audio_sink_period(sink_for(cpu));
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
