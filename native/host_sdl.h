// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_HOST_SDL_H
#define THAWMERE_HOST_SDL_H

#include <SDL3/SDL_events.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Writes the bindings file path into out: THAWMERE_INPUT when set and not empty, else
 * $XDG_CONFIG_HOME/Thawmere/input.ini when XDG_CONFIG_HOME is absolute, else ~/.config/Thawmere/input.ini (the
 * folders are made with mode 0700 when missing). Set but empty is reported and the default path used. Returns false
 * when no path can be made.
 */
bool host_sdl_bindings_path(char* out, size_t size);

/**
 * Starts live input for the window mode: loads the bindings file (writing the defaults on first start) into native
 * WPAD's host input layer and marks live devices present. The bindings path, or that there is none, goes to stderr.
 * A gamepad SDL lists is taken only when the window library already has it open; none is opened here (one opened later
 * is taken at its added event). Call after the window exists.
 */
void host_sdl_start(void);

/** Feeds one window event (keyboard, mouse, gamepad) to the host input layer; others are ignored. */
void host_sdl_event(const SDL_Event* event);

/**
 * Once per presented frame: hides or shows the system cursor, and starts, refreshes or stops each gamepad's rumble from
 * the motors of its channel.
 */
void host_sdl_frame(void);

/** Stops every rumble, shows the cursor again and ends live input. */
void host_sdl_stop(void);

#ifdef __cplusplus
}
#endif

#endif
