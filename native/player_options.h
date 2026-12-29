// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * The player's options, each read from one environment variable. Unset or empty is the default; any other value that is
 * not listed is reported on stderr and the default used.
 */
#ifndef ALCHEMILLA_PLAYER_OPTIONS_H
#define ALCHEMILLA_PLAYER_OPTIONS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Smallest and largest window size in window units, and the default. */
#define PLAYER_WINDOW_WIDTH_MIN 640u
#define PLAYER_WINDOW_HEIGHT_MIN 480u
#define PLAYER_WINDOW_WIDTH_MAX 7680u
#define PLAYER_WINDOW_HEIGHT_MAX 4320u
#define PLAYER_WINDOW_WIDTH_DEFAULT 1920u
#define PLAYER_WINDOW_HEIGHT_DEFAULT 1080u

/** Lowest and highest gamma in percent. */
#define PLAYER_GAMMA_MIN 50u
#define PLAYER_GAMMA_MAX 200u

/** Narrowest and widest field of view in percent of the game's own. */
#define PLAYER_FIELD_OF_VIEW_MIN 80u
#define PLAYER_FIELD_OF_VIEW_MAX 150u

/** The dispatch limit of a run that is neither a play session nor given a limit of its own. */
#define PLAYER_DISPATCH_LIMIT_DEFAULT 200000000ull

/** A window size in window units. */
typedef struct {
    uint32_t width;
    uint32_t height;
} PlayerWindowSize;

/** ALCHEMILLA_DISPLAY: true for fullscreen, false for windowed (the default). */
bool player_fullscreen(void);

/** ALCHEMILLA_WINDOW: <width>x<height> within the limits above; default 1920x1080. */
PlayerWindowSize player_window_size(void);

/** ALCHEMILLA_VSYNC: 0 or 1; default off. */
bool player_vsync(void);

/**
 * ALCHEMILLA_ANISOTROPY: 16, 8 or 4, the samples used where the game asks for its highest filtering, and half of them
 * where it asks for the middle level; default 16.
 */
uint16_t player_anisotropy(void);

/** ALCHEMILLA_SCALING: true for area, false for smooth (the default). */
bool player_area_scaling(void);

/** ALCHEMILLA_MSAA: true for 4x, false for off (the default). */
bool player_multisampling(void);

/** ALCHEMILLA_SHADOWS: the side of the shadow map in texels, or 0 for auto (the default), the scale of the picture. */
uint32_t player_shadow_size(void);

/** ALCHEMILLA_TEXTURES: true for on, false for off (the default). */
bool player_texture_pack(void);

/** ALCHEMILLA_TEXTURE_DUMPS: true for 1, false for 0 (the default). */
bool player_texture_dumps(void);

/** ALCHEMILLA_ANTIALIASING: true for fxaa, false for off (the default). */
bool player_edge_smoothing(void);

/** ALCHEMILLA_SHARPENING: 0 to 100 percent; default 0. */
uint32_t player_sharpening(void);

/** ALCHEMILLA_GAMMA: 50 to 200 percent, brighter middle tones above 100; default 100. */
uint32_t player_gamma(void);

/** ALCHEMILLA_FOV: 80 to 150 percent of the width the game's scene camera sees; default 100. */
uint32_t player_field_of_view(void);

/** ALCHEMILLA_FILM_GRAIN: 0 to 100 percent of the game's own film grain; default 100. */
uint32_t player_film_grain(void);

/** ALCHEMILLA_SKIP_INTRO: 0 or 1; default off. */
bool player_skip_intro(void);

/** ALCHEMILLA_FPS: 0 or 1; default off. */
bool player_fps_counter(void);

/** The menu over the game: none, opened by the player, or open from the start with the game running behind it. */
typedef enum { PLAYER_MENU_OFF, PLAYER_MENU_ON, PLAYER_MENU_START } PlayerMenu;

/** ALCHEMILLA_MENU: 0, 1 or start; default 0. */
PlayerMenu player_menu(void);

/** ALCHEMILLA_VOLUME: 0 to 100 percent; default 100. */
uint32_t player_volume(void);

/**
 * Returns the number of dispatches after which the run stops, UINT64_MAX for no limit: given (from --limit) when it is
 * not NULL, else no limit when the run is a play session or ends at a retrace, else PLAYER_DISPATCH_LIMIT_DEFAULT.
 */
uint64_t player_dispatch_limit(const uint64_t* given, bool stops_at_retrace, bool play_session);

#ifdef __cplusplus
}
#endif

#endif
