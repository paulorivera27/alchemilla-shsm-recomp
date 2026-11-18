// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"

#include "hooks.h"
#include "timers.h"

#include <stdio.h>

static u32 g_frame_callback;
static u32 g_post_frame_slot;
static u32 g_dma_callback;
static u32 g_resume_callback;
static u32 g_dma_length;
static bool g_dma_started;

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

/** AIInitDMA observed: records the buffer length, which sets the period of the audio clock. */
static void dma_init(CPUState* cpu) {
    g_dma_length = hook_arg(cpu, 1);
    apply_clock(cpu);
}

/** AIStartDMA observed: starts the audio clock. */
static void dma_start(CPUState* cpu) {
    g_dma_started = true;
    apply_clock(cpu);
}

/** AIStopDMA observed: stops the audio clock. */
static void dma_stop(CPUState* cpu) {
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

void audio_hooks_init_native(const SymMap* map) {
    g_dma_started = false;
    g_dma_length = 0;
    g_resume_callback = 0;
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
