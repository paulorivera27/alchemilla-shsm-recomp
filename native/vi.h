// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_VI_H
#define THAWMERE_VI_H

#include "core/cpu.h"
#include "hooks.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Byte offsets of the fields read from the game's render mode object; every value comes from the private layout. */
typedef struct {
    u32 tv_mode;
    u32 fb_width;
    u32 efb_height;
} ViRenderModeLayout;

/** Receives the TV mode and embedded frame buffer size of a render mode the game configures. */
typedef void (*ViConfigureFn)(u32 tv_mode, u32 fb_width, u32 efb_height);

/** One native video function: the SDK function name it hooks and its handler. */
typedef struct {
    const char* name;
    HookFilterFn fn;
} ViHook;

/**
 * Prepares the native video functions of the by-name mode: forgets the configured mode and the counts, and keeps the
 * render mode offsets and the function that receives each configured mode (NULL for none). The retrace they answer
 * from is the tick of timers.h; the caller starts watching VIInit for it with timers_watch_vi_init.
 */
void vi_native_init(const ViRenderModeLayout* layout, ViConfigureFn configure);

/**
 * Returns the hooks and their number. VIConfigure lets the game's function run and passes on the TV mode and the size
 * of a render mode with a known scan mode and a size from 1x1 to 640x528; others are counted and not passed on. The
 * other three replace the game's functions, which read video registers: VIGetNextField returns 0 or 1, alternating with
 * each retrace period (1 before the tick starts); VIGetCurrentLine returns the line the beam would be on within the
 * current period, 0 to 262 for a field or 0 to 524 in progressive mode (0 before the tick starts); VIGetScanMode
 * returns the scan mode of the last configured render mode (0, interlaced, before one). The tick (60000/1001 Hz) and
 * the line count are NTSC timing whatever the TV format, and a configured scan mode applies at once, not at the next
 * flushed retrace.
 */
const ViHook* vi_native_hooks(u32* count);

/** Prints the calls per hook and the last configured mode. */
void vi_native_report(void);

#ifdef __cplusplus
}
#endif

#endif
