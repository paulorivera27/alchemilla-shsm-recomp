// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"

#include "hooks.h"

#include <stdio.h>

static u32 g_frame_callback;
static u32 g_post_frame_slot;
static u32 g_dma_callback;

/** __AXOutInitDSP: returns at once instead of booting the DSP task and waiting for its init callback. */
static void ax_out_init_dsp(CPUState* cpu) {
    hook_return(cpu, 0);
}

/**
 * __AXOutQuit: clears the frame callback, the second callback slot and the registered AI DMA callback, as the
 * function does, and returns. The original also cancels the DSP task, stops the AI DMA and waits for the task's
 * done callback, which never comes here.
 */
static void ax_out_quit(CPUState* cpu) {
    mem_write32(cpu, g_frame_callback, 0);
    mem_write32(cpu, g_post_frame_slot, 0);
    mem_write32(cpu, g_dma_callback, 0);
    hook_return(cpu, 0);
}

void audio_hooks_init(const SymMap* map) {
    hooks_register(map, "__AXOutInitDSP", ax_out_init_dsp);
    g_frame_callback = sym_map_address_of(map, "ax_frame_callback");
    g_post_frame_slot = sym_map_address_of(map, "ax_post_frame_slot");
    g_dma_callback = sym_map_address_of(map, "ax_dma_callback");
    if (g_frame_callback && g_post_frame_slot && g_dma_callback)
        hooks_register(map, "__AXOutQuit", ax_out_quit);
    else
        fprintf(stderr, "[audio] AX callback slots missing from the map, __AXOutQuit not hooked\n");
}
