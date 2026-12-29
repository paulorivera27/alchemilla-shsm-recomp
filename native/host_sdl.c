// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_sdl.h"

#include "picture.h"
#include "timers.h"
#include "wpad.h"

#include <SDL3/SDL.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define PATH_SIZE 4096u
#define RUMBLE_STRENGTH 0x8000u
#define RUMBLE_MS 400u
#define RUMBLE_REFRESH_FRAMES 15u
#define PAD_LABEL_SIZE 160u
#define AXIS_LET_GO 0.25f

static bool g_started;
static bool g_rumbling[HOST_PADS];
static unsigned g_rumble_age[HOST_PADS];
static char g_pad_label[HOST_PADS][PAD_LABEL_SIZE];
static bool g_cursor_hidden;
static bool g_log_input;

static bool g_mouse_pending;
static bool g_mouse_on;
static uint64_t g_mouse_retrace;
static float g_mouse_at[2];

static bool g_away;
static float g_axis_at[HOST_PADS][HOST_PAD_AXIS_COUNT];
static bool g_blocked[HOST_PADS][HOST_PAD_AXIS_COUNT];
static bool g_pointer_inside;
static SDL_WindowID g_pointer_window;
static float g_pointer_at[2];

static SDL_WindowID g_tilt_window;
static float g_tilt_from[2];
static float g_tilt_at[2];
static Uint64 g_tilt_end;

/** Makes the folder at path with mode 0700 when it is missing; false when it cannot be made. */
static bool make_folder(const char* path) {
    return mkdir(path, 0700) == 0 || errno == EEXIST;
}

bool host_sdl_bindings_path(char* out, size_t size) {
    const char* given = getenv("ALCHEMILLA_INPUT");
    if (given && *given) {
        snprintf(out, size, "%s", given);
        return strlen(given) < size;
    }
    if (given)
        fprintf(stderr, "ALCHEMILLA_INPUT is set but empty; the default bindings path is used\n");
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
    snprintf(folder + n, sizeof(folder) - n, "/Alchemilla");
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
    memset(g_axis_at[slot], 0, sizeof(g_axis_at[slot]));
    memset(g_blocked[slot], 0, sizeof(g_blocked[slot]));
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

/** Reads ALCHEMILLA_INPUT_LOG: 1 is on, unset or 0 off; any other value is reported and off. */
static bool read_log_switch(void) {
    const char* text = getenv("ALCHEMILLA_INPUT_LOG");
    if (text && strcmp(text, "0") != 0 && strcmp(text, "1") != 0)
        fprintf(stderr, "ALCHEMILLA_INPUT_LOG=%s is not 0 or 1; off\n", text);
    return text && strcmp(text, "1") == 0;
}

/** Reads the bindings file into config, writing the defaults when there is none, and tells stderr about it. */
static void read_bindings(HostConfig* config) {
    char path[PATH_SIZE];
    if (host_sdl_bindings_path(path, sizeof(path))) {
        fprintf(stderr, "[input] bindings file %s\n", path);
        const uint32_t problems = host_config_load(config, path, stderr);
        fprintf(stderr, "[input] bindings read, %u problem%s\n", problems, problems == 1u ? "" : "s");
    } else {
        host_config_defaults(config);
        fprintf(stderr, "[input] no bindings file; default bindings\n");
    }
}

void host_sdl_start(void) {
    HostInput* input = wpad_host_input();
    HostConfig config;
    read_bindings(&config);
    g_log_input = read_log_switch();
    g_mouse_pending = false;
    input->config = config;
    memset(g_rumbling, 0, sizeof(g_rumbling));
    memset(g_rumble_age, 0, sizeof(g_rumble_age));
    memset(g_axis_at, 0, sizeof(g_axis_at));
    memset(g_blocked, 0, sizeof(g_blocked));
    g_away = false;
    g_pointer_inside = false;
    g_tilt_window = 0;
    g_tilt_end = 0;
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    for (int i = 0; ids && i < count; i++)
        take_pad(input, ids[i]);
    SDL_free(ids);
    host_input_set_live(input, true);
    g_started = true;
}

void host_sdl_reload(void) {
    if (!g_started)
        return;
    HostConfig config;
    read_bindings(&config);
    host_input_set_config(wpad_host_input(), &config);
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
 * Gives the game picture inside a window: the largest rectangle of the picture's aspect ratio centred in it (as the
 * picture is drawn). Returns false when there is no such window or it has no size.
 */
static bool picture_rect(SDL_WindowID window_id, SDL_FRect* rect) {
    SDL_Window* window = SDL_GetWindowFromID(window_id);
    int w = 0, h = 0;
    if (!window || !SDL_GetWindowSize(window, &w, &h) || w <= 0 || h <= 0)
        return false;
    const PictureAspect shape = picture_aspect();
    const float aspect = (float)shape.width / (float)shape.height;
    rect->w = (float)w;
    rect->h = (float)h;
    if (rect->w / rect->h > aspect)
        rect->w = rect->h * aspect;
    else
        rect->h = rect->w / aspect;
    rect->x = ((float)w - rect->w) / 2.0f;
    rect->y = ((float)h - rect->h) / 2.0f;
    return true;
}

/** The mouse is at (x, y) of a window. */
static void mouse_moved(HostInput* input, SDL_WindowID window_id, float x, float y) {
    SDL_FRect p;
    if (!picture_rect(window_id, &p))
        return;
    host_input_mouse_move(input, x, y, p.x, p.y, p.w, p.h);
    keep_mouse(input->mouse_on, (x - p.x) / p.w * 2.0f - 1.0f, (y - p.y) / p.h * 2.0f - 1.0f);
}

/** The mouse moved by (dx, dy) in the units of a window. */
static void mouse_way(HostInput* input, SDL_WindowID window_id, float dx, float dy) {
    SDL_FRect p;
    if (picture_rect(window_id, &p))
        host_input_mouse_way(input, dx, dy, p.h);
}

/**
 * Lets go of a mouse taken for the mouse tilt and puts the cursor back to the place of the window where it was taken.
 */
static void end_tilt(HostInput* input) {
    if (!g_tilt_window)
        return;
    SDL_Window* window = SDL_GetWindowFromID(g_tilt_window);
    int w = 0, h = 0;
    g_pointer_inside = window && SDL_GetWindowSize(window, &w, &h);
    g_pointer_window = g_tilt_window;
    g_pointer_at[0] = g_tilt_from[0] * (float)w;
    g_pointer_at[1] = g_tilt_from[1] * (float)h;
    g_tilt_window = 0;
    g_tilt_end = SDL_GetTicksNS();
    host_input_mouse_move(input, -1.0f, -1.0f, 0, 0, 0, 0);
    if (!g_pointer_inside)
        return;
    SDL_SetWindowRelativeMouseMode(window, false);
    SDL_WarpMouseInWindow(window, g_pointer_at[0], g_pointer_at[1]);
    if (!g_away)
        mouse_moved(input, g_pointer_window, g_pointer_at[0], g_pointer_at[1]);
}

/** Takes the mouse, free of the borders of the screen, while the mouse tilt is held. */
static void update_tilt(HostInput* input) {
    if (!host_input_tilting(input)) {
        end_tilt(input);
        return;
    }
    SDL_Window* window = g_tilt_window || !g_pointer_inside ? NULL : SDL_GetWindowFromID(g_pointer_window);
    int w = 0, h = 0;
    if (!window || !SDL_GetWindowSize(window, &w, &h) || w <= 0 || h <= 0 ||
        !SDL_SetWindowRelativeMouseMode(window, true))
        return;
    g_tilt_window = g_pointer_window;
    memcpy(g_tilt_at, g_pointer_at, sizeof(g_tilt_at));
    g_tilt_from[0] = g_tilt_at[0] / (float)w;
    g_tilt_from[1] = g_tilt_at[1] / (float)h;
}

/** Gives the game a mouse movement; while the mouse is taken its place goes on past the borders of the window. */
static void mouse_motion(HostInput* input, const SDL_MouseMotionEvent* motion) {
    if (g_tilt_window) {
        g_tilt_at[0] += motion->xrel;
        g_tilt_at[1] += motion->yrel;
        mouse_moved(input, motion->windowID, g_tilt_at[0], g_tilt_at[1]);
    } else {
        mouse_moved(input, motion->windowID, motion->x, motion->y);
    }
    mouse_way(input, motion->windowID, motion->xrel, motion->yrel);
}

/** Returns whether the event is a mouse movement made while the mouse was taken, which came after it was let go. */
static bool is_late_motion(const SDL_Event* event) {
    return event->type == SDL_EVENT_MOUSE_MOTION && !g_tilt_window && event->motion.timestamp < g_tilt_end;
}

/** Returns a gamepad axis value as -1..1 (sticks) or 0..1 (triggers). */
static float axis_value(Sint16 value) {
    const float v = (float)value / 32767.0f;
    return v < -1.0f ? -1.0f : v;
}

/** Returns the axis that belongs to the same stick; a trigger has none and gives itself. */
static HostPadAxis stick_partner(HostPadAxis axis) {
    switch (axis) {
    case HOST_PAD_LEFTX:
        return HOST_PAD_LEFTY;
    case HOST_PAD_LEFTY:
        return HOST_PAD_LEFTX;
    case HOST_PAD_RIGHTX:
        return HOST_PAD_RIGHTY;
    case HOST_PAD_RIGHTY:
        return HOST_PAD_RIGHTX;
    default:
        return axis;
    }
}

/** Returns whether the stick or trigger an axis belongs to is let go. */
static bool let_go(int32_t slot, HostPadAxis axis) {
    return fabsf(g_axis_at[slot][axis]) < AXIS_LET_GO && fabsf(g_axis_at[slot][stick_partner(axis)]) < AXIS_LET_GO;
}

/**
 * Keeps the value of an axis event and returns whether the game may have it: not while the input is away, nor from then
 * until the stick or trigger was let go once.
 */
static bool axis_allowed(const HostInput* input, const SDL_GamepadAxisEvent* event) {
    const int32_t slot = host_input_pad_slot(input, (uint32_t)event->which);
    const HostPadAxis axis = pad_axis(event->axis);
    if (slot < 0 || axis >= HOST_PAD_AXIS_COUNT)
        return false;
    g_axis_at[slot][axis] = axis_value(event->value);
    if (g_away || let_go(slot, axis))
        g_blocked[slot][axis] = g_blocked[slot][stick_partner(axis)] = !let_go(slot, axis);
    return !g_away && !g_blocked[slot][axis];
}

/** Returns whether the game holds the key called name. */
static bool key_held(const HostInput* input, const char* name) {
    for (uint32_t i = 0; i < input->key_count; i++)
        if (strcmp(input->keys_down[i], name) == 0)
            return true;
    return false;
}

/** Returns whether the event is one the game gets while its input is away: a gamepad that comes or goes. */
static bool passes_while_away(const SDL_Event* event) {
    return event->type == SDL_EVENT_GAMEPAD_ADDED || event->type == SDL_EVENT_GAMEPAD_REMOVED;
}

/** Keeps where the mouse is, for the pointer's return after the input was away. */
static void keep_pointer(const SDL_Event* event) {
    if (event->type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
        g_pointer_inside = false;
    } else if (event->type == SDL_EVENT_MOUSE_MOTION) {
        g_pointer_inside = true;
        g_pointer_window = event->motion.windowID;
        g_pointer_at[0] = event->motion.x;
        g_pointer_at[1] = event->motion.y;
    }
}

void host_sdl_event(const SDL_Event* event) {
    HostInput* input = wpad_host_input();
    if (is_late_motion(event))
        return;
    keep_pointer(event);
    if (event->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && !axis_allowed(input, &event->gaxis))
        return;
    if (g_away && !passes_while_away(event))
        return;
    switch (event->type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (!event->key.repeat) {
            const char* name = SDL_GetScancodeName(event->key.scancode);
            const bool down = event->type == SDL_EVENT_KEY_DOWN;
            const bool changes = down || key_held(input, name);
            host_input_key(input, name, down);
            if (changes)
                log_press("key", name, down);
            update_tilt(input);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        const HostMouseButton button = mouse_button(event->button.button);
        const bool down = event->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        const bool changes = button < HOST_MOUSE_BUTTON_COUNT && (down || (input->mouse_buttons & 1u << button) != 0);
        host_input_mouse_button(input, button, down);
        if (changes)
            log_press("button", host_mouse_button_name(button), down);
        update_tilt(input);
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        mouse_motion(input, &event->motion);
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
    if (!g_started || g_away)
        return;
    log_mouse();
    HostInput* input = wpad_host_input();
    update_tilt(input);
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

/** Stops every rumble and shows the cursor. */
static void rest_devices(const HostInput* input) {
    for (uint32_t slot = 0; slot < HOST_PADS; slot++) {
        SDL_Gamepad* pad = g_rumbling[slot] ? SDL_GetGamepadFromID((SDL_JoystickID)input->pads[slot].id) : NULL;
        if (pad)
            SDL_RumbleGamepad(pad, 0, 0, 0);
        g_rumbling[slot] = false;
    }
    if (g_cursor_hidden)
        g_cursor_hidden = !SDL_ShowCursor();
}

/** Lets go of everything the game holds; the axes that are not at rest are blocked until they are. */
static void release_all(HostInput* input) {
    for (uint32_t left = input->key_count; left > 0; left--) {
        char name[HOST_NAME_MAX];
        memcpy(name, input->keys_down[left - 1u], sizeof(name));
        host_input_key(input, name, false);
        log_press("key", name, false);
    }
    for (int button = 0; button < HOST_MOUSE_BUTTON_COUNT; button++) {
        if (!(input->mouse_buttons & 1u << button))
            continue;
        host_input_mouse_button(input, (HostMouseButton)button, false);
        log_press("button", host_mouse_button_name((HostMouseButton)button), false);
    }
    for (uint32_t slot = 0; slot < HOST_PADS; slot++) {
        const HostPad pad = input->pads[slot];
        if (!pad.connected)
            continue;
        for (int button = 0; button < HOST_PAD_BUTTON_COUNT; button++)
            if (pad.buttons & 1u << button)
                host_input_pad_button(input, pad.id, (HostPadButton)button, false);
        for (int axis = 0; axis < HOST_PAD_AXIS_COUNT; axis++) {
            g_blocked[slot][axis] = !let_go((int32_t)slot, (HostPadAxis)axis);
            host_input_pad_axis(input, pad.id, (HostPadAxis)axis, 0.0f);
        }
    }
    const bool pointed = input->mouse_on;
    host_input_mouse_move(input, -1.0f, -1.0f, 0, 0, 0, 0);
    if (pointed)
        keep_mouse(false, 0, 0);
}

void host_sdl_set_away(bool away) {
    if (!g_started || away == g_away)
        return;
    HostInput* input = wpad_host_input();
    g_away = away;
    if (away) {
        release_all(input);
        end_tilt(input);
        rest_devices(input);
    } else if (g_pointer_inside) {
        mouse_moved(input, g_pointer_window, g_pointer_at[0], g_pointer_at[1]);
    }
}

void host_sdl_stop(void) {
    if (!g_started)
        return;
    log_mouse();
    end_tilt(wpad_host_input());
    rest_devices(wpad_host_input());
    host_input_set_live(wpad_host_input(), false);
    g_away = false;
    g_started = false;
}
