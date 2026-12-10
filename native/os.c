// SPDX-License-Identifier: GPL-3.0-or-later
#include "os.h"

#include "hooks.h"

/**
 * Native replacement for the OS audio-system start-up, which in the SDK boots the audio DSP and calibrates the
 * audio clock: returns at once without touching guest memory.
 */
static void init_audio_system(CPUState* cpu) {
    hook_return(cpu, 0);
}

void os_hooks_init(const SymMap* map) {
    hooks_register(map, "__OSInitAudioSystem", init_audio_system);
}
