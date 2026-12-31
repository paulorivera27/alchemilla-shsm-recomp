// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_VI_H
#define ALCHEMILLA_VI_H

#include "core/cpu.h"
#include "hooks.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Byte offsets of the fields read from the game's render mode object; every value comes from the graphics layout. */
typedef struct {
    u32 tv_mode;
    u32 fb_width;
    u32 efb_height;
} ViRenderModeLayout;

/** Receives the TV mode and embedded frame buffer size of a render mode the game configures. */
typedef void (*ViConfigureFn)(u32 tv_mode, u32 fb_width, u32 efb_height);

/**
 * Replaces the console's whole video library by name with native code, for a run that shows the picture through Aurora.
 * map is the symbol map and verified the verified map: a function is replaced only when it is in both at the same
 * address and has no handler yet. layout gives the render mode offsets (NULL when the layout has none) and configure
 * receives each accepted render mode (NULL for none). The wait queue is eight bytes of guest memory taken with
 * boot_reserve, or at queue_address when that is not 0. Native state starts here: retrace count 0, interlaced scan, the
 * TV format of the low-memory word, black on, no callbacks. The retrace tick is a native source of timers.h that starts
 * when the game first calls VIInit; call this after timers_hooks_init and instead of timers_watch_vi_init.
 *
 * Every video function of the game's code is replaced: the retrace and timing functions (VIInit starts the tick and
 * lets the OS deliver the video interrupt; VIWaitForRetrace sleeps the calling thread on the wait queue until the next
 * retrace, with external interrupts held off until it sleeps; callbacks run at each retrace; the field, line, TV format
 * and scan mode are answered from the native state and the tick), the display settings (a render mode applies at once
 * and reaches configure; pan, frame buffer and black become current at the first retrace after VIFlush; none of them
 * changes the picture) and the encoder setters, which do nothing. The video library's internal functions are replaced
 * by reporting stubs that return 0. ALCHEMILLA_VI_LOG=1 prints one stderr line per call.
 *
 * Returns false, after one stderr line per reason and with nothing hooked, when a function is not usable, the layout is
 * missing, the wait queue cannot be reserved, or OSSleepThread, OSWakeupThread or __OSUnmaskInterrupts is missing or
 * __OSUnmaskInterrupts already has a handler. An internal function that is not usable is reported and skipped. The one
 * exception is a failure of the hook registry itself (a full hook table) after the checks passed: it is reported, and
 * the names hooked until then, with the native retrace source, stay in place; the caller must not run on.
 */
bool vi_native_register(CPUState* cpu, const SymMap* map, const SymMap* verified, const ViRenderModeLayout* layout,
                        ViConfigureFn configure, u32 queue_address);

/** Returns the black state in force (VISetBlack applies at the first retrace after VIFlush); true before any change. */
bool vi_native_black(void);

/**
 * Saves or loads the state of native video: the current and pending settings, a pending flush, the retrace count, the
 * callbacks, the gamma and the counts of the report. A load passes the loaded render mode, if one was configured, to
 * the configure function. A state is refused when VIInit was called in only one of the two runs, when the wait queue is
 * at another address and when a render mode is out of range.
 */
void vi_state(StateIo* io);

/** Prints the calls per name, the settings and the retrace state; prints nothing when native video is not registered.
 */
void vi_native_report(void);

#ifdef __cplusplus
}
#endif

#endif
