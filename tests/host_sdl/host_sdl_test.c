// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_sdl.h"
#include "picture.h"
#include "test_util.h"
#include "timers.h"
#include "wpad.h"

#include <SDL3/SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define IDS_MAX 16u
#define WINDOW_W 640
#define WINDOW_H 480

static HostInput g_input;
static SDL_JoystickID g_listed[IDS_MAX];
static int g_listed_count;
static bool g_open[IDS_MAX];
static char g_handles[IDS_MAX];
static bool g_pointer_shown;
static bool g_cursor_visible = true;
static uint32_t g_rumbles[IDS_MAX];
static uint16_t g_strength[IDS_MAX];
static char g_window;
static bool g_relative;
static bool g_relative_fails;
static float g_warped[2];
static bool g_window_gone;
static int g_window_scale = 1;
static Uint64 g_now;
static u64 g_retraces;
static PictureAspect g_shape = {4, 3};

/** Returns an event with every byte 0. */
static SDL_Event no_event(void) {
    SDL_Event event;
    memset(&event, 0, sizeof(event));
    return event;
}

/** The fakes below stand in for the SDL entry points and runner queries host_sdl uses: no window, no device. */
SDL_JoystickID* SDL_GetGamepads(int* count) {
    SDL_JoystickID* ids = malloc(sizeof(g_listed));
    memcpy(ids, g_listed, sizeof(g_listed));
    *count = g_listed_count;
    return ids;
}

/** The retrace the input log writes. */
u64 timers_retraces(void) {
    return g_retraces;
}

/** Releases what SDL_GetGamepads returned. */
void SDL_free(void* mem) {
    free(mem);
}

/** A gamepad is there only when its id is marked open. */
SDL_Gamepad* SDL_GetGamepadFromID(SDL_JoystickID id) {
    return id < IDS_MAX && g_open[id] ? (SDL_Gamepad*)&g_handles[id] : NULL;
}

/** Every fake gamepad has one name. */
const char* SDL_GetGamepadName(SDL_Gamepad* gamepad) {
    (void)gamepad;
    return "Test Pad";
}

/** Every fake gamepad is a standard one. */
SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad* gamepad) {
    (void)gamepad;
    return SDL_GAMEPAD_TYPE_STANDARD;
}

/** Names the one fake type. */
const char* SDL_GetGamepadStringForType(SDL_GamepadType type) {
    return type == SDL_GAMEPAD_TYPE_STANDARD ? "standard" : "other";
}

/** Records each rumble request. */
bool SDL_RumbleGamepad(SDL_Gamepad* gamepad, Uint16 low, Uint16 high, Uint32 duration_ms) {
    (void)high;
    (void)duration_ms;
    const size_t id = (size_t)((char*)gamepad - g_handles);
    g_rumbles[id]++;
    g_strength[id] = low;
    return true;
}

/** Hides the fake cursor. */
bool SDL_HideCursor(void) {
    g_cursor_visible = false;
    return true;
}

/** Shows the fake cursor. */
bool SDL_ShowCursor(void) {
    g_cursor_visible = true;
    return true;
}

/** Takes or lets go of the fake mouse, unless the test makes it fail. */
bool SDL_SetWindowRelativeMouseMode(SDL_Window* window, bool enabled) {
    (void)window;
    if (enabled && g_relative_fails)
        return false;
    g_relative = enabled;
    return true;
}

/** The fake time, as the test sets it. */
Uint64 SDL_GetTicksNS(void) {
    return g_now;
}

/** Records where the cursor is put. */
void SDL_WarpMouseInWindow(SDL_Window* window, float x, float y) {
    (void)window;
    g_warped[0] = x;
    g_warped[1] = y;
}

/** Two fake keys. */
const char* SDL_GetScancodeName(SDL_Scancode scancode) {
    if (scancode == SDL_SCANCODE_LCTRL)
        return "Left Ctrl";
    return scancode == SDL_SCANCODE_SPACE ? "Space" : "";
}

/** The one fake window. */
SDL_Window* SDL_GetWindowFromID(SDL_WindowID id) {
    (void)id;
    return g_window_gone ? NULL : (SDL_Window*)&g_window;
}

/** The fake window's size. */
bool SDL_GetWindowSize(SDL_Window* window, int* w, int* h) {
    (void)window;
    *w = WINDOW_W * g_window_scale;
    *h = WINDOW_H * g_window_scale;
    return true;
}

/** The picture's shape, as the test sets it. */
PictureAspect picture_aspect(void) {
    return g_shape;
}

/** The layer under test. */
HostInput* wpad_host_input(void) {
    return &g_input;
}

/** Whether the game is given the mouse's pointer, as the test sets it. */
bool wpad_mouse_pointer_shown(void) {
    return g_pointer_shown;
}

/** Sends stderr to a temporary file until capture_end; returns what capture_end needs. */
static int capture_begin(void) {
    fflush(stderr);
    const int saved = dup(2);
    FILE* file = tmpfile();
    if (saved < 0 || !file || dup2(fileno(file), 2) < 0)
        exit(2);
    fclose(file);
    return saved;
}

/** Restores stderr and gives the captured text. */
static void capture_end(int saved, char* text, size_t size) {
    fflush(stderr);
    const off_t end = lseek(2, 0, SEEK_END);
    lseek(2, 0, SEEK_SET);
    const ssize_t n = end > 0 ? read(2, text, (size_t)end < size ? (size_t)end : size - 1u) : 0;
    text[n > 0 ? n : 0] = 0;
    dup2(saved, 2);
    close(saved);
}

/** Feeds a gamepad added or removed event. */
static void device_event(Uint32 type, SDL_JoystickID id) {
    SDL_Event e = no_event();
    e.type = type;
    e.gdevice.which = id;
    host_sdl_event(&e);
}

/** Feeds a mouse motion event to window coordinates (x, y). */
static void motion(float x, float y) {
    SDL_Event e = no_event();
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.windowID = 1;
    e.motion.x = x;
    e.motion.y = y;
    host_sdl_event(&e);
}

/** A gamepad is taken only when the window library has it open; every addition and removal is written to stderr. */
static void test_pads(void) {
    static char text[8192];
    g_listed[0] = 1;
    g_listed[1] = 2;
    g_listed_count = 2;
    g_open[1] = true;
    int saved = capture_begin();
    host_sdl_start();
    capture_end(saved, text, sizeof(text));
    check(strstr(text, "[input] bindings file ") && strstr(text, getenv("ALCHEMILLA_INPUT")),
          "the bindings path is written");
    check(strstr(text, "gamepad added: slot 1, instance 1, name 'Test Pad', type standard\n") != NULL,
          "an open gamepad is taken, with its line");
    check(strstr(text, "instance 2 is not open; not used") != NULL, "a gamepad that is not open is reported");
    check(host_input_pad_slot(&g_input, 1) == 0 && host_input_pad_slot(&g_input, 2) < 0, "and takes no slot");

    saved = capture_begin();
    device_event(SDL_EVENT_GAMEPAD_ADDED, 1);
    device_event(SDL_EVENT_GAMEPAD_ADDED, 3);
    capture_end(saved, text, sizeof(text));
    check(host_input_pad_slot(&g_input, 3) < 0 && strstr(text, "instance 3 is not open") != NULL &&
              !strstr(text, "slot"),
          "at the added event too, and a gamepad already in a slot changes nothing");

    saved = capture_begin();
    for (SDL_JoystickID id = 2; id <= 5; id++) {
        g_open[id] = true;
        device_event(SDL_EVENT_GAMEPAD_ADDED, id);
    }
    capture_end(saved, text, sizeof(text));
    check(host_input_pad_slot(&g_input, 2) == 1 && host_input_pad_slot(&g_input, 4) == 3, "slots fill in order");
    check(strstr(text, "no free slot, instance 5, name 'Test Pad'") != NULL, "one with no free slot is written too");

    saved = capture_begin();
    g_open[1] = false;
    device_event(SDL_EVENT_GAMEPAD_REMOVED, 1);
    device_event(SDL_EVENT_GAMEPAD_REMOVED, 5);
    capture_end(saved, text, sizeof(text));
    check(strstr(text, "gamepad removed: slot 1, instance 1, name 'Test Pad', type standard\n") != NULL,
          "a removal names the gamepad that left");
    check(strstr(text, "gamepad removed: instance 5, in no slot") != NULL, "also one in no slot");
    check(host_input_pad_slot(&g_input, 1) < 0, "the slot is free");
    host_sdl_stop();
}

/** Rumble follows the motor and the profile's setting and stops at the end. */
static void test_rumble(void) {
    memset(g_open, 0, sizeof(g_open));
    host_input_init(&g_input, NULL);
    g_listed[0] = 1;
    g_listed_count = 1;
    g_open[1] = true;
    static char text[4096];
    const int saved = capture_begin();
    host_sdl_start();
    capture_end(saved, text, sizeof(text));
    memset(g_rumbles, 0, sizeof(g_rumbles));
    host_input_set_motor(&g_input, 0, true);
    host_sdl_frame();
    check(g_rumbles[1] == 1 && g_strength[1] > 0, "the motor rumbles the gamepad");
    host_input_set_motor(&g_input, 0, false);
    host_sdl_frame();
    check(g_rumbles[1] == 2 && g_strength[1] == 0, "and stops it");
    host_input_set_motor(&g_input, 0, true);
    host_sdl_frame();
    host_sdl_stop();
    check(g_strength[1] == 0, "the rumble stops at the end");

    host_input_init(&g_input, NULL);
    const int again = capture_begin();
    host_sdl_start();
    capture_end(again, text, sizeof(text));
    g_input.config.profiles[1].rumble = false;
    memset(g_rumbles, 0, sizeof(g_rumbles));
    host_input_set_motor(&g_input, 0, true);
    host_sdl_frame();
    check(g_rumbles[1] == 0, "with rumble off the gamepad is not told to rumble");
    host_sdl_stop();
}

/** The cursor is hidden only while the mouse is over the picture and the game is given its pointer. */
static void test_cursor(void) {
    host_input_init(&g_input, NULL);
    g_listed_count = 0;
    static char text[4096];
    const int saved = capture_begin();
    host_sdl_start();
    capture_end(saved, text, sizeof(text));
    g_pointer_shown = false;
    motion(WINDOW_W / 2.0f, WINDOW_H / 2.0f);
    host_sdl_frame();
    check(g_cursor_visible, "shown while the pointer is off");
    g_pointer_shown = true;
    host_sdl_frame();
    check(!g_cursor_visible, "hidden once the pointer is on, without a mouse movement");
    motion(-5.0f, 10.0f);
    host_sdl_frame();
    check(g_cursor_visible, "shown outside the picture");
    motion(10.0f, 10.0f);
    host_sdl_frame();
    check(!g_cursor_visible, "hidden over the picture");
    g_pointer_shown = false;
    host_sdl_frame();
    check(g_cursor_visible, "shown when the pointer goes off");
    g_pointer_shown = true;
    host_sdl_frame();
    host_sdl_stop();
    check(g_cursor_visible, "shown at the end");
}

/** The input log: off by default and for an invalid value (reported); on, presses and each retrace's last position. */
static void test_input_log(void) {
    static const char* const values[] = {NULL, "0", "yes", "1"};
    SDL_Event key = {0}, unnamed = {0}, button = {0}, leave = {0};
    key.type = unnamed.type = SDL_EVENT_KEY_DOWN;
    key.key.scancode = SDL_SCANCODE_SPACE;
    unnamed.key.scancode = SDL_SCANCODE_W;
    button.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    button.button.button = SDL_BUTTON_RIGHT;
    leave.type = SDL_EVENT_WINDOW_MOUSE_LEAVE;
    for (int i = 0; i < 4; i++) {
        char text[4096];
        if (values[i])
            setenv("ALCHEMILLA_INPUT_LOG", values[i], 1);
        int saved = capture_begin();
        host_sdl_start();
        capture_end(saved, text, sizeof(text));
        check((strstr(text, "ALCHEMILLA_INPUT_LOG=yes is not 0 or 1; off") != NULL) == (i == 2),
              "input log value report");
        saved = capture_begin();
        g_retraces = 70;
        host_sdl_event(&key);
        host_sdl_event(&unnamed);
        motion(0, 0);
        motion(WINDOW_W / 2.0f, WINDOW_H / 2.0f);
        host_sdl_event(&button);
        motion(0, 0);
        g_retraces = 71;
        motion(WINDOW_W * 3 / 4.0f, WINDOW_H / 2.0f);
        host_sdl_frame();
        motion(WINDOW_W, WINDOW_H / 2.0f);
        g_retraces = 72;
        host_sdl_event(&leave);
        host_sdl_stop();
        capture_end(saved, text, sizeof(text));
        check(strcmp(text, i == 3 ? "[input] r70 key down Space\n[input] r70 mouse 0.000/0.000\n"
                                    "[input] r70 button down right\n[input] r70 mouse -1.000/-1.000\n"
                                    "[input] r71 mouse 0.500/0.000\n[input] r71 mouse off\n[input] r72 mouse off\n"
                                  : "") == 0,
              "input log lines");
    }
    unsetenv("ALCHEMILLA_INPUT_LOG");
}

/** The input log names every mouse button and writes nothing for a button the bindings do not know. */
static void test_button_log(void) {
    static const struct {
        Uint8 button;
        const char* line;
    } cases[] = {
        {SDL_BUTTON_LEFT, "[input] r70 button down left\n"},     {SDL_BUTTON_RIGHT, "[input] r70 button down right\n"},
        {SDL_BUTTON_MIDDLE, "[input] r70 button down middle\n"}, {SDL_BUTTON_X1, "[input] r70 button down x1\n"},
        {SDL_BUTTON_X2, "[input] r70 button down x2\n"},         {SDL_BUTTON_X2 + 1, ""}};
    setenv("ALCHEMILLA_INPUT_LOG", "1", 1);
    host_sdl_start();
    g_retraces = 70;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        SDL_Event event = no_event();
        char text[256];
        event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        event.button.button = cases[i].button;
        const int saved = capture_begin();
        host_sdl_event(&event);
        capture_end(saved, text, sizeof(text));
        check(strcmp(text, cases[i].line) == 0, "the input log names the mouse button");
    }
    host_sdl_stop();
    unsetenv("ALCHEMILLA_INPUT_LOG");
}

/** With a picture narrower than the window the pointer runs from edge to edge of the picture; the bars are outside. */
static void test_narrow_picture(void) {
    char text[4096];
    g_shape = (PictureAspect){1, 1};
    setenv("ALCHEMILLA_INPUT_LOG", "1", 1);
    int saved = capture_begin();
    host_sdl_start();
    capture_end(saved, text, sizeof(text));
    const float left = (WINDOW_W - WINDOW_H) / 2.0f;
    const float x[] = {left, left + WINDOW_H * 0.75f, left - 1.0f, WINDOW_W - left + 1.0f};
    saved = capture_begin();
    for (u32 i = 0; i < 4; i++) {
        g_retraces = 80 + i;
        motion(x[i], WINDOW_H / 2.0f);
        host_sdl_frame();
    }
    host_sdl_stop();
    capture_end(saved, text, sizeof(text));
    check(strcmp(text, "[input] r80 mouse -1.000/0.000\n[input] r81 mouse 0.500/0.000\n"
                       "[input] r82 mouse off\n[input] r83 mouse off\n") == 0,
          "the pointer follows a narrower picture");
    unsetenv("ALCHEMILLA_INPUT_LOG");
    g_shape = (PictureAspect){4, 3};
}

/** Sends a press or release of the fake key, of a gamepad's south button or of the left mouse button. */
static void hold(bool down) {
    SDL_Event event = no_event();
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.scancode = SDL_SCANCODE_SPACE;
    host_sdl_event(&event);
    event = (SDL_Event){0};
    event.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
    event.gbutton.which = 3;
    event.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
    host_sdl_event(&event);
    event = (SDL_Event){0};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.button = SDL_BUTTON_LEFT;
    host_sdl_event(&event);
}

/** Moves an axis of gamepad 3 to value. */
static void move_axis(Uint8 axis, Sint16 value) {
    SDL_Event event = no_event();
    event.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    event.gaxis.which = 3;
    event.gaxis.axis = axis;
    event.gaxis.value = value;
    host_sdl_event(&event);
}

/** Moves the left stick of gamepad 3 to the right by value. */
static void stick(Sint16 value) {
    move_axis(SDL_GAMEPAD_AXIS_LEFTX, value);
}

/** Returns whether the game holds nothing. */
static bool nothing_held(void) {
    return g_input.key_count == 0 && g_input.mouse_buttons == 0 && g_input.pads[0].buttons == 0 &&
           g_input.pads[0].axes[HOST_PAD_LEFTX] == 0.0f;
}

/** Input taken away for the menu lets go of everything; what is still held then waits until it was let go once. */
static void test_away(void) {
    g_listed[0] = 3;
    g_listed_count = 1;
    g_open[3] = true;
    host_input_init(&g_input, NULL);
    host_sdl_start();
    hold(true);
    stick(32767);
    motion(WINDOW_W / 2.0f, WINDOW_H / 2.0f);
    check(!nothing_held() && g_input.mouse_on, "the game holds the input");
    host_sdl_set_away(true);
    check(nothing_held() && !g_input.mouse_on, "taking the input away lets go of everything");
    hold(true);
    stick(30000);
    motion(WINDOW_W * 0.75f, WINDOW_H / 2.0f);
    host_sdl_frame();
    check(nothing_held() && !g_input.mouse_on, "events change nothing while the input is away");
    host_sdl_set_away(false);
    check(g_input.mouse_on && g_input.mouse_pos[0] == 0.5f, "the pointer is back where the mouse is");
    stick(31000);
    check(g_input.pads[0].axes[HOST_PAD_LEFTX] == 0.0f, "a stick held since before does not reach the game");
    hold(false);
    check(nothing_held(), "releases change nothing");
    stick(1000);
    stick(32767);
    hold(true);
    check(g_input.pads[0].axes[HOST_PAD_LEFTX] == 1.0f && g_input.key_count == 1 && g_input.pads[0].buttons != 0 &&
              g_input.mouse_buttons != 0,
          "after it was let go once, input reaches the game");
    host_sdl_set_away(true);
    stick(0);
    host_sdl_set_away(false);
    stick(32767);
    check(g_input.pads[0].axes[HOST_PAD_LEFTX] == 1.0f, "a stick let go in the menu is free at once");
    host_sdl_set_away(true);
    SDL_Event event = no_event();
    event.type = SDL_EVENT_GAMEPAD_REMOVED;
    event.gdevice.which = 3;
    host_sdl_event(&event);
    check(!g_input.pads[0].connected, "a gamepad that goes is noticed while the input is away");
    event.type = SDL_EVENT_GAMEPAD_ADDED;
    host_sdl_event(&event);
    check(g_input.pads[0].connected, "a gamepad that comes is noticed while the input is away");
    host_sdl_set_away(false);
    host_sdl_stop();
    g_open[3] = false;
    g_listed_count = 0;
}

/** A stick held in one direction stays blocked in both; the other stick and the triggers are free on their own. */
static void test_away_sticks(void) {
    const float* axes = g_input.pads[0].axes;
    g_listed[0] = 3;
    g_listed_count = 1;
    g_open[3] = true;
    host_input_init(&g_input, NULL);
    host_sdl_start();
    move_axis(SDL_GAMEPAD_AXIS_LEFTY, -32767);
    move_axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767);
    host_sdl_set_away(true);
    host_sdl_set_away(false);
    move_axis(SDL_GAMEPAD_AXIS_LEFTX, 32767);
    move_axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 30000);
    check(axes[HOST_PAD_LEFTX] == 0.0f && axes[HOST_PAD_LTRIGGER] == 0.0f, "a held stick is blocked in both axes");
    move_axis(SDL_GAMEPAD_AXIS_RIGHTX, 32767);
    move_axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767);
    check(axes[HOST_PAD_RIGHTX] == 1.0f && axes[HOST_PAD_RTRIGGER] == 1.0f, "what was not held is free");
    move_axis(SDL_GAMEPAD_AXIS_LEFTY, 0);
    move_axis(SDL_GAMEPAD_AXIS_LEFTX, 30000);
    check(axes[HOST_PAD_LEFTX] == 0.0f, "one axis let go does not free the stick");
    move_axis(SDL_GAMEPAD_AXIS_LEFTX, 0);
    move_axis(SDL_GAMEPAD_AXIS_LEFTX, 32767);
    move_axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0);
    move_axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767);
    check(axes[HOST_PAD_LEFTX] == 1.0f && axes[HOST_PAD_LTRIGGER] == 1.0f, "let go once, both count again");
    host_sdl_stop();
    g_open[3] = false;
    g_listed_count = 0;
}

/** The input log pairs every press with one release, also when the menu took the input away in between. */
static void test_away_log(void) {
    static char text[8192];
    host_input_init(&g_input, NULL);
    setenv("ALCHEMILLA_INPUT_LOG", "1", 1);
    int saved = capture_begin();
    host_sdl_start();
    capture_end(saved, text, sizeof(text));
    g_retraces = 90;
    saved = capture_begin();
    hold(true);
    host_sdl_set_away(true);
    hold(false);
    hold(true);
    host_sdl_set_away(false);
    hold(false);
    host_sdl_stop();
    capture_end(saved, text, sizeof(text));
    check(strcmp(text, "[input] r90 key down Space\n[input] r90 button down left\n"
                       "[input] r90 key up Space\n[input] r90 button up left\n") == 0,
          "each press is logged with one release");
    unsetenv("ALCHEMILLA_INPUT_LOG");
}

/** Returns where the game's pointer is; its on state goes to on. */
static float pointer_x(bool* on) {
    KpadHostSample sample = {0};
    host_input_advance(&g_input, 0.01f);
    host_input_sample(&g_input, 0, &sample);
    *on = sample.pointer;
    return sample.pos[0];
}

/** The menu's way of taking the input away and back leaves the pointer with the stick; a new file counts at once. */
static void test_reload(const char* path) {
    remove(path);
    g_listed[0] = 3;
    g_listed_count = 1;
    g_open[3] = true;
    host_input_init(&g_input, NULL);
    host_sdl_reload();
    check(access(path, F_OK) != 0, "nothing is read before the start");
    host_sdl_start();
    motion(0, WINDOW_H / 2.0f);
    move_axis(SDL_GAMEPAD_AXIS_RIGHTX, 32767);
    bool on = false;
    for (u32 i = 0; i < 20; i++)
        pointer_x(&on);
    move_axis(SDL_GAMEPAD_AXIS_RIGHTX, 0);
    const float place = pointer_x(&on);
    check(on && place > 0.1f, "the stick has the pointer");
    host_sdl_set_away(true);
    host_sdl_set_away(false);
    check(pointer_x(&on) == place && on, "opening and closing the menu leaves it there");
    host_sdl_set_away(true);
    FILE* file = fopen(path, "w");
    if (!file)
        return;
    fputs("[profile gamepad]\npointer = none\nz = pad:south\na = none\n", file);
    fclose(file);
    host_sdl_reload();
    host_sdl_set_away(false);
    check(pointer_x(&on) == -1.0f && on, "without the stick the mouse has the pointer");
    hold(true);
    uint16_t buttons = 0, classic = 0;
    host_input_buttons_now(&g_input, 0, &buttons, &classic);
    check((buttons & 0x2000u) != 0, "a new binding counts");
    hold(false);
    host_sdl_stop();
}

/** Presses or releases the default key of the mouse tilt. */
static void tilt_key(bool down) {
    SDL_Event e = no_event();
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.scancode = SDL_SCANCODE_LCTRL;
    host_sdl_event(&e);
}

/** Feeds a mouse motion event to (x, y) that moved by (dx, dy). */
static void motion_by(float x, float y, float dx, float dy) {
    SDL_Event e = no_event();
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.windowID = 1;
    e.motion.x = x;
    e.motion.y = y;
    e.motion.timestamp = g_now;
    e.motion.xrel = dx;
    e.motion.yrel = dy;
    host_sdl_event(&e);
}

/** Samples the channel once and returns its acceleration on axis, and the pointer. */
static float sample_acc(uint32_t axis, float* x) {
    KpadHostSample sample;
    host_input_sample(&g_input, 0, &sample);
    *x = sample.pos[0];
    return sample.acc[axis];
}

/** While the mouse tilt is held the mouse is taken and turns the hand; afterwards the cursor and pointer are back. */
static void test_tilt(void) {
    host_input_init(&g_input, NULL);
    host_sdl_start();
    motion(WINDOW_W * 0.75f, WINDOW_H / 2.0f);
    float x = 0;
    sample_acc(0, &x);
    motion_by(WINDOW_W * 0.75f, WINDOW_H / 2.0f, 96.0f, 0);
    check(sample_acc(0, &x) == 0 && x == 0.5f && !g_relative, "without the tilt the mouse turns nothing");
    tilt_key(true);
    check(g_relative, "the mouse is taken at the press");
    motion_by(WINDOW_W - 1.0f, WINDOW_H / 2.0f, WINDOW_H * 0.2f, 0);
    const float turned = sample_acc(0, &x);
    check(fabsf(fabsf(turned) - 0.70710678f) < 1e-5f && x == 0.5f, "a fifth of the height is 45 degrees");
    tilt_key(false);
    check(!g_relative && g_warped[0] == WINDOW_W * 0.75f && g_warped[1] == WINDOW_H / 2.0f, "the cursor is put back");
    check(sample_acc(0, &x) == turned && x == 0.5f, "the hand and the pointer stay");

    tilt_key(true);
    host_sdl_set_away(true);
    check(!g_relative && !g_input.mouse_on, "taking the input away lets go of the mouse");
    host_sdl_set_away(false);
    check(sample_acc(0, &x) == turned && x == 0.5f && !g_relative, "and giving it back takes nothing");
    tilt_key(false);

    g_relative_fails = true;
    tilt_key(true);
    motion_by(WINDOW_W * 0.75f, WINDOW_H / 2.0f, WINDOW_H * -0.2f, 0);
    check(!g_relative && fabsf(sample_acc(0, &x)) < 1e-5f, "a mouse that cannot be taken still turns the hand");
    g_relative_fails = false;
    host_sdl_frame();
    check(g_relative, "and it is tried again at the next frame");
    host_sdl_stop();
    check(!g_relative, "the stop lets go of it");
}

/** Presses or releases the middle mouse button, the default of the mouse flick. */
static void flick_button(bool down) {
    SDL_Event e = no_event();
    e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = SDL_BUTTON_MIDDLE;
    host_sdl_event(&e);
}

/** A flick works with the tilt held, also when the window's border stops the position. */
static void test_tilt_flick(void) {
    float x = 0;
    host_input_init(&g_input, NULL);
    host_sdl_start();
    motion(WINDOW_W - 1.0f, WINDOW_H / 2.0f);
    sample_acc(0, &x);
    tilt_key(true);
    flick_button(true);
    motion_by(WINDOW_W - 1.0f, WINDOW_H / 2.0f, WINDOW_H * 0.05f, 0);
    motion_by(WINDOW_W - 1.0f, WINDOW_H / 2.0f, WINDOW_H * 0.05f, 0);
    float most = 0;
    for (u32 i = 0; i < 20; i++)
        most = fmaxf(most, sample_acc(0, &x));
    check(most > 1.6f, "the flick to the right is made");
    flick_button(false);
    tilt_key(false);
    host_sdl_stop();
}

/** Movements that were waiting when the mouse was let go change nothing, in the game and in the menu. */
static void test_tilt_late(void) {
    float x = 0;
    for (int menu = 0; menu < 2; menu++) {
        g_now = 100;
        host_input_init(&g_input, NULL);
        host_sdl_start();
        motion_by(WINDOW_W * 0.75f, WINDOW_H / 2.0f, 0, 0);
        sample_acc(0, &x);
        tilt_key(true);
        g_now = 200;
        if (menu)
            host_sdl_set_away(true);
        else
            tilt_key(false);
        g_now = 150;
        motion_by(0, 0, -50.0f, 0);
        if (menu)
            host_sdl_set_away(false);
        check(sample_acc(0, &x) == 0 && x == 0.5f, "a late movement does not move the pointer");
        g_now = 250;
        motion_by(WINDOW_W / 2.0f, WINDOW_H / 2.0f, 0, 0);
        sample_acc(0, &x);
        check(x == 0.0f, "the next one does");
        host_sdl_stop();
    }
    g_now = 0;
}

/** The window can change its size or go while the mouse is taken, and the binding can go or be a mouse button. */
static void test_tilt_changes(const char* path) {
    float x = 0;
    remove(path);
    host_input_init(&g_input, NULL);
    host_sdl_start();
    motion(WINDOW_W * 0.75f, WINDOW_H / 2.0f);
    sample_acc(0, &x);
    tilt_key(true);
    g_window_scale = 2;
    tilt_key(false);
    check(g_warped[0] == WINDOW_W * 1.5f && g_warped[1] == WINDOW_H, "the same place in a window of another size");
    g_window_scale = 1;

    motion(WINDOW_W * 0.75f, WINDOW_H / 2.0f);
    tilt_key(true);
    g_window_gone = true;
    tilt_key(false);
    check(!g_input.mouse_on, "without the window there is no pointer");
    g_window_gone = false;
    g_relative = false;

    motion(WINDOW_W * 0.75f, WINDOW_H / 2.0f);
    tilt_key(true);
    check(g_relative, "the mouse is taken again");
    FILE* file = fopen(path, "w");
    if (!file)
        return;
    fputs("[profile keyboard]\ntilt = mouse:middle\ngesture.flick = none\n", file);
    fclose(file);
    host_sdl_reload();
    host_sdl_frame();
    check(!g_relative, "a new file without the held key lets go of the mouse");
    flick_button(true);
    check(g_relative, "a mouse button can hold the tilt");
    flick_button(false);
    check(!g_relative, "and let go of it");
    host_sdl_stop();
}

int main(void) {
    char dir[] = "/tmp/alchemilla-host-sdl-XXXXXX";
    if (!mkdtemp(dir))
        return 2;
    char path[256];
    snprintf(path, sizeof(path), "%s/input.ini", dir);
    setenv("ALCHEMILLA_INPUT", path, 1);
    host_input_init(&g_input, NULL);
    test_pads();
    test_rumble();
    test_cursor();
    test_input_log();
    test_button_log();
    test_narrow_picture();
    test_away();
    test_away_sticks();
    test_away_log();
    test_reload(path);
    test_tilt();
    test_tilt_flick();
    test_tilt_late();
    test_tilt_changes(path);
    remove(path);
    rmdir(dir);
    return test_finish("host sdl test passed");
}
