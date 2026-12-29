// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_PICTURE_H
#define ALCHEMILLA_PICTURE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Samples of the console's whole video line. */
#define PICTURE_LINE_SAMPLES 720

/** The shape of the shown picture as a fraction, width over height. */
typedef struct {
    int width;
    int height;
} PictureAspect;

/**
 * Chooses the shape of the picture for this run: 16:9 when wide, else 4:3, narrowed to the part of the console's
 * 720-sample line that ALCHEMILLA_PICTURE_WIDTH (640 to 720) says the picture fills. Unset or empty is 720, the whole
 * line; any other value is reported and 720 used.
 */
void picture_init(bool wide);

/** Returns how many samples of the line the picture fills. */
int picture_line_width(void);

/** Returns the shape picture_init chose, 16:9 before it. The picture is centred in the window at this shape. */
PictureAspect picture_aspect(void);

/**
 * Reads ALCHEMILLA_RES: 1080p when unset or empty, whatever the window's size; auto (render at the window's size),
 * native (the game's own framebuffer size), Nx for N times native (1-8) or Np for N lines (480-3840). Returns the scale
 * over native, 0 for auto; any other value is reported and the default is used.
 */
float picture_render_scale(void);

/** Returns what picture_render_scale gives for the value text of ALCHEMILLA_RES; NULL is unset. */
float picture_scale_of(const char* text);

#ifdef __cplusplus
}
#endif

#endif
