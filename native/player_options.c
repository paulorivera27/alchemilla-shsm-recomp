// SPDX-License-Identifier: GPL-3.0-or-later
#include "player_options.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** Returns the value of the environment variable name, or NULL when it is unset or empty. */
static const char* value_of(const char* name) {
    const char* text = getenv(name);
    return text && *text ? text : NULL;
}

/**
 * Reads plain decimal digits from *text up to max and points *text at what follows them; false when there is no digit
 * or the number is larger.
 */
static bool read_number(const char** text, uint32_t max, uint32_t* value) {
    const char* p = *text;
    uint32_t number = 0;
    if (*p < '0' || *p > '9')
        return false;
    for (; *p >= '0' && *p <= '9'; p++) {
        number = number * 10u + (uint32_t)(*p - '0');
        if (number > max)
            return false;
    }
    *text = p;
    *value = number;
    return true;
}

/** Reads a variable with a whole number from min to max; standard when it is unset, empty or not valid. */
static uint32_t read_range(const char* name, uint32_t min, uint32_t max, uint32_t standard) {
    const char* text = value_of(name);
    if (!text)
        return standard;
    uint32_t number = 0;
    const char* rest = text;
    if (read_number(&rest, max, &number) && !*rest && number >= min)
        return number;
    fprintf(stderr, "%s \"%s\" is not a number from %u to %u; using %u\n", name, text, min, max, standard);
    return standard;
}

/** Reads a variable with two words: true for chosen, false for standard (the default). */
static bool read_choice(const char* name, const char* standard, const char* chosen) {
    const char* text = value_of(name);
    if (!text || strcmp(text, standard) == 0)
        return false;
    if (strcmp(text, chosen) == 0)
        return true;
    fprintf(stderr, "%s \"%s\" is not %s or %s; using %s\n", name, text, standard, chosen, standard);
    return false;
}

bool player_fullscreen(void) {
    return read_choice("ALCHEMILLA_DISPLAY", "windowed", "fullscreen");
}

PlayerWindowSize player_window_size(void) {
    const PlayerWindowSize standard = {PLAYER_WINDOW_WIDTH_DEFAULT, PLAYER_WINDOW_HEIGHT_DEFAULT};
    const char* text = value_of("ALCHEMILLA_WINDOW");
    if (!text)
        return standard;
    PlayerWindowSize size = {0, 0};
    const char* rest = text;
    if (read_number(&rest, PLAYER_WINDOW_WIDTH_MAX, &size.width) && *rest++ == 'x' &&
        read_number(&rest, PLAYER_WINDOW_HEIGHT_MAX, &size.height) && !*rest && size.width >= PLAYER_WINDOW_WIDTH_MIN &&
        size.height >= PLAYER_WINDOW_HEIGHT_MIN)
        return size;
    fprintf(stderr, "ALCHEMILLA_WINDOW \"%s\" is not a size from %ux%u to %ux%u; using %ux%u\n", text,
            PLAYER_WINDOW_WIDTH_MIN, PLAYER_WINDOW_HEIGHT_MIN, PLAYER_WINDOW_WIDTH_MAX, PLAYER_WINDOW_HEIGHT_MAX,
            standard.width, standard.height);
    return standard;
}

bool player_vsync(void) {
    return read_choice("ALCHEMILLA_VSYNC", "0", "1");
}

uint16_t player_anisotropy(void) {
    const char* text = value_of("ALCHEMILLA_ANISOTROPY");
    if (!text || strcmp(text, "16") == 0)
        return 16;
    if (strcmp(text, "8") == 0)
        return 8;
    if (strcmp(text, "4") == 0)
        return 4;
    fprintf(stderr, "ALCHEMILLA_ANISOTROPY \"%s\" is not 16, 8 or 4; using 16\n", text);
    return 16;
}

bool player_area_scaling(void) {
    return read_choice("ALCHEMILLA_SCALING", "smooth", "area");
}

bool player_multisampling(void) {
    return read_choice("ALCHEMILLA_MSAA", "off", "4x");
}

uint32_t player_shadow_size(void) {
    static const uint32_t sizes[] = {512, 1024, 2048, 4096};
    const char* text = value_of("ALCHEMILLA_SHADOWS");
    if (!text || strcmp(text, "auto") == 0)
        return 0;
    const char* rest = text;
    uint32_t size = 0;
    if (read_number(&rest, sizes[3], &size) && !*rest)
        for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
            if (size == sizes[i])
                return size;
    fprintf(stderr, "ALCHEMILLA_SHADOWS \"%s\" is not auto, 512, 1024, 2048 or 4096; using auto\n", text);
    return 0;
}

bool player_texture_pack(void) {
    return read_choice("ALCHEMILLA_TEXTURES", "off", "on");
}

bool player_texture_dumps(void) {
    return read_choice("ALCHEMILLA_TEXTURE_DUMPS", "0", "1");
}

bool player_edge_smoothing(void) {
    return read_choice("ALCHEMILLA_ANTIALIASING", "off", "fxaa");
}

uint32_t player_sharpening(void) {
    return read_range("ALCHEMILLA_SHARPENING", 0, 100, 0);
}

uint32_t player_gamma(void) {
    return read_range("ALCHEMILLA_GAMMA", PLAYER_GAMMA_MIN, PLAYER_GAMMA_MAX, 100);
}

uint32_t player_field_of_view(void) {
    return read_range("ALCHEMILLA_FOV", PLAYER_FIELD_OF_VIEW_MIN, PLAYER_FIELD_OF_VIEW_MAX, 100);
}

uint32_t player_film_grain(void) {
    return read_range("ALCHEMILLA_FILM_GRAIN", 0, 100, 100);
}

bool player_skip_intro(void) {
    return read_choice("ALCHEMILLA_SKIP_INTRO", "0", "1");
}

bool player_fps_counter(void) {
    return read_choice("ALCHEMILLA_FPS", "0", "1");
}

PlayerMenu player_menu(void) {
    const char* text = value_of("ALCHEMILLA_MENU");
    if (!text || strcmp(text, "0") == 0)
        return PLAYER_MENU_OFF;
    if (strcmp(text, "1") == 0)
        return PLAYER_MENU_ON;
    if (strcmp(text, "start") == 0)
        return PLAYER_MENU_START;
    fprintf(stderr, "ALCHEMILLA_MENU \"%s\" is not 0, 1 or start; using 0\n", text);
    return PLAYER_MENU_OFF;
}

uint32_t player_volume(void) {
    return read_range("ALCHEMILLA_VOLUME", 0, 100, 100);
}

uint64_t player_dispatch_limit(const uint64_t* given, bool stops_at_retrace, bool play_session) {
    if (given)
        return *given;
    return stops_at_retrace || play_session ? UINT64_MAX : PLAYER_DISPATCH_LIMIT_DEFAULT;
}
