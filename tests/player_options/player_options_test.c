// SPDX-License-Identifier: GPL-3.0-or-later
#include "player_options.h"
#include "test_util.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define COUNT(list) (sizeof(list) / sizeof((list)[0]))

/** Sets the environment variable name to value, or removes it for NULL. */
static void set(const char* name, const char* value) {
    if (value)
        setenv(name, value, 1);
    else
        unsetenv(name);
}

/** Returns what a switch option reads for a value of its variable. */
static bool switch_of(bool (*option)(void), const char* name, const char* value) {
    set(name, value);
    return option();
}

/** Checks an option with two words: the default for unset, empty, its own word and anything not listed. */
static void check_switch(bool (*option)(void), const char* name, const char* standard, const char* chosen,
                         const char* what) {
    const char* const off[] = {NULL, "", standard, " ", "2", "-1", "01", "on", "true", "AREA", "Fullscreen", "area "};
    for (size_t i = 0; i < COUNT(off); i++)
        if (!off[i] || strcmp(off[i], chosen) != 0)
            check(!switch_of(option, name, off[i]), what);
    check(switch_of(option, name, chosen), what);
    set(name, NULL);
}

/** Returns whether THAWMERE_MENU with this value (NULL for unset) gives the expected menu. */
static bool menu_is(const char* value, PlayerMenu expected) {
    set("THAWMERE_MENU", value);
    return player_menu() == expected;
}

/** Returns whether THAWMERE_WINDOW set to value gives width x height. */
static bool window_is(const char* value, uint32_t width, uint32_t height) {
    set("THAWMERE_WINDOW", value);
    const PlayerWindowSize size = player_window_size();
    return size.width == width && size.height == height;
}

/** Returns the shadow map size for a value of its variable. */
static uint32_t shadow_size_of(const char* value) {
    set("THAWMERE_SHADOWS", value);
    return player_shadow_size();
}

/** Returns the anisotropy for a value of its variable. */
static int anisotropy_of(const char* value) {
    set("THAWMERE_ANISOTROPY", value);
    return player_anisotropy();
}

/** Returns the volume for a value of its variable. */
static uint32_t volume_of(const char* value) {
    set("THAWMERE_VOLUME", value);
    return player_volume();
}

/** Checks an option with a whole number from min to max: the standard for unset, empty and anything else. */
static void check_range(uint32_t (*option)(void), const char* name, uint32_t min, uint32_t max, uint32_t standard,
                        const char* what) {
    char text[16];
    const uint32_t good[] = {min, min + 1, standard, max - 1, max};
    for (size_t i = 0; i < COUNT(good); i++) {
        snprintf(text, sizeof text, "%u", good[i]);
        set(name, text);
        check(option() == good[i], what);
    }
    snprintf(text, sizeof text, "%u", max + 1);
    const char* const bad[] = {NULL, "", text, "-1", "50%", " 60", "60 ", "bright", "0.5", "99999999999999999999"};
    for (size_t i = 0; i < COUNT(bad); i++) {
        set(name, bad[i]);
        check(option() == standard, what);
    }
    set(name, NULL);
}

/** Returns whether reading an option with its variable set to value writes a line naming the variable to stderr. */
static bool reports(void (*read)(void), const char* name, const char* value) {
    char text[512] = "";
    FILE* file = tmpfile();
    const int saved = dup(STDERR_FILENO);
    if (!file || saved < 0)
        return false;
    set(name, value);
    fflush(stderr);
    dup2(fileno(file), STDERR_FILENO);
    read();
    fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);
    rewind(file);
    const size_t length = fread(text, 1, sizeof(text) - 1, file);
    text[length] = 0;
    fclose(file);
    set(name, NULL);
    return strstr(text, name) != NULL;
}

/** Reads every option once. */
static void read_all(void) {
    (void)player_fullscreen();
    (void)player_window_size();
    (void)player_vsync();
    (void)player_anisotropy();
    (void)player_area_scaling();
    (void)player_edge_smoothing();
    (void)player_multisampling();
    (void)player_texture_pack();
    (void)player_shadow_size();
    (void)player_texture_dumps();
    (void)player_sharpening();
    (void)player_gamma();
    (void)player_film_grain();
    (void)player_field_of_view();
    (void)player_fps_counter();
    (void)player_skip_intro();
    (void)player_menu();
    (void)player_volume();
}

int main(void) {
    static const struct {
        const char* name;
        const char* good;
    } options[] = {
        {"THAWMERE_DISPLAY", "fullscreen"}, {"THAWMERE_WINDOW", "1280x720"}, {"THAWMERE_VSYNC", "1"},
        {"THAWMERE_ANISOTROPY", "8"},       {"THAWMERE_SCALING", "area"},    {"THAWMERE_FPS", "1"},
        {"THAWMERE_SKIP_INTRO", "1"},       {"THAWMERE_MENU", "start"},      {"THAWMERE_VOLUME", "50"},
        {"THAWMERE_ANTIALIASING", "fxaa"},  {"THAWMERE_MSAA", "4x"},         {"THAWMERE_TEXTURES", "on"},
        {"THAWMERE_SHADOWS", "2048"},       {"THAWMERE_TEXTURE_DUMPS", "1"}, {"THAWMERE_SHARPENING", "50"},
        {"THAWMERE_GAMMA", "120"},          {"THAWMERE_FILM_GRAIN", "50"},   {"THAWMERE_FOV", "120"},
    };
    for (size_t i = 0; i < COUNT(options); i++) {
        check(reports(read_all, options[i].name, "bad"), "E1 a value not listed is reported with its variable");
        check(!reports(read_all, options[i].name, options[i].good) && !reports(read_all, options[i].name, "") &&
                  !reports(read_all, options[i].name, NULL),
              "E2 a listed, empty or unset value is not reported");
    }

    check_switch(player_fullscreen, "THAWMERE_DISPLAY", "windowed", "fullscreen", "D1 windowed unless fullscreen");
    check_switch(player_vsync, "THAWMERE_VSYNC", "0", "1", "D2 vsync off unless 1");
    check_switch(player_area_scaling, "THAWMERE_SCALING", "smooth", "area", "D3 smooth scaling unless area");
    check_switch(player_fps_counter, "THAWMERE_FPS", "0", "1", "D4 no counter unless 1");
    check_switch(player_edge_smoothing, "THAWMERE_ANTIALIASING", "off", "fxaa", "D5 no edge smoothing unless fxaa");
    check_switch(player_multisampling, "THAWMERE_MSAA", "off", "4x", "D6 one sample unless 4x");
    check_switch(player_texture_pack, "THAWMERE_TEXTURES", "off", "on", "D7 no texture pack unless on");
    check_switch(player_texture_dumps, "THAWMERE_TEXTURE_DUMPS", "0", "1", "D8 no texture dumps unless 1");

    check_switch(player_skip_intro, "THAWMERE_SKIP_INTRO", "0", "1", "D9 the intro stays unless 1");

    check(menu_is(NULL, PLAYER_MENU_OFF) && menu_is("", PLAYER_MENU_OFF) && menu_is("0", PLAYER_MENU_OFF),
          "M1 no menu");
    check(menu_is("1", PLAYER_MENU_ON) && menu_is("start", PLAYER_MENU_START), "M2 a menu, open from the start or not");
    check(menu_is("2", PLAYER_MENU_OFF) && menu_is("Start", PLAYER_MENU_OFF) && menu_is("start ", PLAYER_MENU_OFF),
          "M3 any other value is no menu");

    check(window_is(NULL, 1920, 1080) && window_is("", 1920, 1080), "W1 1920x1080 by default");
    check(window_is("1280x720", 1280, 720), "W2 a size is taken");
    check(window_is("640x480", 640, 480) && window_is("7680x4320", 7680, 4320), "W3 the smallest and largest size");
    const char* const bad_sizes[] = {
        "639x480",   "640x479",  "7681x4320", "7680x4321", "1280",           "1280x",
        "x720",      "1280X720", "1280x720 ", " 1280x720", "1280x720x",      "-1280x720",
        "1280x-720", "1280*720", "720p",      "wide",      "4294968576x720", "1280x99999999999999999999"};
    for (size_t i = 0; i < COUNT(bad_sizes); i++)
        check(window_is(bad_sizes[i], 1920, 1080), "W4 any other size is the default");

    check(shadow_size_of(NULL) == 0 && shadow_size_of("") == 0 && shadow_size_of("auto") == 0, "SH1 auto by default");
    check(shadow_size_of("512") == 512 && shadow_size_of("1024") == 1024 && shadow_size_of("2048") == 2048 &&
              shadow_size_of("4096") == 4096,
          "SH2 the listed sizes");
    const char* const bad_shadows[] = {"0", "256", "1000", "8192", "2048x", "Auto", "-512", " 512", "4294967808"};
    for (size_t i = 0; i < COUNT(bad_shadows); i++)
        check(shadow_size_of(bad_shadows[i]) == 0, "SH3 any other value is auto");
    check(anisotropy_of(NULL) == 16 && anisotropy_of("") == 16 && anisotropy_of("16") == 16, "A1 16 by default");
    check(anisotropy_of("8") == 8 && anisotropy_of("4") == 4, "A2 8 and 4");
    const char* const bad_anisotropy[] = {"0", "1", "2", "3", "32", "16x", "x", "-4", " 8"};
    for (size_t i = 0; i < COUNT(bad_anisotropy); i++)
        check(anisotropy_of(bad_anisotropy[i]) == 16, "A3 any other number is 16");

    check_range(player_sharpening, "THAWMERE_SHARPENING", 0, 100, 0, "R1 sharpening from 0 to 100, else 0");
    check_range(player_gamma, "THAWMERE_GAMMA", PLAYER_GAMMA_MIN, PLAYER_GAMMA_MAX, 100, "R2 gamma, else 100");
    check_range(player_film_grain, "THAWMERE_FILM_GRAIN", 0, 100, 100, "R4 film grain from 0 to 100, else 100");
    check_range(player_field_of_view, "THAWMERE_FOV", PLAYER_FIELD_OF_VIEW_MIN, PLAYER_FIELD_OF_VIEW_MAX, 100,
                "R5 field of view, else 100");
    set("THAWMERE_FOV", "79");
    check(player_field_of_view() == 100, "R6 a field of view below the lowest is 100");
    set("THAWMERE_FOV", NULL);
    set("THAWMERE_GAMMA", "49");
    check(player_gamma() == 100, "R3 a gamma below the lowest is 100");
    set("THAWMERE_GAMMA", NULL);

    check(volume_of(NULL) == 100 && volume_of("") == 100, "V1 100 by default");
    check(volume_of("0") == 0 && volume_of("35") == 35 && volume_of("100") == 100, "V2 0 to 100");
    const char* const bad_volumes[] = {"101", "-1", "50%", " 50", "loud", "0.5", "99999999999999999999"};
    for (size_t i = 0; i < COUNT(bad_volumes); i++)
        check(volume_of(bad_volumes[i]) == 100, "V3 any other volume is 100");

    const uint64_t given = 5;
    check(player_dispatch_limit(NULL, false, false) == PLAYER_DISPATCH_LIMIT_DEFAULT, "L1 a test run has the default");
    check(player_dispatch_limit(NULL, false, true) == UINT64_MAX, "L2 a play session has no limit");
    check(player_dispatch_limit(NULL, true, false) == UINT64_MAX, "L3 a run to a retrace has no limit");
    check(player_dispatch_limit(&given, false, false) == 5 && player_dispatch_limit(&given, true, false) == 5,
          "L4 a given limit is kept");
    return test_finish("player options: all checks passed");
}
