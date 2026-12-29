// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_CAMERA_H
#define ALCHEMILLA_CAMERA_H

#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Hooks the game's camera_set_view, which gives its scene camera the width of the view. When the verified map
 * does not have that name at the address of the symbol map, or something else handles the function, nothing is hooked,
 * the view keeps its width and stderr says so.
 */
void camera_hooks_init(const SymMap* map, const char* verified_path);

/** Sets how wide the scene camera sees compared with the game's own view: 1 is the original (the default). */
void camera_set_view_scale(float scale);

/** Prints how often the view was set and its scale; nothing without the hook. */
void camera_hooks_report(void);

#ifdef __cplusplus
}
#endif

#endif
