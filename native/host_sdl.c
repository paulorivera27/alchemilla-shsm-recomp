// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_sdl.h"

#include "picture.h"
#include "timers.h"
#include "wpad.h"

#include <SDL3/SDL.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define PATH_SIZE 4096u
#define RUMBLE_STRENGTH 0x8000u
#define RUMBLE_MS 400u
#define RUMBLE_REFRESH_FRAMES 15u
#define PAD_LABEL_SIZE 160u

static bool g_started;
static bool g_rumbling[HOST_PADS];
static unsigned g_rumble_age[HOST_PADS];
static char g_pad_label[HOST_PADS][PAD_LABEL_SIZE];
static bool g_cursor_hidden;
static bool g_log_input;

/** The mouse button names of the bindings file, in HostMouseButton order. */
static const char* const g_button_names[HOST_MOUSE_BUTTON_COUNT] = {"left", "right", "middle", "x1", "x2"};

static bool g_mouse_pending;
static bool g_mouse_on;
static uint64_t g_mouse_retrace;
static float g_mouse_at[2];

/** Makes the folder at path with mode 0700 when it is missing; false when it cannot be made. */
static bool make_folder(const char* path) {
    return mkdir(path, 0700) == 0 || errno == EEXIST;
}

bool host_sdl_bindings_path(char* out, size_t size) {
    const char* given = getenv("THAWMERE_INPUT");
    if (given && *given) {
        snprintf(out, size, "%s", given);
        return strlen(given) < size;
    }
    if (given)
        fprintf(stderr, "THAWMERE_INPUT is set but empty; the default bindings path is used\n");
    char folder[PATH_SIZE];
    const char* xdg = getenv("XDG_CONFIG_HOME");
    const char* home = getenv("HOME");
    if (xdg && xdg[0] == '/') {
        snprintf(folder, sizeof(folder), "%s", xdg);
    } else if (home && home[0] == '/') {
        snprintf(folder, sizeof(folder), "%s/.config", home);
    } else {
        fprintf(stderr, "[input] neither XDG_CONFIG_HOME nor HOME is an absolute path; default bindings\n");
        return false;
    }
    if (!make_folder(folder))
        return false;
    const size_t n = strlen(folder);
    snprintf(folder + n, sizeof(folder) - n, "/Thawmere");
    if (!make_folder(folder))
        return false;
    snprintf(out, size, "%s/input.ini", folder);
    return strlen(folder) + 10u < size;
}

/**
 * Takes the gamepad with id into the lowest free slot when the window library has it open (SDL_GetGamepadFromID), and
 * writes what was done to stderr; a gamepad already in a slot changes nothing.
 */
static void take_pad(HostInput* input, SDL_JoystickID id) {
    if (host_input_pad_slot(input, (uint32_t)id) >= 0)
        return;
    SDL_Gamepad* pad = SDL_GetGamepadFromID(id);
    if (!pad) {
        fprintf(stderr, "[input] gamepad added: instance %u is not open; not used\n", (unsigned)id);
        return;
    }
    const char* name = SDL_GetGamepadName(pad);
    const char* type = SDL_GetGamepadStringForType(SDL_GetGamepadType(pad));
    char label[PAD_LABEL_SIZE];
    snprintf(label, sizeof(label), "instance %u, name '%s', type %s", (unsigned)id, name ? name : "unknown",
             type ? type : "unknown");
    const int32_t slot = host_input_pad_added(input, (uint32_t)id);
    if (slot < 0) {
        fprintf(stderr, "[input] gamepad added: no free slot, %s; not used\n", label);
        return;
    }
    memcpy(g_pad_label[slot], label, sizeof(label));
    g_rumbling[slot] = false;
    g_rumble_age[slot] = 0;
    fprintf(stderr, "[input] gamepad added: slot %d, %s\n", slot + 1, label);
}

/** Releases the slot of the gamepad with id and writes the removal to stderr. */
static void drop_pad(HostInput* input, SDL_JoystickID id) {
    const int32_t slot = host_input_pad_slot(input, (uint32_t)id);
    if (slot < 0) {
        fprintf(stderr, "[input] gamepad removed: instance %u, in no slot\n", (unsigned)id);
        return;
    }
    fprintf(stderr, "[input] gamepad removed: slot %d, %s\n", slot + 1, g_pad_label[slot]);
    host_input_pad_removed(input, (uint32_t)id);
    g_rumbling[slot] = false;
}

/** Hides the system cursor while the game is given the mouse's pointer over the picture, else shows it. */
static void update_cursor(const HostInput* input) {
    const bool hide = input->mouse_on && wpad_mouse_pointer_shown();
    if (hide && !g_cursor_hidden)
        g_cursor_hidden = SDL_HideCursor();
    else if (!hide && g_cursor_hidden)
        g_cursor_hidden = !SDL_ShowCursor();
}

/** Reads THAWMERE_INPUT_LOG: 1 is on, unset or 0 off; any other value is reported and off. */
static bool read_log_switch(void) {
    const char* text = getenv("THAWMERE_INPUT_LOG");
    if (text && strcmp(text, "0") != 0 && strcmp(text, "1") != 0)
        fprintf(stderr, "THAWMERE_INPUT_LOG=%s is not 0 or 1; off\n", text);
    return text && strcmp(text, "1") == 0;
}

void host_sdl_start(void) {
    HostInput* input = wpad_host_input();
    char path[PATH_SIZE];
    HostConfig config;
    if (host_sdl_bindings_path(path, sizeof(path))) {
        fprintf(stderr, "[input] bindings file %s\n", path);
        const uint32_t problems = host_config_load(&config, path, stderr);
        fprintf(stderr, "[input] bindings read, %u problem%s\n", problems, problems == 1u ? "" : "s");
    } else {
        host_config_defaults(&config);
        fprintf(stderr, "[input] no bindings file; default bindings\n");
    }
    g_log_input = read_log_switch();
    g_mouse_pending = false;
    input->config = config;
    memset(g_rumbling, 0, sizeof(g_rumbling));
    memset(g_rumble_age, 0, sizeof(g_rumble_age));
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    for (int i = 0; ids && i < count; i++)
        take_pad(input, ids[i]);
    SDL_free(ids);
    host_input_set_live(input, true);
    g_started = true;
}

/** Maps an SDL gamepad button to the host layer's, or returns HOST_PAD_BUTTON_COUNT. */
static HostPadButton pad_button(Uint8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH:
        return HOST_PAD_SOUTH;
    case SDL_GAMEPAD_BUTTON_EAST:
        return HOST_PAD_EAST;
    case SDL_GAMEPAD_BUTTON_WEST:
        return HOST_PAD_WEST;
    case SDL_GAMEPAD_BUTTON_NORTH:
        return HOST_PAD_NORTH;
    case SDL_GAMEPAD_BUTTON_BACK:
        return HOST_PAD_BACK;
    case SDL_GAMEPAD_BUTTON_GUIDE:
        return HOST_PAD_GUIDE;
    case SDL_GAMEPAD_BUTTON_START:
        return HOST_PAD_START;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK:
        return HOST_PAD_LSTICK;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK:
        return HOST_PAD_RSTICK;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
        return HOST_PAD_LSHOULDER;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
        return HOST_PAD_RSHOULDER;
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
        return HOST_PAD_DPUP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
        return HOST_PAD_DPDOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
        return HOST_PAD_DPLEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
        return HOST_PAD_DPRIGHT;
    default:
        return HOST_PAD_BUTTON_COUNT;
    }
}

/** Maps an SDL gamepad axis to the host layer's, or returns HOST_PAD_AXIS_COUNT. */
static HostPadAxis pad_axis(Uint8 axis) {
    switch (axis) {
    case SDL_GAMEPAD_AXIS_LEFTX:
        return HOST_PAD_LEFTX;
    case SDL_GAMEPAD_AXIS_LEFTY:
        return HOST_PAD_LEFTY;
    case SDL_GAMEPAD_AXIS_RIGHTX:
        return HOST_PAD_RIGHTX;
    case SDL_GAMEPAD_AXIS_RIGHTY:
        return HOST_PAD_RIGHTY;
    case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
        return HOST_PAD_LTRIGGER;
    case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
        return HOST_PAD_RTRIGGER;
    default:
        return HOST_PAD_AXIS_COUNT;
    }
}

/** Maps an SDL mouse button to the host layer's, or returns HOST_MOUSE_BUTTON_COUNT. */
static HostMouseButton mouse_button(Uint8 button) {
    switch (button) {
    case SDL_BUTTON_LEFT:
        return HOST_MOUSE_LEFT;
    case SDL_BUTTON_RIGHT:
        return HOST_MOUSE_RIGHT;
    case SDL_BUTTON_MIDDLE:
        return HOST_MOUSE_MIDDLE;
    case SDL_BUTTON_X1:
        return HOST_MOUSE_X1;
    case SDL_BUTTON_X2:
        return HOST_MOUSE_X2;
    default:
        return HOST_MOUSE_BUTTON_COUNT;
    }
}

/** Writes the mouse position kept for the input log, if any, to stderr. */
static void log_mouse(void) {
    if (!g_mouse_pending)
        return;
    g_mouse_pending = false;
    if (g_mouse_on)
        fprintf(stderr, "[input] r%" PRIu64 " mouse %.3f/%.3f\n", g_mouse_retrace, g_mouse_at[0], g_mouse_at[1]);
    else
        fprintf(stderr, "[input] r%" PRIu64 " mouse off\n", g_mouse_retrace);
}

/** With the input log on, keeps whether the mouse is in the picture and where; the last one of each retrace is written.
 */
static void keep_mouse(bool on, float x, float y) {
    if (!g_log_input)
        return;
    const uint64_t retrace = timers_retraces();
    if (retrace != g_mouse_retrace)
        log_mouse();
    g_mouse_pending = true;
    g_mouse_retrace = retrace;
    g_mouse_on = on;
    g_mouse_at[0] = x;
    g_mouse_at[1] = y;
}

/** With the input log on, writes the press or release of a named key or mouse button, after the kept mouse position. */
static void log_press(const char* device, const char* name, bool down) {
    if (!g_log_input || !*name)
        return;
    log_mouse();
    fprintf(stderr, "[input] r%" PRIu64 " %s %s %s\n", timers_retraces(), device, down ? "down" : "up", name);
}

/**
 * The mouse moved inside window: the game picture is the largest rectangle of the picture's aspect ratio centred in
 * the window (as the picture is drawn).
 */
static void mouse_moved(HostInput* input, SDL_WindowID window_id, float x, float y) {
    SDL_Window* window = SDL_GetWindowFromID(window_id);
    int w = 0, h = 0;
    if (!window || !SDL_GetWindowSize(window, &w, &h) || w <= 0 || h <= 0)
        return;
    const PictureAspect shape = picture_aspect();
    const float aspect = (float)shape.width / (float)shape.height;
    float pw = (float)w, ph = (float)h;
    if (pw / ph > aspect)
        pw = ph * aspect;
    else
        ph = pw / aspect;
    const float left = ((float)w - pw) / 2.0f;
    const float top = ((float)h - ph) / 2.0f;
    host_input_mouse_move(input, x, y, left, top, pw, ph);
    keep_mouse(input->mouse_on, (x - left) / pw * 2.0f - 1.0f, (y - top) / ph * 2.0f - 1.0f);
}

/** Returns a gamepad axis value as -1..1 (sticks) or 0..1 (triggers). */
static float axis_value(Sint16 value) {
    const float v = (float)value / 32767.0f;
    return v < -1.0f ? -1.0f : v;
}

void host_sdl_event(const SDL_Event* event) {
    HostInput* input = wpad_host_input();
    switch (event->type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (!event->key.repeat) {
            const char* name = SDL_GetScancodeName(event->key.scancode);
            host_input_key(input, name, event->type == SDL_EVENT_KEY_DOWN);
            log_press("key", name, event->type == SDL_EVENT_KEY_DOWN);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        const HostMouseButton button = mouse_button(event->button.button);
        const bool down = event->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        host_input_mouse_button(input, button, down);
        if (button < HOST_MOUSE_BUTTON_COUNT)
            log_press("button", g_button_names[button], down);
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        mouse_moved(input, event->motion.windowID, event->motion.x, event->motion.y);
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        host_input_mouse_move(input, -1.0f, -1.0f, 0, 0, 0, 0);
        keep_mouse(input->mouse_on, 0, 0);
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        take_pad(input, event->gdevice.which);
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        drop_pad(input, event->gdevice.which);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        host_input_pad_button(input, (uint32_t)event->gbutton.which, pad_button(event->gbutton.button),
                              event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        host_input_pad_axis(input, (uint32_t)event->gaxis.which, pad_axis(event->gaxis.axis),
                            axis_value(event->gaxis.value));
        break;
    default:
        break;
    }
}

void host_sdl_frame(void) {
    if (!g_started)
        return;
    log_mouse();
    const HostInput* input = wpad_host_input();
    update_cursor(input);
    for (uint32_t slot = 0; slot < HOST_PADS; slot++) {
        const bool want = host_input_pad_rumble(input, slot);
        if (!want && !g_rumbling[slot])
            continue;
        if (want && g_rumbling[slot] && ++g_rumble_age[slot] < RUMBLE_REFRESH_FRAMES)
            continue;
        SDL_Gamepad* pad = SDL_GetGamepadFromID((SDL_JoystickID)input->pads[slot].id);
        if (pad)
            SDL_RumbleGamepad(pad, want ? RUMBLE_STRENGTH : 0, want ? RUMBLE_STRENGTH : 0, want ? RUMBLE_MS : 0);
        g_rumbling[slot] = want;
        g_rumble_age[slot] = 0;
    }
}

void host_sdl_stop(void) {
    if (!g_started)
        return;
    log_mouse();
    const HostInput* input = wpad_host_input();
    for (uint32_t slot = 0; slot < HOST_PADS; slot++) {
        SDL_Gamepad* pad = g_rumbling[slot] ? SDL_GetGamepadFromID((SDL_JoystickID)input->pads[slot].id) : NULL;
        if (pad)
            SDL_RumbleGamepad(pad, 0, 0, 0);
        g_rumbling[slot] = false;
    }
    if (g_cursor_hidden)
        g_cursor_hidden = !SDL_ShowCursor();
    host_input_set_live(wpad_host_input(), false);
    g_started = false;
}
