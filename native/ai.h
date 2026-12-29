// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_AI_H
#define ALCHEMILLA_AI_H

#include "core/cpu.h"
#include "sym_map.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Replaces the audio interface library by name with native code: AIInit, AICheckInit, AIRegisterDMACallback,
 * AIInitDMA, AIStartDMA, AIStopDMA, AIGetDMAStartAddr, AIGetDMALength and AIGetDMABytesLeft. The library keeps the
 * DMA callback, the programmed buffer and the started state itself and owns one period on emulated time: while the
 * DMA runs, each period plays the buffer programmed during the previous one (it goes to the audio sink) and lasts
 * that buffer's length as 16-bit stereo at 32 kHz; at the start of each period the registered callback is queued.
 * Callbacks run on the stack of the interrupted code; the stack AIInit is given is not used. Returns false, with a
 * message and nothing registered, when a name is missing from the map or already has a handler; when a hook fails
 * after those checks it returns false with the names before it registered.
 */
bool ai_hooks_init(const SymMap* map);

/** Prints the state and counts of the native library; prints nothing when it is not in use. */
void ai_report(void);

/** Saves or loads the audio interface: its callback, its buffer and whether it plays. */
void ai_state(StateIo* io);

#ifdef __cplusplus
}
#endif

#endif
