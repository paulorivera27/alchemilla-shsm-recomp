// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_GX_AURORA_H
#define ALCHEMILLA_GX_AURORA_H

#include "core/cpu.h"
#include "state_io.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** What came of gx_aurora_first_run(). */
typedef enum { GX_FIRST_RUN_GO_ON, GX_FIRST_RUN_ENDED, GX_FIRST_RUN_FAILED } GxFirstRun;

/**
 * With ALCHEMILLA_MENU=start, when only the game's own files are missing, opens the window with the menu, which imports
 * them from a disc image, and goes on once they are there; the window stays open for gx_aurora_init. The settings
 * changed meanwhile are in the environment then, so call it before anything reads them. Does nothing when the files are
 * there or when more than they are missing. Returns whether to go on, the player or stopped ended the run, or Aurora or
 * the menu could not start.
 */
GxFirstRun gx_aurora_first_run(bool (*stopped)(void));

/**
 * Starts Aurora, unless gx_aurora_first_run has, and routes the write-gather pipe to its command decoder. The backend
 * comes from ALCHEMILLA_GX_BACKEND (auto, vulkan, opengl or null; see launcher/graphics_start.hpp).
 * Guest memory is resolved for display lists, arrays and textures. ALCHEMILLA_GX_SHOTS lists retrace numbers whose
 * frames are saved as PNG files in shot_dir; ALCHEMILLA_GX_DUMP names a retrace whose frame's command bytes are written
 * there. A frame is presented when GXCopyDisp returns, or when a by-name GXCopyDisp already has the address, through
 * gx_aurora_display_copied; until the first display copy, at each retrace. In by-name mode the pipe bytes reach Aurora
 * through gx_byname_pipe. The picture keeps the aspect ratio the console setting reports to the game
 * (ALCHEMILLA_ASPECT), centred in the window and narrower when ALCHEMILLA_PICTURE_WIDTH asks for it; ALCHEMILLA_RES
 * sets the render size (picture.h has both). A screenshot holds the rendered framebuffer, so with a render size other
 * than auto it is not stretched to the aspect ratio. The window's mode and size, vsync, texture filtering, output
 * scaling and the FPS counter come from player_options.h; F11 switches between the window and fullscreen. In every
 * window run it also stops ImGui from changing the mouse cursor, for any Aurora overlay too. With ALCHEMILLA_MENU,
 * Escape and the Guide button open the menu: the game is held at the end of its present and the last picture shown
 * again under the menu until it is closed, or until stopped returns true. Returns false when Aurora cannot start.
 */
bool gx_aurora_init(CPUState* cpu, const SymMap* map, const char* shot_dir, bool (*stopped)(void));

/**
 * Gives Aurora the TV mode and embedded frame buffer size of the render mode the game configures; does nothing while
 * Aurora is not running.
 */
void gx_aurora_configure(u32 tv_mode, u32 fb_width, u32 efb_height);

/** Counts a display copy and presents the frame; for a GXCopyDisp replaced by name. */
void gx_aurora_display_copied(void);

/** Returns whether a frame capture (the F9 key, or ALCHEMILLA_GX_DRAWLOG with the decode thread) is open. */
bool gx_aurora_capturing(void);

/**
 * At a retrace: handles window events, and presents the frame while no display copy has been seen and no by-name draw
 * is receiving vertex bytes.
 */
void gx_aurora_frame(u64 retrace);

/** Returns the number of presents so far, frames that could not be opened included. */
u64 gx_aurora_presents(void);

/**
 * Waits for the decoder and returns whether the graphics state can be saved or loaded now (gx_hooks_busy). Always true
 * without a window.
 */
bool gx_aurora_state_ready(void);

/**
 * Saves or loads the graphics state (gx_hooks_state), after the timers. A save first writes the texture copies on their
 * way back to guest memory there, so save that memory later; a load drops them, and the screenshots of retraces before
 * the one loaded. Nothing without a window.
 */
void gx_aurora_state(StateIo* io);

/** Shows a line of text over the picture for three seconds. */
void gx_aurora_notice(const char* text);

/** Prints the bytes, frames and Aurora log counts. */
void gx_aurora_report(void);

/** Closes the open frame and shuts Aurora down; does nothing without a window. */
void gx_aurora_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
