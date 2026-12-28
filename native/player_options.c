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
    return read_choice("THAWMERE_DISPLAY", "windowed", "fullscreen");
}

PlayerWindowSize player_window_size(void) {
    const PlayerWindowSize standard = {PLAYER_WINDOW_WIDTH_DEFAULT, PLAYER_WINDOW_HEIGHT_DEFAULT};
    const char* text = value_of("THAWMERE_WINDOW");
    if (!text)
        return standard;
    PlayerWindowSize size = {0, 0};
    const char* rest = text;
    if (read_number(&rest, PLAYER_WINDOW_WIDTH_MAX, &size.width) && *rest++ == 'x' &&
        read_number(&rest, PLAYER_WINDOW_HEIGHT_MAX, &size.height) && !*rest && size.width >= PLAYER_WINDOW_WIDTH_MIN &&
        size.height >= PLAYER_WINDOW_HEIGHT_MIN)
        return size;
    fprintf(stderr, "THAWMERE_WINDOW \"%s\" is not a size from %ux%u to %ux%u; using %ux%u\n", text,
            PLAYER_WINDOW_WIDTH_MIN, PLAYER_WINDOW_HEIGHT_MIN, PLAYER_WINDOW_WIDTH_MAX, PLAYER_WINDOW_HEIGHT_MAX,
            standard.width, standard.height);
    return standard;
}

bool player_vsync(void) {
    return read_choice("THAWMERE_VSYNC", "0", "1");
}

uint16_t player_anisotropy(void) {
    const char* text = value_of("THAWMERE_ANISOTROPY");
    if (!text || strcmp(text, "16") == 0)
        return 16;
    if (strcmp(text, "8") == 0)
        return 8;
    if (strcmp(text, "4") == 0)
        return 4;
    fprintf(stderr, "THAWMERE_ANISOTROPY \"%s\" is not 16, 8 or 4; using 16\n", text);
    return 16;
}

bool player_area_scaling(void) {
    return read_choice("THAWMERE_SCALING", "smooth", "area");
}

bool player_fps_counter(void) {
    return read_choice("THAWMERE_FPS", "0", "1");
}

PlayerMenu player_menu(void) {
    const char* text = value_of("THAWMERE_MENU");
    if (!text || strcmp(text, "0") == 0)
        return PLAYER_MENU_OFF;
    if (strcmp(text, "1") == 0)
        return PLAYER_MENU_ON;
    if (strcmp(text, "start") == 0)
        return PLAYER_MENU_START;
    fprintf(stderr, "THAWMERE_MENU \"%s\" is not 0, 1 or start; using 0\n", text);
    return PLAYER_MENU_OFF;
}

uint32_t player_volume(void) {
    const char* text = value_of("THAWMERE_VOLUME");
    if (!text)
        return 100;
    uint32_t volume = 0;
    const char* rest = text;
    if (read_number(&rest, 100, &volume) && !*rest)
        return volume;
    fprintf(stderr, "THAWMERE_VOLUME \"%s\" is not a number from 0 to 100; using 100\n", text);
    return 100;
}

uint64_t player_dispatch_limit(const uint64_t* given, bool stops_at_retrace, bool play_session) {
    if (given)
        return *given;
    return stops_at_retrace || play_session ? UINT64_MAX : PLAYER_DISPATCH_LIMIT_DEFAULT;
}
