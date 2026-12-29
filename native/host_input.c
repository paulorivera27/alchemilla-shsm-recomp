// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_input.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define PI_F 3.14159265f
#define ROLL_MAX_DEFAULT_DEG 90.0f
#define ROLL_MAX_MIN_DEG 1.0f
#define ROLL_MAX_MAX_DEG 180.0f
#define PITCH_MAX_DEG 90.0f
#define TURN_RATE 2.0f
#define TURN_RETURN_RATE 6.0f
#define TURN_AXIS_DEAD 0.05f
#define TURN_SPEED_DEAD 0.15f
#define TILT_DEG_PER_HEIGHT 225.0f
#define TILT_SETTLE_DISTANCE 0.01f
#define POINTER_STICK_DEAD 0.15f
#define POINTER_RANGE 1.0f
#define SCRIPT_POS_LIMIT 2.0f
#define SCRIPT_PITCH_LIMIT 1.5708f
#define TRIGGER_FULL 0.95f
#define BUTTON_ON 0.5f
#define POINTER_SPEED_DEFAULT 1.0f
#define POINTER_SPEED_MIN 0.05f
#define POINTER_SPEED_MAX 10.0f
#define GESTURE_PEAK_MAX 8.0f
#define GESTURE_SAMPLES_MAX 400u
#define GESTURE_HZ_MIN 0.5f
#define GESTURE_HZ_MAX 30.0f
#define SIDEWAYS_FORWARD 0.75f
#define SHAKE_GRAVITY 0.775f
#define SHAKE_GRAVITY_SWING 0.175f
#define SHAKE_FORWARD 0.7f
#define SHOVE_DEFLECTION 0.3f
#define MOTION_INTERVAL 70u
#define FLICK_DISTANCE 0.08f
#define FLICK_WINDOW_US 250000u
#define FLICK_REST_US 120000u
#define TAKE_DISTANCE 0.05f
#define DISTANCE_ROUNDING 1e-5f
#define TAKE_WINDOW_US 250000u
#define CONFIG_LINE_MAX 512u
#define CONFIG_FILE_MAX 65536u
#define INPUTS_PER_LINE 8u
#define BINDING_TEXT_MAX (INPUTS_PER_LINE * (HOST_NAME_MAX + 8u))
#define LAYER_PREFIX "layer."

#define CLASSIC_L 0x2000u
#define CLASSIC_R 0x0200u

/** What a target is. */
typedef enum TargetKind {
    TK_BUTTON,
    TK_STICK,
    TK_STICK_DIR,
    TK_TRIGGER,
    TK_GESTURE,
    TK_TURN_DIR,
    TK_TURN_AXIS,
    TK_TURN_CENTER,
    TK_TILT,
    TK_RECENTER
} TargetKind;

/** Which presented controller part a target belongs to: the Wii Remote, the Nunchuk or the Classic Controller. */
typedef enum TargetPart { PART_REMOTE, PART_NUNCHUK, PART_CLASSIC } TargetPart;

/** What a binding's host input is. */
typedef enum SourceKind { SRC_KEY, SRC_MOUSE, SRC_PAD_BUTTON, SRC_PAD_STICK, SRC_PAD_AXIS } SourceKind;

/** A bindable target: its name in the bindings file, kind, part, button bit or index, and direction. */
typedef struct Target {
    const char* name;
    uint8_t kind;
    uint8_t part;
    uint16_t bit;
    uint8_t index;
} Target;

enum { STICK_NUNCHUK, STICK_CLASSIC_LEFT, STICK_CLASSIC_RIGHT, STICKS };
enum { DIR_UP, DIR_DOWN, DIR_LEFT, DIR_RIGHT };

static const Target g_targets[] = {
    {"left", TK_BUTTON, PART_REMOTE, 0x0001, 0},
    {"right", TK_BUTTON, PART_REMOTE, 0x0002, 0},
    {"down", TK_BUTTON, PART_REMOTE, 0x0004, 0},
    {"up", TK_BUTTON, PART_REMOTE, 0x0008, 0},
    {"plus", TK_BUTTON, PART_REMOTE, 0x0010, 0},
    {"two", TK_BUTTON, PART_REMOTE, 0x0100, 0},
    {"one", TK_BUTTON, PART_REMOTE, 0x0200, 0},
    {"b", TK_BUTTON, PART_REMOTE, 0x0400, 0},
    {"a", TK_BUTTON, PART_REMOTE, 0x0800, 0},
    {"minus", TK_BUTTON, PART_REMOTE, 0x1000, 0},
    {"home", TK_BUTTON, PART_REMOTE, 0x8000, 0},
    {"z", TK_BUTTON, PART_NUNCHUK, 0x2000, 0},
    {"c", TK_BUTTON, PART_NUNCHUK, 0x4000, 0},
    {"classic.up", TK_BUTTON, PART_CLASSIC, 0x0001, 0},
    {"classic.left", TK_BUTTON, PART_CLASSIC, 0x0002, 0},
    {"classic.zr", TK_BUTTON, PART_CLASSIC, 0x0004, 0},
    {"classic.x", TK_BUTTON, PART_CLASSIC, 0x0008, 0},
    {"classic.a", TK_BUTTON, PART_CLASSIC, 0x0010, 0},
    {"classic.y", TK_BUTTON, PART_CLASSIC, 0x0020, 0},
    {"classic.b", TK_BUTTON, PART_CLASSIC, 0x0040, 0},
    {"classic.zl", TK_BUTTON, PART_CLASSIC, 0x0080, 0},
    {"classic.r", TK_BUTTON, PART_CLASSIC, 0x0200, 0},
    {"classic.plus", TK_BUTTON, PART_CLASSIC, 0x0400, 0},
    {"classic.home", TK_BUTTON, PART_CLASSIC, 0x0800, 0},
    {"classic.minus", TK_BUTTON, PART_CLASSIC, 0x1000, 0},
    {"classic.l", TK_BUTTON, PART_CLASSIC, 0x2000, 0},
    {"classic.down", TK_BUTTON, PART_CLASSIC, 0x4000, 0},
    {"classic.right", TK_BUTTON, PART_CLASSIC, 0x8000, 0},
    {"stick", TK_STICK, PART_NUNCHUK, 0, STICK_NUNCHUK},
    {"stick.up", TK_STICK_DIR, PART_NUNCHUK, DIR_UP, STICK_NUNCHUK},
    {"stick.down", TK_STICK_DIR, PART_NUNCHUK, DIR_DOWN, STICK_NUNCHUK},
    {"stick.left", TK_STICK_DIR, PART_NUNCHUK, DIR_LEFT, STICK_NUNCHUK},
    {"stick.right", TK_STICK_DIR, PART_NUNCHUK, DIR_RIGHT, STICK_NUNCHUK},
    {"classic.lstick", TK_STICK, PART_CLASSIC, 0, STICK_CLASSIC_LEFT},
    {"classic.lstick.up", TK_STICK_DIR, PART_CLASSIC, DIR_UP, STICK_CLASSIC_LEFT},
    {"classic.lstick.down", TK_STICK_DIR, PART_CLASSIC, DIR_DOWN, STICK_CLASSIC_LEFT},
    {"classic.lstick.left", TK_STICK_DIR, PART_CLASSIC, DIR_LEFT, STICK_CLASSIC_LEFT},
    {"classic.lstick.right", TK_STICK_DIR, PART_CLASSIC, DIR_RIGHT, STICK_CLASSIC_LEFT},
    {"classic.rstick", TK_STICK, PART_CLASSIC, 0, STICK_CLASSIC_RIGHT},
    {"classic.rstick.up", TK_STICK_DIR, PART_CLASSIC, DIR_UP, STICK_CLASSIC_RIGHT},
    {"classic.rstick.down", TK_STICK_DIR, PART_CLASSIC, DIR_DOWN, STICK_CLASSIC_RIGHT},
    {"classic.rstick.left", TK_STICK_DIR, PART_CLASSIC, DIR_LEFT, STICK_CLASSIC_RIGHT},
    {"classic.rstick.right", TK_STICK_DIR, PART_CLASSIC, DIR_RIGHT, STICK_CLASSIC_RIGHT},
    {"classic.ltrigger", TK_TRIGGER, PART_CLASSIC, 0, 0},
    {"classic.rtrigger", TK_TRIGGER, PART_CLASSIC, 0, 1},
    {"gesture.push", TK_GESTURE, PART_REMOTE, 0, HOST_GESTURE_PUSH},
    {"gesture.pull", TK_GESTURE, PART_REMOTE, 0, HOST_GESTURE_PULL},
    {"gesture.left", TK_GESTURE, PART_REMOTE, 0, HOST_GESTURE_LEFT},
    {"gesture.right", TK_GESTURE, PART_REMOTE, 0, HOST_GESTURE_RIGHT},
    {"gesture.down", TK_GESTURE, PART_REMOTE, 0, HOST_GESTURE_DOWN},
    {"gesture.repeat", TK_GESTURE, PART_REMOTE, 0, HOST_GESTURE_REPEAT},
    {"gesture.grab", TK_GESTURE, PART_REMOTE, 0, HOST_GESTURE_GRAB},
    {"gesture.shake", TK_GESTURE, PART_NUNCHUK, 0, HOST_GESTURE_SHAKE},
    {"gesture.twist", TK_GESTURE, PART_REMOTE, 0, HOST_GESTURE_TWIST},
    {"gesture.shove", TK_GESTURE, PART_REMOTE, 0, HOST_GESTURE_SHOVE},
    {"gesture.flick", TK_GESTURE, PART_REMOTE, 0, HOST_GESTURE_FLICK},
    {"roll.left", TK_TURN_DIR, PART_REMOTE, 0, HOST_ROLL},
    {"roll.right", TK_TURN_DIR, PART_REMOTE, 1, HOST_ROLL},
    {"roll", TK_TURN_AXIS, PART_REMOTE, 0, HOST_ROLL},
    {"pitch.up", TK_TURN_DIR, PART_REMOTE, 1, HOST_PITCH},
    {"pitch.down", TK_TURN_DIR, PART_REMOTE, 0, HOST_PITCH},
    {"pitch", TK_TURN_AXIS, PART_REMOTE, 0, HOST_PITCH},
    {"roll.center", TK_TURN_CENTER, PART_REMOTE, 0, 0},
    {"tilt", TK_TILT, PART_REMOTE, 0, 0},
    {"pointer.recenter", TK_RECENTER, PART_REMOTE, 0, 0},
};

#define TARGET_COUNT (sizeof(g_targets) / sizeof(g_targets[0]))

static const char* const g_gesture_names[HOST_GESTURE_INPUTS] = {"push", "pull",  "left",  "right", "down", "repeat",
                                                                 "grab", "shake", "twist", "shove", "flick"};
static const char* const g_pad_button_names[HOST_PAD_BUTTON_COUNT] = {
    "south",  "east",      "west",      "north", "back",   "guide",  "start",  "lstick",
    "rstick", "lshoulder", "rshoulder", "dpup",  "dpdown", "dpleft", "dpright"};
static const char* const g_pad_axis_names[HOST_PAD_AXIS_COUNT] = {"leftx",  "lefty",    "rightx",
                                                                  "righty", "ltrigger", "rtrigger"};
static const char* const g_pad_stick_names[2] = {"left", "right"};
static const char* const g_mouse_names[HOST_MOUSE_BUTTON_COUNT] = {"left", "right", "middle", "x1", "x2"};
static const char* const g_extension_names[3] = {"none", "nunchuk", "classic"};
static const char* const g_pointer_names[4] = {"mouse", "rstick", "lstick", "none"};

/** Script item kinds. */
enum {
    SI_POINTER,
    SI_POINTER_OFF,
    SI_ROLL,
    SI_PITCH,
    SI_STICK,
    SI_CLASSIC_BUTTONS,
    SI_LSTICK,
    SI_RSTICK,
    SI_TRIGGERS,
    SI_EXTENSION,
    SI_GESTURE,
    SI_RELEASE
};

const char* host_gesture_name(HostGesture gesture) {
    return gesture < HOST_GESTURE_INPUTS ? g_gesture_names[gesture] : "?";
}

const char* host_mouse_button_name(HostMouseButton button) {
    return (unsigned)button < HOST_MOUSE_BUTTON_COUNT ? g_mouse_names[button] : "?";
}

/** Returns the index of name in a table of n names, or -1. */
static int find_name(const char* const* names, int n, const char* name) {
    for (int i = 0; i < n; i++)
        if (strcmp(names[i], name) == 0)
            return i;
    return -1;
}

/** Returns the target index of name, or -1. */
static int find_target(const char* name) {
    for (size_t i = 0; i < TARGET_COUNT; i++)
        if (strcmp(g_targets[i].name, name) == 0)
            return (int)i;
    return -1;
}

/** Key names holding the list separator ',', with the spelling the bindings file takes instead. */
static const char* const g_key_aliases[][2] = {{"Comma", ","}, {"Keypad Comma", "Keypad ,"}};

/** Parses "key:<name>", "mouse:<button>" or "pad:<button|stick|axis>" into b (target unchanged); false otherwise. */
static bool parse_source(const char* text, HostBind* b) {
    const char* colon = strchr(text, ':');
    if (!colon || !colon[1])
        return false;
    const size_t kind_len = (size_t)(colon - text);
    const char* name = colon + 1;
    memset(b->key, 0, sizeof(b->key));
    if (kind_len == 3 && strncmp(text, "key", 3) == 0) {
        if (strlen(name) >= HOST_NAME_MAX)
            return false;
        b->source = SRC_KEY;
        b->code = 0;
        for (size_t i = 0; i < sizeof(g_key_aliases) / sizeof(g_key_aliases[0]); i++)
            if (strcasecmp(name, g_key_aliases[i][0]) == 0)
                name = g_key_aliases[i][1];
        snprintf(b->key, sizeof(b->key), "%s", name);
        return true;
    }
    int i;
    if (kind_len == 5 && strncmp(text, "mouse", 5) == 0) {
        if ((i = find_name(g_mouse_names, HOST_MOUSE_BUTTON_COUNT, name)) < 0)
            return false;
        b->source = SRC_MOUSE;
        b->code = (uint8_t)i;
        return true;
    }
    if (kind_len != 3 || strncmp(text, "pad", 3) != 0)
        return false;
    if ((i = find_name(g_pad_button_names, HOST_PAD_BUTTON_COUNT, name)) >= 0)
        b->source = SRC_PAD_BUTTON;
    else if ((i = find_name(g_pad_stick_names, 2, name)) >= 0)
        b->source = SRC_PAD_STICK;
    else if ((i = find_name(g_pad_axis_names, HOST_PAD_AXIS_COUNT, name)) >= 0)
        b->source = SRC_PAD_AXIS;
    else
        return false;
    b->code = (uint8_t)i;
    return true;
}

/** Returns whether a source kind can drive a target kind. */
static bool source_fits(uint8_t target_kind, uint8_t source) {
    switch (target_kind) {
    case TK_STICK:
        return source == SRC_PAD_STICK;
    case TK_TURN_AXIS:
        return source == SRC_PAD_AXIS;
    default:
        return source != SRC_PAD_STICK;
    }
}

/** Writes the bindings-file text of a binding's host input into out. */
static void source_text(const HostBind* b, char* out, size_t size) {
    switch (b->source) {
    case SRC_KEY: {
        const char* name = b->key;
        for (size_t i = 0; i < sizeof(g_key_aliases) / sizeof(g_key_aliases[0]); i++)
            if (strcmp(name, g_key_aliases[i][1]) == 0)
                name = g_key_aliases[i][0];
        snprintf(out, size, "key:%s", name);
        break;
    }
    case SRC_MOUSE:
        snprintf(out, size, "mouse:%s", host_mouse_button_name((HostMouseButton)b->code));
        break;
    case SRC_PAD_BUTTON:
        snprintf(out, size, "pad:%s", g_pad_button_names[b->code]);
        break;
    case SRC_PAD_STICK:
        snprintf(out, size, "pad:%s", g_pad_stick_names[b->code]);
        break;
    default:
        snprintf(out, size, "pad:%s", g_pad_axis_names[b->code]);
        break;
    }
}

/** Adds a binding of target name to source text to profile, layered or not; both texts are known to be valid. */
static void add_default(HostProfile* p, const char* target, const char* source, bool layered) {
    if (p->bind_count == HOST_BINDS_MAX)
        return;
    HostBind* b = &p->binds[p->bind_count];
    memset(b, 0, sizeof(*b));
    const int t = find_target(target);
    if (t < 0 || !parse_source(source, b))
        return;
    b->target = (uint8_t)t;
    b->layered = layered;
    p->bind_count++;
}

/** Adds n default bindings of target and source pairs to profile. */
static void add_defaults(HostProfile* p, const char* const pairs[][2], size_t n, bool layered) {
    for (size_t i = 0; i < n; i++)
        add_default(p, pairs[i][0], pairs[i][1], layered);
}

#define ADD_DEFAULTS(p, pairs, layered) add_defaults(p, pairs, sizeof(pairs) / sizeof((pairs)[0]), layered)

/** Sets the default bindings and layer input of a profile from its device kind and extension. */
static void default_binds(HostProfile* p) {
    p->bind_count = 0;
    p->has_layer = false;
    memset(&p->layer, 0, sizeof(p->layer));
    if (p->device == HOST_DEVICE_KEYBOARD) {
        static const char* const keyboard[][2] = {
            {"a", "mouse:left"},
            {"a", "key:Space"},
            {"b", "mouse:right"},
            {"b", "key:Left Shift"},
            {"one", "key:1"},
            {"two", "key:2"},
            {"plus", "key:="},
            {"minus", "key:-"},
            {"home", "key:H"},
            {"up", "key:Up"},
            {"down", "key:Down"},
            {"left", "key:Left"},
            {"right", "key:Right"},
            {"z", "key:Q"},
            {"c", "key:E"},
            {"stick.up", "key:W"},
            {"stick.down", "key:S"},
            {"stick.left", "key:A"},
            {"stick.right", "key:D"},
            {"gesture.pull", "key:R"},
            {"gesture.left", "key:Z"},
            {"gesture.right", "key:X"},
            {"gesture.down", "key:V"},
            {"gesture.repeat", "key:G"},
            {"gesture.grab", "key:T"},
            {"gesture.shake", "key:C"},
            {"gesture.twist", "key:Tab"},
            {"gesture.shove", "key:F"},
            {"gesture.flick", "mouse:middle"},
            {"roll.left", "key:["},
            {"roll.right", "key:]"},
            {"roll.center", "key:\\"},
            {"tilt", "key:Left Ctrl"},
            {"pointer.recenter", "key:Backspace"},
        };
        ADD_DEFAULTS(p, keyboard, false);
        return;
    }
    if (p->extension == KPAD_DEV_CLASSIC) {
        static const char* const classic[][2] = {
            {"classic.a", "pad:east"},
            {"classic.b", "pad:south"},
            {"classic.x", "pad:north"},
            {"classic.y", "pad:west"},
            {"classic.zl", "pad:lshoulder"},
            {"classic.zr", "pad:rshoulder"},
            {"classic.plus", "pad:start"},
            {"classic.minus", "pad:back"},
            {"classic.home", "pad:guide"},
            {"classic.up", "pad:dpup"},
            {"classic.down", "pad:dpdown"},
            {"classic.left", "pad:dpleft"},
            {"classic.right", "pad:dpright"},
            {"classic.lstick", "pad:left"},
            {"classic.rstick", "pad:right"},
            {"classic.ltrigger", "pad:ltrigger"},
            {"classic.rtrigger", "pad:rtrigger"},
        };
        ADD_DEFAULTS(p, classic, false);
        return;
    }
    static const char* const base[][2] = {
        {"a", "pad:south"},
        {"b", "pad:rtrigger"},
        {"one", "pad:west"},
        {"two", "pad:north"},
        {"z", "pad:ltrigger"},
        {"c", "pad:lshoulder"},
        {"plus", "pad:start"},
        {"minus", "pad:back"},
        {"home", "pad:guide"},
        {"up", "pad:dpup"},
        {"down", "pad:dpdown"},
        {"left", "pad:dpleft"},
        {"right", "pad:dpright"},
        {"stick", "pad:left"},
        {"gesture.shake", "pad:lstick"},
        {"gesture.shove", "pad:east"},
        {"pointer.recenter", "pad:rstick"},
    };
    static const char* const layered[][2] = {
        {"gesture.pull", "pad:south"},
        {"gesture.right", "pad:east"},
        {"gesture.left", "pad:west"},
        {"gesture.push", "pad:north"},
        {"gesture.grab", "pad:dpup"},
        {"gesture.down", "pad:dpdown"},
        {"gesture.repeat", "pad:lshoulder"},
        {"gesture.twist", "pad:rstick"},
        {"roll", "pad:rightx"},
        {"pitch", "pad:righty"},
        {"roll.center", "pad:dpleft"},
    };
    ADD_DEFAULTS(p, base, false);
    ADD_DEFAULTS(p, layered, true);
    p->has_layer = parse_source("pad:rshoulder", &p->layer);
}

/** Returns the default pointer source of a device kind and extension. */
static HostPointerSource default_pointer(HostDeviceKind device, uint32_t extension) {
    return device == HOST_DEVICE_GAMEPAD && extension != KPAD_DEV_CLASSIC ? HOST_POINTER_RSTICK : HOST_POINTER_MOUSE;
}

/** Sets a profile to the defaults of a device kind: channel 1, gamepad 1, a Nunchuk, its bindings, rumble on. */
static void profile_defaults(HostProfile* p, const char* name, HostDeviceKind device) {
    memset(p, 0, sizeof(*p));
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->device = device;
    p->channel = 0;
    p->pad = 0;
    p->extension = KPAD_DEV_NUNCHUK;
    p->pointer = default_pointer(device, p->extension);
    p->direct = false;
    p->rumble = true;
    p->pointer_speed = POINTER_SPEED_DEFAULT;
    p->roll_max_deg = ROLL_MAX_DEFAULT_DEG;
    p->roll_hold = true;
    default_binds(p);
}

/** Sets the default gesture settings. */
static void gesture_defaults(HostGestureSetting* g) {
    for (uint32_t i = 0; i < HOST_GESTURE_COUNT; i++)
        g[i] = (HostGestureSetting){2.0f, 20u, 4.0f};
    g[HOST_GESTURE_LEFT].peak = g[HOST_GESTURE_RIGHT].peak = 2.6f;
    g[HOST_GESTURE_REPEAT] = (HostGestureSetting){1.5f, 20u, 4.0f};
    g[HOST_GESTURE_SHAKE] = (HostGestureSetting){2.0f, 20u, 6.0f};
    g[HOST_GESTURE_TWIST] = (HostGestureSetting){0.8f, 30u, 4.0f};
}

void host_config_defaults(HostConfig* config) {
    memset(config, 0, sizeof(*config));
    profile_defaults(&config->profiles[0], "keyboard", HOST_DEVICE_KEYBOARD);
    profile_defaults(&config->profiles[1], "gamepad", HOST_DEVICE_GAMEPAD);
    config->profile_count = 2;
    for (uint32_t i = 0; i < HOST_CHANNELS; i++)
        config->active[i] = -1;
    gesture_defaults(config->gestures);
}

/** Removes leading and trailing blanks of s in place and returns its start. */
static char* trim(char* s) {
    while (*s == ' ' || *s == '\t')
        s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
        s[--n] = 0;
    return s;
}

/** Parses text as a finite float in [lo, hi], all of it; false otherwise. */
static bool parse_float(const char* text, float lo, float hi, float* out) {
    if (!*text || isspace((unsigned char)*text))
        return false;
    char* end = NULL;
    errno = 0;
    const float v = strtof(text, &end);
    if (errno || *end || !isfinite(v) || v < lo || v > hi)
        return false;
    *out = v;
    return true;
}

/** Parses text as a finite decimal number in [lo, hi], no hexadecimal; false otherwise. */
static bool parse_decimal(const char* text, float lo, float hi, float* out) {
    return strspn(text, "+-.0123456789eE") == strlen(text) && parse_float(text, lo, hi, out);
}

/** Parses text as decimal digits only, in [lo, hi]; false otherwise. */
static bool parse_uint(const char* text, uint32_t lo, uint32_t hi, uint32_t* out) {
    uint32_t v = 0;
    uint32_t digits = 0;
    for (const char* p = text; *p; p++) {
        if (*p < '0' || *p > '9' || digits == 9u)
            return false;
        v = v * 10u + (uint32_t)(*p - '0');
        digits++;
    }
    if (!digits || v < lo || v > hi)
        return false;
    *out = v;
    return true;
}

/** Parses text as "on" or "off"; false otherwise. */
static bool parse_switch(const char* text, bool* out) {
    const bool on = strcmp(text, "on") == 0;
    if (!on && strcmp(text, "off") != 0)
        return false;
    *out = on;
    return true;
}

/** Returns whether name is a valid profile name: 1 to 31 letters, digits, '_' or '-'. */
static bool valid_profile_name(const char* name) {
    const size_t n = strlen(name);
    if (!n || n >= HOST_NAME_MAX)
        return false;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)name[i]) && name[i] != '_' && name[i] != '-')
            return false;
    return true;
}

/** Returns the index of the profile called name, or -1. */
static int find_profile(const HostConfig* config, const char* name) {
    for (uint32_t i = 0; i < config->profile_count; i++)
        if (strcmp(config->profiles[i].name, name) == 0)
            return (int)i;
    return -1;
}

/** One "key = value" line of the bindings file with its line number and section. */
typedef struct ConfigLine {
    uint32_t number;
    int section;
    int profile;
    char* key;
    char* value;
} ConfigLine;

enum { SECTION_NONE = -1, SECTION_PROFILE = 0, SECTION_GESTURES = 1, SECTION_ACTIVE = 2, SECTION_SKIP = 3 };

/** Reports an invalid line of the bindings file as ignored and counts it. */
static void complain(FILE* report, uint32_t* problems, uint32_t line, const char* what, const char* detail) {
    (*problems)++;
    if (report)
        fprintf(report, "[input] bindings line %u: %s%s%s; line ignored\n", line, what, detail ? ": " : "",
                detail ? detail : "");
}

/** Applies a profile setting line other than rumble; an invalid value changes nothing. Returns false for other keys. */
static bool apply_profile_setting(HostProfile* p, const ConfigLine* l, FILE* report, uint32_t* problems) {
    const char* k = l->key;
    const char* v = l->value;
    uint32_t u = 0;
    float f = 0;
    int i;
    if (strcmp(k, "device") == 0) {
        if (strcmp(v, "keyboard") == 0)
            p->device = HOST_DEVICE_KEYBOARD;
        else if (strcmp(v, "gamepad") == 0)
            p->device = HOST_DEVICE_GAMEPAD;
        else
            complain(report, problems, l->number, "device is not keyboard or gamepad", v);
    } else if (strcmp(k, "channel") == 0) {
        if (parse_uint(v, 1, HOST_CHANNELS, &u))
            p->channel = u - 1u;
        else
            complain(report, problems, l->number, "channel is not 1 to 4", v);
    } else if (strcmp(k, "gamepad") == 0) {
        if (parse_uint(v, 1, HOST_PADS, &u))
            p->pad = u - 1u;
        else
            complain(report, problems, l->number, "gamepad is not 1 to 4", v);
    } else if (strcmp(k, "extension") == 0) {
        if ((i = find_name(g_extension_names, 3, v)) >= 0)
            p->extension = (uint32_t)i;
        else
            complain(report, problems, l->number, "extension is not none, nunchuk or classic", v);
    } else if (strcmp(k, "pointer") == 0) {
        if ((i = find_name(g_pointer_names, 4, v)) >= 0)
            p->pointer = (HostPointerSource)i;
        else
            complain(report, problems, l->number, "pointer is not mouse, rstick, lstick or none", v);
    } else if (strcmp(k, "filter") == 0) {
        if (strcmp(v, "console") == 0 || strcmp(v, "direct") == 0)
            p->direct = strcmp(v, "direct") == 0;
        else
            complain(report, problems, l->number, "filter is not console or direct", v);
    } else if (strcmp(k, "pointer_speed") == 0) {
        if (parse_decimal(v, POINTER_SPEED_MIN, POINTER_SPEED_MAX, &f))
            p->pointer_speed = f;
        else
            complain(report, problems, l->number, "pointer_speed is not a number from 0.05 to 10", v);
    } else if (strcmp(k, "roll_max") == 0) {
        if (parse_decimal(v, ROLL_MAX_MIN_DEG, ROLL_MAX_MAX_DEG, &f))
            p->roll_max_deg = f;
        else
            complain(report, problems, l->number, "roll_max is not a number of degrees from 1 to 180", v);
    } else if (strcmp(k, "roll_hold") == 0) {
        if (!parse_switch(v, &p->roll_hold))
            complain(report, problems, l->number, "roll_hold is not on or off", v);
    } else {
        return false;
    }
    return true;
}

/** Applies a rumble line of a profile whose device kind is final; an invalid line changes nothing. */
static void apply_rumble(HostProfile* p, const ConfigLine* l, FILE* report, uint32_t* problems) {
    if (p->device != HOST_DEVICE_GAMEPAD)
        complain(report, problems, l->number, "rumble is a gamepad setting", NULL);
    else if (!parse_switch(l->value, &p->rumble))
        complain(report, problems, l->number, "rumble is not on or off", l->value);
}

/** Returns whether key names a setting apply_profile_setting takes. */
static bool is_setting(const char* key) {
    static const char* const names[] = {"device",        "channel", "gamepad",  "extension", "pointer",
                                        "pointer_speed", "filter",  "roll_max", "roll_hold"};
    return find_name(names, (int)(sizeof(names) / sizeof(names[0])), key) >= 0;
}

/**
 * Parses the comma-separated host inputs of a binding line into parsed, each fit for a target of kind; "none" gives
 * no input. Reports the line and returns false when any is empty or invalid or there are more than max. The line
 * is shorter than CONFIG_LINE_MAX.
 */
static bool parse_inputs(const ConfigLine* l, uint8_t kind, HostBind* parsed, uint32_t max, uint32_t* count,
                         FILE* report, uint32_t* problems) {
    char buffer[CONFIG_LINE_MAX];
    snprintf(buffer, sizeof(buffer), "%s", l->value);
    *count = 0;
    if (strcmp(trim(buffer), "none") == 0)
        return true;
    char* next = NULL;
    for (char* item = buffer; item; item = next) {
        next = strchr(item, ',');
        if (next)
            *next++ = 0;
        const char* s = trim(item);
        if (!*s) {
            complain(report, problems, l->number, "an empty host input", l->key);
            return false;
        }
        if (*count == max) {
            complain(report, problems, l->number, max == 1u ? "more than 1 host input" : "more than 8 host inputs",
                     l->key);
            return false;
        }
        memset(&parsed[*count], 0, sizeof(parsed[*count]));
        if (!parse_source(s, &parsed[*count]) || !source_fits(kind, parsed[*count].source)) {
            complain(report, problems, l->number, "not a host input this target takes", s);
            return false;
        }
        (*count)++;
    }
    return true;
}

/** Returns whether b is a binding of target, of its layered bindings when layered is set, else of its base ones. */
static bool is_bound_to(const HostBind* b, int target, bool layered) {
    return b->target == target && b->layered == layered;
}

/**
 * Applies a binding line: "layer" sets or removes the gesture layer input; "<target>" or "layer.<target>" replaces the
 * target's bindings or its layered bindings with the listed host inputs. An invalid line changes nothing.
 */
static void apply_binding(HostProfile* p, const ConfigLine* l, FILE* report, uint32_t* problems) {
    const bool is_layer = strcmp(l->key, "layer") == 0;
    const bool layered = strncmp(l->key, LAYER_PREFIX, strlen(LAYER_PREFIX)) == 0;
    const int t = is_layer ? -1 : find_target(layered ? l->key + strlen(LAYER_PREFIX) : l->key);
    if (!is_layer && t < 0) {
        complain(report, problems, l->number, "unknown setting or target", l->key);
        return;
    }
    if ((is_layer || layered) && p->device == HOST_DEVICE_GAMEPAD && p->extension == KPAD_DEV_CLASSIC) {
        complain(report, problems, l->number, "the Classic Controller scheme has no gesture layer", l->key);
        return;
    }
    HostBind parsed[INPUTS_PER_LINE];
    uint32_t n = 0;
    if (!parse_inputs(l, is_layer ? (uint8_t)TK_BUTTON : g_targets[t].kind, parsed, is_layer ? 1u : INPUTS_PER_LINE, &n,
                      report, problems))
        return;
    if (is_layer) {
        p->has_layer = n != 0;
        memset(&p->layer, 0, sizeof(p->layer));
        if (n)
            p->layer = parsed[0];
        return;
    }
    uint32_t replaced = 0;
    for (uint32_t i = 0; i < p->bind_count; i++)
        replaced += is_bound_to(&p->binds[i], t, layered);
    if (p->bind_count - replaced + n > HOST_BINDS_MAX) {
        complain(report, problems, l->number, "too many bindings in the profile", l->key);
        return;
    }
    uint32_t kept = 0;
    for (uint32_t i = 0; i < p->bind_count; i++)
        if (!is_bound_to(&p->binds[i], t, layered))
            p->binds[kept++] = p->binds[i];
    p->bind_count = kept;
    for (uint32_t i = 0; i < n; i++) {
        parsed[i].target = (uint8_t)t;
        parsed[i].layered = layered;
        p->binds[p->bind_count++] = parsed[i];
    }
}

/** Applies a [gestures] line "<gesture>.<peak|samples|hz> = value". */
static void apply_gesture(HostConfig* config, const ConfigLine* l, FILE* report, uint32_t* problems) {
    char name[HOST_NAME_MAX];
    snprintf(name, sizeof(name), "%s", l->key);
    char* dot = strchr(name, '.');
    const int g = dot ? (*dot = 0, find_name(g_gesture_names, HOST_GESTURE_COUNT, name)) : -1;
    if (g < 0) {
        complain(report, problems, l->number, "not a gesture setting", l->key);
        return;
    }
    HostGestureSetting* s = &config->gestures[g];
    const char* field = dot + 1;
    const float peak_max = g == HOST_GESTURE_TWIST ? PI_F : GESTURE_PEAK_MAX;
    if (strcmp(field, "peak") == 0) {
        if (!parse_decimal(l->value, 0.0f, peak_max, &s->peak))
            complain(report, problems, l->number, "peak is out of range", l->value);
    } else if (strcmp(field, "samples") == 0) {
        if (!parse_uint(l->value, 1, GESTURE_SAMPLES_MAX, &s->samples))
            complain(report, problems, l->number, "samples is not 1 to 400", l->value);
    } else if (strcmp(field, "hz") == 0) {
        if (!parse_decimal(l->value, GESTURE_HZ_MIN, GESTURE_HZ_MAX, &s->hz))
            complain(report, problems, l->number, "hz is not 0.5 to 30", l->value);
    } else {
        complain(report, problems, l->number, "not a gesture setting", l->key);
    }
}

/** Reports that memory ran out while the bindings were read and counts it as one problem. */
static uint32_t out_of_memory(FILE* report) {
    if (report)
        fprintf(report, "[input] out of memory reading the bindings; defaults are used\n");
    return 1;
}

/** The state of one reading of the bindings file: where it reports, the lines kept and the section it is in. */
typedef struct ConfigReader {
    HostConfig* config;
    FILE* report;
    uint32_t problems;
    ConfigLine* lines;
    uint32_t count;
    int section;
    int profile;
    bool profile_seen[HOST_PROFILES_MAX];
} ConfigReader;

/** Enters the section of the profile called name, added when it is new; a repeated or surplus one is reported. */
static void enter_profile(ConfigReader* r, uint32_t number, const char* name) {
    HostConfig* config = r->config;
    r->profile = find_profile(config, name);
    if (r->profile >= 0 && r->profile_seen[r->profile]) {
        complain(r->report, &r->problems, number, "a second section for the profile", name);
        return;
    }
    if (r->profile < 0 && config->profile_count == HOST_PROFILES_MAX) {
        complain(r->report, &r->problems, number, "more than 8 profiles", name);
        return;
    }
    if (r->profile < 0) {
        r->profile = (int)config->profile_count++;
        profile_defaults(&config->profiles[r->profile], name, HOST_DEVICE_KEYBOARD);
    }
    r->profile_seen[r->profile] = true;
    r->section = SECTION_PROFILE;
}

/** Enters the section named by the header line s; the lines of an invalid one are skipped. */
static void enter_section(ConfigReader* r, uint32_t number, char* s) {
    char* close = strchr(s, ']');
    char* inner = close && !close[1] ? (*close = 0, trim(s + 1)) : NULL;
    r->section = SECTION_SKIP;
    if (!inner)
        complain(r->report, &r->problems, number, "not a section header", s);
    else if (strcmp(inner, "gestures") == 0)
        r->section = SECTION_GESTURES;
    else if (strcmp(inner, "active") == 0)
        r->section = SECTION_ACTIVE;
    else if (strncmp(inner, "profile ", 8) == 0 && valid_profile_name(trim(inner + 8)))
        enter_profile(r, number, trim(inner + 8));
    else
        complain(r->report, &r->problems, number, "unknown section", inner);
}

/** Keeps the "key = value" line s of the current section, or reports it. */
static void keep_line(ConfigReader* r, uint32_t number, char* s) {
    if (strlen(s) >= CONFIG_LINE_MAX) {
        char what[64];
        snprintf(what, sizeof(what), "longer than %u characters", CONFIG_LINE_MAX - 1u);
        complain(r->report, &r->problems, number, what, NULL);
        return;
    }
    char* eq = strchr(s, '=');
    if (!eq || r->section == SECTION_NONE) {
        complain(r->report, &r->problems, number, eq ? "a setting outside any section" : "not a key = value line", s);
        return;
    }
    *eq = 0;
    r->lines[r->count++] = (ConfigLine){
        .number = number, .section = r->section, .profile = r->profile, .key = trim(s), .value = trim(eq + 1)};
}

/** Splits text in place into the sections and the lines kept of them; blank lines and comments are left out. */
static void read_config_lines(ConfigReader* r, char* text) {
    uint32_t number = 0;
    char* next = NULL;
    for (char* raw = text; raw; raw = next) {
        next = strchr(raw, '\n');
        if (next)
            *next++ = 0;
        number++;
        char* s = trim(raw);
        if (!*s || *s == '#' || *s == ';')
            continue;
        if (*s == '[')
            enter_section(r, number, s);
        else if (r->section != SECTION_SKIP)
            keep_line(r, number, s);
    }
}

/** Returns whether l is a line of the section of the profile with this index. */
static bool is_profile_line(const ConfigLine* l, uint32_t index) {
    return l->section == SECTION_PROFILE && l->profile == (int)index;
}

/** Applies the settings of a profile's section, then the defaults that depend on them: extension, pointer, bindings. */
static void apply_profile_settings(ConfigReader* r, uint32_t index) {
    HostProfile* p = &r->config->profiles[index];
    bool pointer_set = false;
    bool extension_set = false;
    for (uint32_t i = 0; i < r->count; i++) {
        const ConfigLine* l = &r->lines[i];
        if (!is_profile_line(l, index) || !apply_profile_setting(p, l, r->report, &r->problems))
            continue;
        if (strcmp(l->key, "pointer") == 0 && find_name(g_pointer_names, 4, l->value) >= 0)
            pointer_set = true;
        if (strcmp(l->key, "extension") == 0 && find_name(g_extension_names, 3, l->value) >= 0)
            extension_set = true;
    }
    if (!extension_set)
        p->extension = KPAD_DEV_NUNCHUK;
    if (!pointer_set)
        p->pointer = default_pointer(p->device, p->extension);
    default_binds(p);
}

/** Applies the rumble and binding lines of a profile's section, over its default bindings. */
static void apply_profile_bindings(ConfigReader* r, uint32_t index) {
    HostProfile* p = &r->config->profiles[index];
    for (uint32_t i = 0; i < r->count; i++) {
        const ConfigLine* l = &r->lines[i];
        if (!is_profile_line(l, index))
            continue;
        if (strcmp(l->key, "rumble") == 0)
            apply_rumble(p, l, r->report, &r->problems);
        else if (!is_setting(l->key))
            apply_binding(p, l, r->report, &r->problems);
    }
}

/** Applies an [active] line "<channel> = <profile|default>". */
static void apply_active(HostConfig* config, const ConfigLine* l, FILE* report, uint32_t* problems) {
    uint32_t ch = 0;
    if (!parse_uint(l->key, 1, HOST_CHANNELS, &ch)) {
        complain(report, problems, l->number, "not a channel 1 to 4", l->key);
        return;
    }
    if (strcmp(l->value, "default") == 0) {
        config->active[ch - 1u] = -1;
        return;
    }
    const int pi = find_profile(config, l->value);
    if (pi < 0 || config->profiles[pi].channel != ch - 1u)
        complain(report, problems, l->number, "no profile of that name bound to the channel", l->value);
    else
        config->active[ch - 1u] = pi;
}

/** Reports once when a gamepad profile selects the Classic Controller. */
static void report_classic(const HostConfig* config, FILE* report) {
    for (uint32_t pi = 0; pi < config->profile_count && report; pi++) {
        const HostProfile* p = &config->profiles[pi];
        if (p->device == HOST_DEVICE_GAMEPAD && p->extension == KPAD_DEV_CLASSIC) {
            fprintf(report, "[input] a gamepad profile selects the Classic Controller; this game has no Classic "
                            "Controller support\n");
            return;
        }
    }
}

uint32_t host_config_parse(HostConfig* config, const char* text, FILE* report) {
    host_config_defaults(config);
    const size_t size = text ? strlen(text) : 0;
    char* copy = malloc(size + 1u);
    ConfigLine* lines = calloc(size / 2u + 2u, sizeof(ConfigLine));
    if (!copy || !lines) {
        free(copy);
        free(lines);
        return out_of_memory(report);
    }
    memcpy(copy, text ? text : "", size + 1u);
    ConfigReader r = {.config = config, .report = report, .lines = lines, .section = SECTION_NONE, .profile = -1};
    read_config_lines(&r, copy);
    for (uint32_t pi = 0; pi < config->profile_count; pi++) {
        if (!r.profile_seen[pi])
            continue;
        apply_profile_settings(&r, pi);
        apply_profile_bindings(&r, pi);
    }
    for (uint32_t i = 0; i < r.count; i++) {
        if (lines[i].section == SECTION_GESTURES)
            apply_gesture(config, &lines[i], report, &r.problems);
        else if (lines[i].section == SECTION_ACTIVE)
            apply_active(config, &lines[i], report, &r.problems);
    }
    report_classic(config, report);
    free(lines);
    free(copy);
    return r.problems;
}

bool host_binding_text(const HostProfile* profile, const char* key, char* out, size_t size) {
    if (!size)
        return false;
    out[0] = 0;
    const bool is_layer = strcmp(key, "layer") == 0;
    const bool layered = strncmp(key, LAYER_PREFIX, strlen(LAYER_PREFIX)) == 0;
    const int t = is_layer ? -1 : find_target(layered ? key + strlen(LAYER_PREFIX) : key);
    if (is_layer) {
        if (profile->has_layer)
            source_text(&profile->layer, out, size);
        return profile->has_layer;
    }
    size_t used = 0;
    for (uint32_t i = 0; i < profile->bind_count; i++) {
        const HostBind* b = &profile->binds[i];
        if (b->target != t || b->layered != layered)
            continue;
        char text[HOST_NAME_MAX + 8];
        source_text(b, text, sizeof(text));
        const int n = snprintf(out + used, size - used, "%s%s", used ? ", " : "", text);
        if (n < 0 || (size_t)n >= size - used)
            break;
        used += (size_t)n;
    }
    return used != 0;
}

/** Writes the commented line of one binding key of a profile, when it has a host input. */
static void write_binding(const HostProfile* p, const char* key, FILE* out) {
    char text[BINDING_TEXT_MAX];
    if (host_binding_text(p, key, text, sizeof(text)))
        fprintf(out, "#%s = %s\n", key, text);
}

void host_config_write(const HostConfig* config, FILE* out) {
    fprintf(out,
            "# Alchemilla input bindings. Every line below that starts with '#' and no blank is a default, kept as a\n"
            "# comment. To change one, remove its '#' and the '#' of its section header above it, then restart.\n"
            "# A section header alone changes nothing. An invalid line is reported and ignored as a whole.\n"
            "# Host inputs: key:<key name>, mouse:<left|right|middle|x1|x2>, pad:<button|left|right|axis>.\n"
            "# layer = <input> is the gesture layer input, layer.<target> the target's binding while it is held.\n"
            "# pitch.up and pitch.down tip the hand up and down like roll.left and roll.right turn it; they have no\n"
            "# input by default. tilt, held, makes the mouse turn the hand.\n");
    for (uint32_t pi = 0; pi < config->profile_count; pi++) {
        const HostProfile* p = &config->profiles[pi];
        fprintf(out, "\n#[profile %s]\n#device = %s\n#channel = %u\n", p->name,
                p->device == HOST_DEVICE_KEYBOARD ? "keyboard" : "gamepad", p->channel + 1u);
        if (p->device == HOST_DEVICE_GAMEPAD)
            fprintf(out, "#gamepad = %u\n#rumble = %s\n", p->pad + 1u, p->rumble ? "on" : "off");
        fprintf(out,
                "#extension = %s\n#pointer = %s\n#filter = %s\n#pointer_speed = %g\n#roll_max = %g\n#roll_hold = %s\n",
                g_extension_names[p->extension < 3u ? p->extension : 0], g_pointer_names[p->pointer],
                p->direct ? "direct" : "console", (double)p->pointer_speed, (double)p->roll_max_deg,
                p->roll_hold ? "on" : "off");
        write_binding(p, "layer", out);
        for (size_t t = 0; t < TARGET_COUNT; t++)
            write_binding(p, g_targets[t].name, out);
        for (size_t t = 0; t < TARGET_COUNT; t++) {
            char key[HOST_NAME_MAX + sizeof(LAYER_PREFIX)];
            snprintf(key, sizeof(key), LAYER_PREFIX "%s", g_targets[t].name);
            write_binding(p, key, out);
        }
    }
    fprintf(out, "\n#[gestures]\n");
    for (uint32_t g = 0; g < HOST_GESTURE_COUNT; g++)
        fprintf(out, "#%s.peak = %g\n#%s.samples = %u\n#%s.hz = %g\n", g_gesture_names[g],
                (double)config->gestures[g].peak, g_gesture_names[g], config->gestures[g].samples, g_gesture_names[g],
                (double)config->gestures[g].hz);
    fprintf(out, "\n#[active]\n");
    for (uint32_t ch = 0; ch < HOST_CHANNELS; ch++) {
        const int a = config->active[ch];
        fprintf(out, "#%u = %s\n", ch + 1u, a >= 0 ? config->profiles[a].name : "default");
    }
}

uint32_t host_config_load(HostConfig* config, const char* path, FILE* report) {
    host_config_defaults(config);
    FILE* f = fopen(path, "r");
    if (!f && errno == ENOENT) {
        FILE* w = fopen(path, "wx");
        if (!w) {
            if (report)
                fprintf(report, "[input] cannot write the default bindings file (%s); defaults are used\n",
                        strerror(errno));
            return 1;
        }
        host_config_write(config, w);
        const bool ok = fclose(w) == 0;
        if (report)
            fprintf(report, ok ? "[input] wrote the default bindings file\n"
                               : "[input] writing the default bindings file failed; defaults are used\n");
        return ok ? 0 : 1;
    }
    if (!f) {
        if (report)
            fprintf(report, "[input] cannot read the bindings file (%s); defaults are used\n", strerror(errno));
        return 1;
    }
    char* text = malloc(CONFIG_FILE_MAX + 1u);
    if (!text) {
        fclose(f);
        return out_of_memory(report);
    }
    const size_t n = fread(text, 1, CONFIG_FILE_MAX + 1u, f);
    fclose(f);
    if (n > CONFIG_FILE_MAX) {
        free(text);
        if (report)
            fprintf(report, "[input] the bindings file is larger than 64 KiB; defaults are used\n");
        return 1;
    }
    text[n] = 0;
    const uint32_t problems = host_config_parse(config, text, report);
    free(text);
    return problems;
}

/** Parses "x/y" into two floats in [lo, hi]; false otherwise. */
static bool parse_pair(const char* text, float lo, float hi, float out[2]) {
    char buffer[64];
    if (strlen(text) >= sizeof(buffer))
        return false;
    snprintf(buffer, sizeof(buffer), "%s", text);
    char* slash = strchr(buffer, '/');
    if (!slash)
        return false;
    *slash = 0;
    return parse_float(buffer, lo, hi, &out[0]) && parse_float(slash + 1, lo, hi, &out[1]);
}

/** Parses one optional script item "retrace:name=value" into item; false when it is not valid. */
static bool parse_item(const char* token, HostScriptItem* item) {
    memset(item, 0, sizeof(*item));
    const char* colon = strchr(token, ':');
    if (!colon || colon == token || colon - token > 19)
        return false;
    uint64_t retrace = 0;
    for (const char* p = token; p < colon; p++) {
        if (*p < '0' || *p > '9')
            return false;
        retrace = retrace * 10u + (uint64_t)(*p - '0');
    }
    item->retrace = retrace;
    const char* eq = strchr(colon, '=');
    char name[16];
    const size_t len = (size_t)(eq - colon - 1);
    if (!len || len >= sizeof(name))
        return false;
    memcpy(name, colon + 1, len);
    name[len] = 0;
    const char* v = eq + 1;
    int i;
    if (strcmp(name, "ptr") == 0) {
        if (strcmp(v, "off") == 0) {
            item->kind = SI_POINTER_OFF;
            return true;
        }
        item->kind = SI_POINTER;
        return parse_pair(v, -SCRIPT_POS_LIMIT, SCRIPT_POS_LIMIT, item->v);
    }
    if (strcmp(name, "roll") == 0) {
        item->kind = SI_ROLL;
        return parse_float(v, -PI_F, PI_F, &item->v[0]);
    }
    if (strcmp(name, "pitch") == 0) {
        item->kind = SI_PITCH;
        return parse_float(v, -SCRIPT_PITCH_LIMIT, SCRIPT_PITCH_LIMIT, &item->v[0]);
    }
    if (strcmp(name, "stick") == 0 || strcmp(name, "lstick") == 0 || strcmp(name, "rstick") == 0) {
        item->kind = name[0] == 's' ? SI_STICK : name[0] == 'l' ? SI_LSTICK : SI_RSTICK;
        return parse_pair(v, -1.0f, 1.0f, item->v);
    }
    if (strcmp(name, "trig") == 0) {
        item->kind = SI_TRIGGERS;
        return parse_pair(v, 0.0f, 1.0f, item->v);
    }
    if (strcmp(name, "cbtn") == 0) {
        item->kind = SI_CLASSIC_BUTTONS;
        char* end = NULL;
        if (!isxdigit((unsigned char)*v))
            return false;
        errno = 0;
        const unsigned long mask = strtoul(v, &end, 16);
        item->u = (uint32_t)mask;
        return !errno && !*end && mask <= 0xFFFFul;
    }
    if (strcmp(name, "ext") == 0) {
        item->kind = SI_EXTENSION;
        if ((i = find_name(g_extension_names, 3, v)) < 0)
            return false;
        item->u = (uint32_t)i;
        return true;
    }
    if (strcmp(name, "gesture") == 0 || strcmp(name, "release") == 0) {
        item->kind = name[0] == 'g' ? SI_GESTURE : SI_RELEASE;
        if ((i = find_name(g_gesture_names, HOST_GESTURE_INPUTS, v)) < 0 || i == HOST_GESTURE_FLICK)
            return false;
        item->u = (uint32_t)i;
        return true;
    }
    return false;
}

bool host_script_parse(const char* text, HostScript* script) {
    memset(script, 0, sizeof(*script));
    if (!text || !strchr(text, '='))
        return pad_parse_script(text, &script->pad);
    const size_t size = strlen(text);
    if (size >= HOST_SCRIPT_TEXT_MAX)
        return false;
    char copy[HOST_SCRIPT_TEXT_MAX];
    char steps[HOST_SCRIPT_TEXT_MAX];
    memcpy(copy, text, size + 1u);
    steps[0] = 0;
    size_t steps_len = 0;
    const char* p = copy;
    while (true) {
        char* comma = strchr(p, ',');
        if (comma)
            *comma = 0;
        if (!*p)
            goto invalid;
        if (strchr(p, '=')) {
            if (script->item_count == HOST_SCRIPT_ITEMS_MAX)
                goto invalid;
            HostScriptItem* item = &script->items[script->item_count];
            if (!parse_item(p, item))
                goto invalid;
            if (script->item_count && item->retrace < script->items[script->item_count - 1u].retrace)
                goto invalid;
            script->item_count++;
        } else {
            steps_len +=
                (size_t)snprintf(steps + steps_len, sizeof(steps) - steps_len, "%s%s", steps_len ? "," : "", p);
        }
        if (!comma)
            break;
        p = comma + 1;
    }
    if (steps_len && !pad_parse_script(steps, &script->pad))
        goto invalid;
    return true;
invalid:
    memset(script, 0, sizeof(*script));
    return false;
}

uint32_t host_script_device(const HostScript* script, uint64_t retrace, uint32_t fallback) {
    uint32_t device = fallback;
    for (uint32_t i = 0; i < script->item_count && script->items[i].retrace <= retrace; i++)
        if (script->items[i].kind == SI_EXTENSION)
            device = script->items[i].u;
    return device;
}

void host_input_init(HostInput* input, const HostConfig* config) {
    memset(input, 0, sizeof(*input));
    if (config)
        input->config = *config;
    else
        host_config_defaults(&input->config);
}

/** Drops the mouse tilt's movement that waits for the next sample of a channel. */
static void clear_tilt(HostChannel* c) {
    memset(&c->tilt, 0, sizeof(c->tilt));
}

/** Levels the roll and the pitch of a channel, which are not held then, and drops the mouse tilt's movement. */
static void clear_hand(HostChannel* c) {
    memset(c->angles, 0, sizeof(c->angles));
    clear_tilt(c);
}

/** Returns whether the script drives channel. */
static bool scripted(const HostInput* input, uint32_t channel) {
    return input->script_valid && channel == 0;
}

bool host_input_set_script(HostInput* input, const char* text) {
    input->script_valid = text && host_script_parse(text, &input->script);
    if (input->script_valid)
        clear_tilt(&input->ch[0]);
    else
        memset(&input->script, 0, sizeof(input->script));
    return input->script_valid;
}

void host_input_set_live(HostInput* input, bool live) {
    input->live = live;
    if (!live)
        return;
    for (uint32_t ch = 0; ch < HOST_CHANNELS; ch++)
        clear_hand(&input->ch[ch]);
}

/** Returns a binding's value for profile p, and for a stick its pair in xy (y up). */
static float source_value(const HostInput* input, const HostProfile* p, const HostBind* b, float xy[2]) {
    xy[0] = xy[1] = 0;
    const HostPad* pad = &input->pads[p->pad];
    switch (b->source) {
    case SRC_KEY:
        for (uint32_t i = 0; i < input->key_count; i++)
            if (strcasecmp(input->keys_down[i], b->key) == 0)
                return 1.0f;
        return 0;
    case SRC_MOUSE:
        return input->mouse_buttons >> b->code & 1u ? 1.0f : 0;
    case SRC_PAD_BUTTON:
        return pad->connected && pad->buttons >> b->code & 1u ? 1.0f : 0;
    case SRC_PAD_STICK:
        if (!pad->connected)
            return 0;
        xy[0] = pad->axes[b->code ? HOST_PAD_RIGHTX : HOST_PAD_LEFTX];
        xy[1] = -pad->axes[b->code ? HOST_PAD_RIGHTY : HOST_PAD_LEFTY];
        return sqrtf(xy[0] * xy[0] + xy[1] * xy[1]);
    default:
        if (!pad->connected)
            return 0;
        return b->code == HOST_PAD_LEFTY || b->code == HOST_PAD_RIGHTY ? -pad->axes[b->code] : pad->axes[b->code];
    }
}

/** Returns whether two bindings read the same host input; a gamepad stick shares it with its two axes. */
static bool same_input(const HostBind* a, const HostBind* b) {
    if (a->source == b->source)
        return a->source == SRC_KEY ? strcasecmp(a->key, b->key) == 0 : a->code == b->code;
    if (a->source == SRC_PAD_STICK && b->source == SRC_PAD_AXIS)
        return b->code / 2u == a->code && b->code < HOST_PAD_LTRIGGER;
    if (b->source == SRC_PAD_STICK && a->source == SRC_PAD_AXIS)
        return a->code / 2u == b->code && a->code < HOST_PAD_LTRIGGER;
    return false;
}

/** Returns whether a target keeps the meaning of its press; sticks, turning axes and analog triggers do not. */
static bool target_latched(uint8_t kind) {
    return kind != TK_STICK && kind != TK_TURN_AXIS && kind != TK_TRIGGER;
}

/** Returns whether the layer input of profile p is held. */
static bool layer_held(const HostInput* input, const HostProfile* p) {
    float xy[2];
    return p->has_layer && source_value(input, p, &p->layer, xy) > BUTTON_ON;
}

/** Returns whether the host input of b has a layered binding in profile p. */
static bool has_layered(const HostProfile* p, const HostBind* b) {
    for (uint32_t i = 0; i < p->bind_count; i++)
        if (p->binds[i].layered && same_input(&p->binds[i], b))
            return true;
    return false;
}

/**
 * Returns whether binding b of profile p applies now: never for the layer input itself; a button keeps the side of the
 * layer it was pressed on; a stick or axis takes the layered binding while the layer is held, else the base one.
 */
static bool bind_active(const HostInput* input, const HostProfile* p, const HostBind* b) {
    if (p->has_layer && same_input(&p->layer, b))
        return false;
    if (target_latched(g_targets[b->target].kind))
        return b->layered == b->under_layer;
    const bool held = layer_held(input, p);
    return b->layered ? held : !(held && has_layered(p, b));
}

/** Restarts the sum of a flick's movement at the present time. */
static void restart_flick(const HostInput* input, HostFlick* f) {
    f->sum[0] = f->sum[1] = 0;
    f->since_us = input->clock_us;
}

/** Takes whether the flick input of a profile is held; a press starts a sum. */
static void hold_flick(const HostInput* input, HostFlick* f, bool held) {
    if (held && !f->held)
        restart_flick(input, f);
    f->held = held;
}

/** Returns whether an input holds the mouse pointer of profile p: its own flick or the mouse tilt of its channel. */
static bool mouse_held(const HostInput* input, const HostProfile* p) {
    return p->flick.held || input->ch[p->channel].mouse_held;
}

/** Holds the pointer the mouse has now for profile p, unless one is held already. */
static void hold_pointer(const HostInput* input, HostProfile* p) {
    if (p->hold.active)
        return;
    p->hold.active = true;
    p->hold.pointer =
        (HostMousePointer){input->mouse_on, {input->mouse_pos[0], input->mouse_pos[1]}, input->mouse_stamp};
}

/** Returns the direction of (x, y), y up, as a gesture: that of the larger axis, the vertical one when equal. */
static HostGesture direction_gesture(float x, float y) {
    if (fabsf(x) > fabsf(y))
        return x < 0 ? HOST_GESTURE_LEFT : HOST_GESTURE_RIGHT;
    return y < 0 ? HOST_GESTURE_PULL : HOST_GESTURE_PUSH;
}

/**
 * Adds a mouse movement of (dx, dy) picture heights, y down, to the flick of profile p while its input is held; far
 * enough, it asks for one gesture on the profile's channel. A script-driven channel takes none.
 */
static void move_flick(HostInput* input, HostProfile* p, float dx, float dy) {
    HostFlick* f = &p->flick;
    if (!f->held || f->spent)
        return;
    f->sum[0] += dx;
    f->sum[1] += dy;
    if (f->sum[0] * f->sum[0] + f->sum[1] * f->sum[1] < FLICK_DISTANCE * FLICK_DISTANCE)
        return;
    if (!scripted(input, p->channel))
        input->ch[p->channel].flicks |= 1u << direction_gesture(f->sum[0], -f->sum[1]);
    f->spent = true;
}

/** Ends the flicks' sums that ran out of time and, once the mouse has rested, the wait after a gesture. */
static void advance_flicks(HostInput* input) {
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++) {
        HostFlick* f = &input->config.profiles[pi].flick;
        if (f->spent ? input->clock_us - input->mouse_moved_us >= FLICK_REST_US
                     : input->clock_us - f->since_us >= FLICK_WINDOW_US) {
            f->spent = false;
            restart_flick(input, f);
        }
    }
}

/** Returns whether the device of a profile is there now. */
static bool profile_present(const HostInput* input, const HostProfile* p) {
    return p->device == HOST_DEVICE_KEYBOARD ? input->live : input->pads[p->pad].connected;
}

/** Notes a press of roll.center for the mouse tilt of a channel: only movement from now on can stop the return. */
static void settle_tilt(HostTilt* t) {
    t->settling = true;
    t->dropped[0] = t->dropped[1] = 0;
    for (uint32_t a = 0; a < HOST_ANGLES; a++)
        t->ways[a].fresh = false;
}

/** Holds the mouse pointers that the flicks and the mouse tilts of the profiles hold now. */
static void hold_pointers(HostInput* input) {
    bool flick[HOST_CHANNELS] = {false};
    bool tilt[HOST_CHANNELS] = {false};
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++) {
        const HostProfile* p = &input->config.profiles[pi];
        flick[p->channel] = flick[p->channel] || p->flick.held;
        tilt[p->channel] = tilt[p->channel] || p->tilt;
    }
    for (uint32_t ch = 0; ch < HOST_CHANNELS; ch++)
        input->ch[ch].mouse_held = tilt[ch] || (input->ch[ch].mouse_held && flick[ch]);
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++)
        if (mouse_held(input, &input->config.profiles[pi]))
            hold_pointer(input, &input->config.profiles[pi]);
}

/**
 * Notes every press and release of the bound buttons: at a press, whether it was made with the layer held and the input
 * has a layered binding; and whether the mouse flick and the mouse tilt of a keyboard and mouse profile are held.
 * Called after every device change, so the order of the layer and a button is kept.
 */
static void latch_presses(HostInput* input) {
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++) {
        HostProfile* p = &input->config.profiles[pi];
        const bool layer = layer_held(input, p);
        const bool mouse = input->live && p->device == HOST_DEVICE_KEYBOARD;
        bool flick = false;
        bool tilt = false;
        for (uint32_t i = 0; i < p->bind_count; i++) {
            HostBind* b = &p->binds[i];
            float xy[2];
            const Target* t = &g_targets[b->target];
            const bool down = source_value(input, p, b, xy) > BUTTON_ON;
            const bool pressed = down && !b->down;
            if (pressed)
                b->under_layer = layer && has_layered(p, b);
            b->down = down;
            if (!down || !bind_active(input, p, b))
                continue;
            flick = flick || (t->kind == TK_GESTURE && t->index == HOST_GESTURE_FLICK);
            tilt = tilt || t->kind == TK_TILT;
            if (pressed && t->kind == TK_TURN_CENTER && profile_present(input, p))
                settle_tilt(&input->ch[p->channel].tilt);
        }
        hold_flick(input, &p->flick, mouse && flick);
        p->tilt = mouse && tilt;
    }
    hold_pointers(input);
}

void host_input_key(HostInput* input, const char* name, bool down) {
    if (!name || !*name || strlen(name) >= HOST_NAME_MAX)
        return;
    uint32_t i = 0;
    while (i < input->key_count && strcasecmp(input->keys_down[i], name) != 0)
        i++;
    if (i == input->key_count) {
        if (!down || input->key_count == HOST_KEYS_DOWN_MAX)
            return;
        snprintf(input->keys_down[input->key_count++], HOST_NAME_MAX, "%s", name);
    } else {
        if (down)
            return;
        memmove(input->keys_down[i], input->keys_down[i + 1u],
                sizeof(input->keys_down[0]) * (input->key_count - i - 1u));
        input->key_count--;
    }
    latch_presses(input);
}

void host_input_mouse_button(HostInput* input, HostMouseButton button, bool down) {
    if (button >= HOST_MOUSE_BUTTON_COUNT)
        return;
    if (down)
        input->mouse_buttons |= 1u << button;
    else
        input->mouse_buttons &= ~(1u << button);
    latch_presses(input);
}

/** Returns whether a summed movement in picture heights is distance long, but for rounding. */
static bool reaches(const float sum[2], float distance) {
    return sqrtf(sum[0] * sum[0] + sum[1] * sum[1]) >= distance - DISTANCE_ROUNDING;
}

/** Forgets the mouse's movement so far. */
static void clear_mouse_sum(HostInput* input) {
    input->mouse_sum[0] = input->mouse_sum[1] = 0;
}

/**
 * Adds a mouse movement of (dx, dy) picture heights to the net movement, which starts anew TAKE_WINDOW_US after its
 * first part; far enough, the mouse takes the pointer.
 */
static void move_mouse(HostInput* input, float dx, float dy) {
    float* sum = input->mouse_sum;
    if (input->clock_us - input->mouse_since_us >= TAKE_WINDOW_US)
        clear_mouse_sum(input);
    if (sum[0] == 0 && sum[1] == 0)
        input->mouse_since_us = input->clock_us;
    sum[0] += dx;
    sum[1] += dy;
    if (!reaches(sum, TAKE_DISTANCE))
        return;
    input->mouse_stamp = ++input->stamp;
    clear_mouse_sum(input);
}

void host_input_mouse_move(HostInput* input, float x, float y, float left, float top, float width, float height) {
    const bool sized = width > 0 && height > 0;
    const bool moved = sized && input->mouse_known;
    const float dx = moved ? (x - input->mouse_at[0]) / height : 0;
    const float dy = moved ? (y - input->mouse_at[1]) / height : 0;
    bool held = false;
    input->mouse_on = sized && x >= left && x < left + width && y >= top && y < top + height;
    if (input->mouse_on) {
        input->mouse_pos[0] = (x - left) / width * 2.0f * POINTER_RANGE - POINTER_RANGE;
        input->mouse_pos[1] = (y - top) / height * 2.0f * POINTER_RANGE - POINTER_RANGE;
    }
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++) {
        HostProfile* p = &input->config.profiles[pi];
        p->hold.active = mouse_held(input, p);
        held = held || p->hold.active;
        if (moved)
            move_flick(input, p, dx, dy);
    }
    if (moved && !held)
        move_mouse(input, dx, dy);
    input->mouse_known = sized;
    if (!sized) {
        clear_mouse_sum(input);
        return;
    }
    input->mouse_at[0] = x;
    input->mouse_at[1] = y;
    input->mouse_moved_us = input->clock_us;
}

/** Returns whether profile p holds the mouse tilt on a connected channel that no script drives. */
static bool profile_tilts(const HostInput* input, const HostProfile* p) {
    return p->tilt && profile_present(input, p) && input->ch[p->channel].sampled && !scripted(input, p->channel);
}

/**
 * Adds a mouse movement in picture heights, x to the right and y down, to the mouse tilt of a channel. hold is whether
 * a profile that tilts has roll hold.
 */
static void add_tilt(HostTilt* t, float x, float y, bool hold) {
    if (t->settling) {
        t->dropped[0] += x;
        t->dropped[1] += y;
        if (!reaches(t->dropped, TILT_SETTLE_DISTANCE))
            return;
        t->settling = false;
    }
    const float ways[HOST_ANGLES] = {[HOST_ROLL] = x, [HOST_PITCH] = -y};
    for (uint32_t a = 0; a < HOST_ANGLES; a++) {
        if (ways[a] == 0)
            continue;
        t->ways[a].sum += ways[a];
        t->ways[a].hold = t->ways[a].hold || hold;
        t->ways[a].fresh = true;
    }
}

void host_input_mouse_way(HostInput* input, float dx, float dy, float picture_height) {
    if (!(picture_height > 0))
        return;
    const float x = dx / picture_height;
    const float y = dy / picture_height;
    if (!isfinite(x) || !isfinite(y))
        return;
    bool tilts[HOST_CHANNELS] = {false};
    bool holds[HOST_CHANNELS] = {false};
    bool flicks[HOST_CHANNELS] = {false};
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++) {
        const HostProfile* p = &input->config.profiles[pi];
        const bool tilting = profile_tilts(input, p);
        tilts[p->channel] = tilts[p->channel] || tilting;
        holds[p->channel] = holds[p->channel] || (tilting && p->roll_hold);
        flicks[p->channel] = flicks[p->channel] || p->flick.held;
    }
    for (uint32_t ch = 0; ch < HOST_CHANNELS; ch++)
        if (tilts[ch] && !flicks[ch])
            add_tilt(&input->ch[ch].tilt, x, y, holds[ch]);
}

bool host_input_tilting(const HostInput* input) {
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++)
        if (profile_tilts(input, &input->config.profiles[pi]))
            return true;
    return false;
}

/** Returns whether the pointer of a profile comes from a stick. */
static bool points_by_stick(const HostProfile* p) {
    return p->pointer == HOST_POINTER_RSTICK || p->pointer == HOST_POINTER_LSTICK;
}

/** Forgets the press of a binding. */
static void clear_press(HostBind* b) {
    b->down = b->under_layer = b->was_on = false;
}

/** Sets the run-time state of a profile to that of a start. */
static void clear_profile_state(HostProfile* p) {
    clear_press(&p->layer);
    for (uint32_t i = 0; i < p->bind_count; i++)
        clear_press(&p->binds[i]);
    p->stick_used = false;
    p->stick_pointer[0] = p->stick_pointer[1] = 0;
    p->stick_stamp = 0;
    memset(&p->flick, 0, sizeof(p->flick));
    p->tilt = false;
    memset(&p->hold, 0, sizeof(p->hold));
}

/** Forgets which gesture inputs of the live channels are held; one still held then counts as a press. */
static void clear_held_gestures(HostInput* input) {
    for (uint32_t ch = scripted(input, 0) ? 1u : 0u; ch < HOST_CHANNELS; ch++)
        for (uint32_t g = 0; g < HOST_GESTURE_INPUTS; g++)
            input->ch[ch].gestures[g].held = false;
}

/** The stick pointer of a profile, kept while its configuration is replaced. */
typedef struct KeptStick {
    bool used;
    float pos[2];
    uint64_t stamp;
} KeptStick;

void host_input_set_config(HostInput* input, const HostConfig* config) {
    KeptStick kept[HOST_PROFILES_MAX] = {0};
    for (uint32_t i = 0; i < config->profile_count; i++) {
        const int before = find_profile(&input->config, config->profiles[i].name);
        if (before < 0 || !points_by_stick(&config->profiles[i]) || !points_by_stick(&input->config.profiles[before]))
            continue;
        const HostProfile* p = &input->config.profiles[before];
        kept[i] = (KeptStick){p->stick_used, {p->stick_pointer[0], p->stick_pointer[1]}, p->stick_stamp};
    }
    input->config = *config;
    for (uint32_t i = 0; i < input->config.profile_count; i++) {
        HostProfile* p = &input->config.profiles[i];
        clear_profile_state(p);
        p->stick_used = kept[i].used;
        p->stick_pointer[0] = kept[i].pos[0];
        p->stick_pointer[1] = kept[i].pos[1];
        p->stick_stamp = kept[i].stamp;
    }
    for (uint32_t ch = 0; ch < HOST_CHANNELS; ch++)
        input->ch[ch].mouse_held = false;
    clear_held_gestures(input);
    latch_presses(input);
}

int32_t host_input_pad_slot(const HostInput* input, uint32_t id) {
    for (uint32_t i = 0; i < HOST_PADS; i++)
        if (input->pads[i].connected && input->pads[i].id == id)
            return (int32_t)i;
    return -1;
}

int32_t host_input_pad_added(HostInput* input, uint32_t id) {
    const int32_t existing = host_input_pad_slot(input, id);
    if (existing >= 0)
        return existing;
    for (uint32_t i = 0; i < HOST_PADS; i++) {
        if (!input->pads[i].connected) {
            memset(&input->pads[i], 0, sizeof(input->pads[i]));
            input->pads[i].connected = true;
            input->pads[i].id = id;
            return (int32_t)i;
        }
    }
    return -1;
}

void host_input_pad_removed(HostInput* input, uint32_t id) {
    const int32_t slot = host_input_pad_slot(input, id);
    if (slot < 0)
        return;
    memset(&input->pads[slot], 0, sizeof(input->pads[slot]));
    latch_presses(input);
}

void host_input_pad_button(HostInput* input, uint32_t id, HostPadButton button, bool down) {
    const int32_t slot = host_input_pad_slot(input, id);
    if (slot < 0 || button >= HOST_PAD_BUTTON_COUNT)
        return;
    if (down)
        input->pads[slot].buttons |= 1u << button;
    else
        input->pads[slot].buttons &= ~(1u << button);
    latch_presses(input);
}

void host_input_pad_axis(HostInput* input, uint32_t id, HostPadAxis axis, float value) {
    const int32_t slot = host_input_pad_slot(input, id);
    if (slot < 0 || axis >= HOST_PAD_AXIS_COUNT || !isfinite(value))
        return;
    const float lo = axis >= HOST_PAD_LTRIGGER ? 0.0f : -1.0f;
    input->pads[slot].axes[axis] = value < lo ? lo : value > 1.0f ? 1.0f : value;
    latch_presses(input);
}

/** Clears the push, pull, left and right of a disconnected channel: the running one, the ones asked for, the pause. */
static void clear_motion(HostChannel* c) {
    memset(&c->motion, 0, sizeof(c->motion));
    c->flicks = 0;
}

/** Ends what a disconnected channel has under way: its motions, its roll and pitch and the mouse tilt's movement. */
static void clear_disconnected(HostChannel* c) {
    clear_motion(c);
    clear_hand(c);
}

void host_input_advance(HostInput* input, float dt) {
    input->dt = dt > 0 && isfinite(dt) ? dt : 0;
    input->clock_us += (uint64_t)llround((double)input->dt * 1e6);
    advance_flicks(input);
    for (uint32_t ch = 0; ch < HOST_CHANNELS; ch++) {
        if (!input->ch[ch].sampled)
            clear_disconnected(&input->ch[ch]);
        input->ch[ch].sampled = false;
    }
}

/** Returns the active profile of channel, or -1 when no profile bound to it is present. */
static int active_profile(const HostInput* input, uint32_t channel) {
    const HostConfig* c = &input->config;
    const int named = c->active[channel];
    if (named >= 0 && (uint32_t)named < c->profile_count && c->profiles[named].channel == channel &&
        profile_present(input, &c->profiles[named]))
        return named;
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t i = 0; i < c->profile_count; i++) {
            const HostProfile* p = &c->profiles[i];
            const HostDeviceKind want = pass == 0 ? HOST_DEVICE_GAMEPAD : HOST_DEVICE_KEYBOARD;
            if (p->channel == channel && p->device == want && profile_present(input, p))
                return (int)i;
        }
    return -1;
}

bool host_input_presence(const HostInput* input, uint32_t channel, uint32_t* device_type) {
    if (channel >= HOST_CHANNELS)
        return false;
    const int a = active_profile(input, channel);
    if (a < 0)
        return false;
    if (device_type)
        *device_type = input->config.profiles[a].extension;
    return true;
}

/** Returns whether a part is presented by a channel showing device type. */
static bool part_presented(uint8_t part, uint32_t device_type) {
    return part == PART_REMOTE || (part == PART_NUNCHUK && device_type == KPAD_DEV_NUNCHUK) ||
           (part == PART_CLASSIC && device_type == KPAD_DEV_CLASSIC);
}

/** Returns whether binding b of profile p is a button that is down now on a channel showing device type. */
static bool button_down(const HostInput* input, const HostProfile* p, const HostBind* b, uint32_t device_type) {
    const Target* t = &g_targets[b->target];
    float xy[2];
    return t->kind == TK_BUTTON && part_presented(t->part, device_type) && bind_active(input, p, b) &&
           source_value(input, p, b, xy) > BUTTON_ON;
}

/** Returns the Classic L and R buttons the analog triggers press at full pull. */
static uint16_t trigger_buttons(float left, float right) {
    return (uint16_t)((left >= TRIGGER_FULL ? CLASSIC_L : 0u) | (right >= TRIGGER_FULL ? CLASSIC_R : 0u));
}

void host_input_buttons_now(const HostInput* input, uint32_t channel, uint16_t* buttons, uint16_t* classic) {
    *buttons = 0;
    *classic = 0;
    uint32_t device = 0;
    if (!host_input_presence(input, channel, &device))
        return;
    float triggers[2] = {0};
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++) {
        const HostProfile* p = &input->config.profiles[pi];
        if (p->channel != channel || !profile_present(input, p))
            continue;
        for (uint32_t i = 0; i < p->bind_count; i++) {
            const HostBind* b = &p->binds[i];
            const Target* t = &g_targets[b->target];
            if (t->kind == TK_TRIGGER && device == KPAD_DEV_CLASSIC && bind_active(input, p, b)) {
                float xy[2];
                const float v = source_value(input, p, b, xy);
                const float level = b->source == SRC_PAD_AXIS ? v : v > BUTTON_ON ? 1.0f : 0.0f;
                if (level > triggers[t->index])
                    triggers[t->index] = level;
            } else if (button_down(input, p, b, device)) {
                *(t->part == PART_CLASSIC ? classic : buttons) |= t->bit;
            }
        }
    }
    if (device == KPAD_DEV_CLASSIC)
        *classic |= trigger_buttons(triggers[0], triggers[1]);
}

const char* host_input_active_name(const HostInput* input, uint32_t channel) {
    if (channel >= HOST_CHANNELS)
        return NULL;
    const int a = active_profile(input, channel);
    return a < 0 ? NULL : input->config.profiles[a].name;
}

bool host_input_mouse_pointer(const HostInput* input, uint32_t channel) {
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++) {
        const HostProfile* p = &input->config.profiles[pi];
        if (p->channel == channel && p->pointer == HOST_POINTER_MOUSE && profile_present(input, p))
            return true;
    }
    return false;
}

void host_input_log_fallback(HostInput* input, FILE* out) {
    if (!input->live)
        return;
    for (uint32_t ch = 0; ch < HOST_CHANNELS; ch++) {
        const int named = input->config.active[ch];
        const bool absent = named >= 0 && (uint32_t)named < input->config.profile_count &&
                            input->config.profiles[named].channel == ch &&
                            !profile_present(input, &input->config.profiles[named]);
        if (absent && !input->ch[ch].named_absent && out)
            fprintf(out, "[input] ch%u: the named profile %s has no device; the default rule applies\n", ch,
                    input->config.profiles[named].name);
        input->ch[ch].named_absent = absent;
    }
}

/** Returns a half-sine impulse of n samples at step (0 outside). */
static float impulse(uint32_t step, uint32_t n) {
    return n && step < n ? sinf(PI_F * ((float)step + 0.5f) / (float)n) : 0.0f;
}

/** Returns the push waveform of n samples at step: an impulse, then half as much back; for one sample its peak. */
static float push_wave(uint32_t step, uint32_t n) {
    const uint32_t half = n > 1u ? n / 2u : 1u;
    return step < half ? impulse(step, half) : -0.5f * impulse(step - half, n - half);
}

/** Returns the gesture a shove makes with the Nunchuk stick at stick (y up). */
static HostGesture shove_gesture(const float stick[2]) {
    if (stick[0] * stick[0] + stick[1] * stick[1] < SHOVE_DEFLECTION * SHOVE_DEFLECTION)
        return HOST_GESTURE_PUSH;
    return direction_gesture(stick[0], stick[1]);
}

/** Counts a gesture that starts on a channel. */
static void count_gesture(HostChannel* c, HostGesture gesture) {
    c->gestures_fired++;
    c->fired_by[gesture]++;
}

/** Starts the push, pull, left or right gesture on a channel. */
static void start_motion(HostChannel* c, HostGesture gesture) {
    c->motion.running = true;
    c->motion.gesture = gesture;
    c->motion.step = 0;
    c->motion.pause = MOTION_INTERVAL;
    count_gesture(c, gesture);
}

/**
 * Runs push, pull, left and right of channel c for one sample: at most one at a time, their starts at least
 * MOTION_INTERVAL samples apart; the latest press that came too early starts as soon as it may.
 * pressed has a bit per gesture input pressed in this sample; of several the first of shove, push, pull, left, right
 * counts. Adds the waveform to the Remote's acceleration and, with a Nunchuk, to the Nunchuk's; returns whether one
 * ran.
 */
static bool run_motion(HostChannel* c, const HostGestureSetting* settings, uint32_t pressed, bool nunchuk,
                       KpadHostSample* out) {
    static const HostGesture order[] = {HOST_GESTURE_SHOVE, HOST_GESTURE_PUSH, HOST_GESTURE_PULL, HOST_GESTURE_LEFT,
                                        HOST_GESTURE_RIGHT};
    HostMotion* m = &c->motion;
    if (m->pause)
        m->pause--;
    if (m->waiting && !m->running && !m->pause) {
        m->waiting = false;
        start_motion(c, m->next);
    }
    for (uint32_t i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
        if (!(pressed >> order[i] & 1u))
            continue;
        const float centre[2] = {0, 0};
        const HostGesture gesture =
            order[i] == HOST_GESTURE_SHOVE ? shove_gesture(nunchuk ? out->stick : centre) : order[i];
        if (m->running || m->pause) {
            m->waiting = true;
            m->next = gesture;
        } else {
            start_motion(c, gesture);
        }
        break;
    }
    if (!m->running)
        return false;
    const HostGestureSetting* s = &settings[m->gesture];
    const uint32_t n = s->samples ? s->samples : 1u;
    const float w = push_wave(m->step, n);
    float sideways = 0;
    float forward = 0;
    if (m->gesture == HOST_GESTURE_PUSH || m->gesture == HOST_GESTURE_PULL) {
        forward = (m->gesture == HOST_GESTURE_PUSH ? 1.0f : -1.0f) * s->peak * w;
    } else {
        sideways = (m->gesture == HOST_GESTURE_RIGHT ? 1.0f : -1.0f) * s->peak * w;
        forward = SIDEWAYS_FORWARD * s->peak * w;
    }
    out->acc[0] += sideways;
    out->acc[2] += forward;
    if (nunchuk) {
        out->ext_acc[0] += sideways;
        out->ext_acc[2] += forward;
    }
    if (++m->step >= n)
        m->running = false;
    return true;
}

/** What the gestures of a sample do to the hand: the roll of a twist, and whether a push, pull, left or right ran. */
typedef struct GestureEffect {
    float twist;
    bool motion;
} GestureEffect;

/** Adds the Nunchuk shake at angle a of its turn to acc: strong at every moment, on all three axes. */
static void add_shake(float acc[3], float peak, float a) {
    acc[0] += peak * sinf(a);
    acc[1] += peak * (SHAKE_GRAVITY + SHAKE_GRAVITY_SWING * cosf(2.0f * a));
    acc[2] += SHAKE_FORWARD * peak * cosf(a);
}

/**
 * Runs the gestures of channel for one sample with the held state of each gesture binding: a one-shot gesture runs its
 * waveform once per press, the repeated motion and the Nunchuk shake run while held. nunchuk is whether the channel
 * presents one. Adds the waveforms to the accelerations of out, whose stick is set, and returns what they do to the
 * hand.
 */
static GestureEffect run_gestures(HostInput* input, uint32_t channel, const bool held[HOST_GESTURE_INPUTS],
                                  bool nunchuk, KpadHostSample* out) {
    HostChannel* c = &input->ch[channel];
    float* acc = out->acc;
    GestureEffect effect = {0};
    uint32_t pressed = c->flicks;
    c->flicks = 0;
    for (uint32_t g = 0; g < HOST_GESTURE_INPUTS; g++) {
        if (held[g] && !c->gestures[g].held)
            pressed |= 1u << g;
        c->gestures[g].held = held[g];
    }
    effect.motion = run_motion(c, input->config.gestures, pressed, nunchuk, out);
    for (uint32_t g = HOST_GESTURE_DOWN; g < HOST_GESTURE_COUNT; g++) {
        HostGestureRun* run = &c->gestures[g];
        const HostGestureSetting* s = &input->config.gestures[g];
        const bool continuous = g == HOST_GESTURE_REPEAT || g == HOST_GESTURE_SHAKE;
        if (pressed >> g & 1u) {
            run->running = true;
            run->step = 0;
            count_gesture(c, (HostGesture)g);
        }
        if (continuous && !held[g])
            run->running = false;
        if (!run->running)
            continue;
        const uint32_t n = s->samples ? s->samples : 1u;
        const float t = (float)run->step * input->dt;
        switch (g) {
        case HOST_GESTURE_DOWN:
            acc[1] += s->peak * impulse(run->step, n);
            break;
        case HOST_GESTURE_GRAB:
            acc[2] -= s->peak * impulse(run->step, n);
            break;
        case HOST_GESTURE_REPEAT:
            acc[1] += s->peak * sinf(2.0f * PI_F * s->hz * t);
            break;
        case HOST_GESTURE_SHAKE:
            if (nunchuk)
                add_shake(out->ext_acc, s->peak, 2.0f * PI_F * s->hz * t);
            break;
        case HOST_GESTURE_TWIST:
            effect.twist += s->peak * impulse(run->step, n);
            break;
        default:
            break;
        }
        run->step++;
        if (!continuous && run->step >= n)
            run->running = false;
    }
    return effect;
}

/** Sets out to the controller at rest: pointer off, acceleration (0, -1, 0) on the Remote and the Nunchuk, distance 1.
 */
static void rest_sample(KpadHostSample* out) {
    memset(out, 0, sizeof(*out));
    out->acc[1] = -1.0f;
    out->ext_acc[1] = -1.0f;
    out->dist = 1.0f;
}

/**
 * Sets the roll of out to r, that of roll and the twist of the gestures, and turns the Remote's resting gravity by r
 * and pitch p, positive with the front end raised: acc (sin r cos p, -cos r cos p, -sin p) plus what the gestures
 * added. While a push, pull, left or right runs the gravity stays that of a level Remote.
 */
static void apply_angles(KpadHostSample* out, float roll, float p, GestureEffect gestures) {
    const float r = roll + gestures.twist;
    out->roll = r;
    if (gestures.motion || (r == 0.0f && p == 0.0f))
        return;
    out->acc[0] += sinf(r) * cosf(p);
    out->acc[1] += 1.0f - cosf(r) * cosf(p);
    out->acc[2] -= sinf(p);
}

/** Returns degrees converted to radians. */
static float degrees_to_radians(float degrees) {
    return degrees * PI_F / 180.0f;
}

/** Clamps v to -1..1. */
static float unit(float v) {
    return v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v;
}

/**
 * What the present profiles of a channel ask of one angle in one sample: the sum of the sticks that set it; the sum of
 * the turning speeds, 1 that of a held binding; and whether a profile with roll hold takes part in the turning.
 */
typedef struct AngleRequest {
    float set;
    float turn;
    bool hold;
} AngleRequest;

/**
 * What the present profiles of a channel ask of its hand in one sample: the largest maximum in degrees; whether
 * roll.center was pressed; whether the mouse tilt is held; and what they ask of each angle.
 */
typedef struct HandRequest {
    float max_deg;
    bool center;
    bool tilting;
    AngleRequest angles[HOST_ANGLES];
} HandRequest;

/**
 * Returns the turning speed of a stick deflected by v, 1 that of a held binding: 0 inside the dead zone, then growing
 * with the square of the way from its edge to full deflection.
 */
static float turn_stick_speed(float v) {
    const float way = (fabsf(v) - TURN_SPEED_DEAD) / (1.0f - TURN_SPEED_DEAD);
    return way > 0 ? copysignf(way * way, v) : 0.0f;
}

/**
 * Returns whether the turning axis b of profile p, deflected by v, is under half of the other axis of its stick, which
 * turns the other angle now in a present profile of the channel.
 */
static bool is_minor_axis(const HostInput* input, const HostProfile* p, const HostBind* b, float v) {
    if (b->code >= HOST_PAD_LTRIGGER)
        return false;
    const float other = input->pads[p->pad].axes[b->code ^ 1u];
    if (fabsf(v) >= fabsf(other) / 2.0f)
        return false;
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++) {
        const HostProfile* q = &input->config.profiles[pi];
        if (q->channel != p->channel || q->pad != p->pad || !profile_present(input, q))
            continue;
        for (uint32_t i = 0; i < q->bind_count; i++) {
            const HostBind* o = &q->binds[i];
            if (g_targets[o->target].kind == TK_TURN_AXIS && o->code == (b->code ^ 1u) &&
                g_targets[o->target].index != g_targets[b->target].index && bind_active(input, q, o))
                return true;
        }
    }
    return false;
}

/** Adds what profile p asks of the hand to r. Called before the sample notes which bindings are on. */
static void add_hand_request(const HostInput* input, const HostProfile* p, HandRequest* r) {
    float turn[HOST_ANGLES] = {0};
    for (uint32_t i = 0; i < p->bind_count; i++) {
        const HostBind* b = &p->binds[i];
        const Target* t = &g_targets[b->target];
        if (!bind_active(input, p, b))
            continue;
        float xy[2];
        const float v = source_value(input, p, b, xy);
        const bool on = v > BUTTON_ON;
        if (t->kind == TK_TURN_CENTER)
            r->center = r->center || (on && !b->was_on);
        else if (t->kind == TK_TURN_DIR && on)
            turn[t->index] += t->bit ? 1.0f : -1.0f;
        else if (t->kind != TK_TURN_AXIS || is_minor_axis(input, p, b, v))
            continue;
        else if (p->roll_hold)
            turn[t->index] += turn_stick_speed(v);
        else
            r->angles[t->index].set += v;
    }
    r->max_deg = fmaxf(r->max_deg, p->roll_max_deg);
    r->tilting = r->tilting || p->tilt;
    for (uint32_t a = 0; a < HOST_ANGLES; a++) {
        r->angles[a].turn += turn[a];
        r->angles[a].hold = r->angles[a].hold || (p->roll_hold && turn[a] != 0.0f);
    }
}

/**
 * Moves one angle, at most max radians to either side, by what hand asks of it (r) and the mouse tilt's way for one
 * sample of dt seconds: a stick beyond its dead zone sets it, else the speeds and the way turn it, else it goes back to
 * 0 unless it is held or, not centering, waits for the mouse tilt to end. A way made before roll.center was pressed
 * does not stop the return.
 */
static void move_angle(HostAngle* angle, const HandRequest* hand, const AngleRequest* r, const HostTiltWay* way,
                       float max, float dt) {
    const bool tilted = way->sum != 0.0f && (way->fresh || !hand->center);
    if (hand->center)
        angle->state = HOST_ANGLE_CENTERING;
    if (fabsf(r->set) > TURN_AXIS_DEAD) {
        angle->value = unit(r->set) * max;
        angle->state = HOST_ANGLE_IDLE;
    } else {
        angle->value += degrees_to_radians(way->sum * TILT_DEG_PER_HEIGHT);
        if (r->turn != 0.0f || tilted) {
            angle->value += unit(r->turn) * TURN_RATE * dt;
            angle->state = (r->turn != 0.0f && r->hold) || (tilted && way->hold) ? HOST_ANGLE_HELD : HOST_ANGLE_IDLE;
        } else if (angle->state == HOST_ANGLE_CENTERING || (angle->state == HOST_ANGLE_IDLE && !hand->tilting)) {
            const float back = TURN_RETURN_RATE * dt;
            angle->value = fabsf(angle->value) <= back ? 0.0f : angle->value - copysignf(back, angle->value);
        }
    }
    angle->value = fmaxf(-max, fminf(max, angle->value));
    if (angle->state == HOST_ANGLE_CENTERING && angle->value == 0.0f)
        angle->state = HOST_ANGLE_IDLE;
}

/**
 * Moves the roll and the pitch of channel c by hand for one sample of dt seconds, each for itself, and takes the mouse
 * tilt's movement; the wait after roll.center ends with both returns.
 */
static void move_hand(HostChannel* c, const HandRequest* hand, float dt) {
    const float max_deg[HOST_ANGLES] = {[HOST_ROLL] = hand->max_deg,
                                        [HOST_PITCH] = fminf(hand->max_deg, PITCH_MAX_DEG)};
    bool centering = false;
    for (uint32_t a = 0; a < HOST_ANGLES; a++) {
        move_angle(&c->angles[a], hand, &hand->angles[a], &c->tilt.ways[a], degrees_to_radians(max_deg[a]), dt);
        centering = centering || c->angles[a].state == HOST_ANGLE_CENTERING;
    }
    memset(c->tilt.ways, 0, sizeof(c->tilt.ways));
    c->tilt.settling = c->tilt.settling && centering;
}

/** One pointer candidate: on screen or not, its position, when it last took the pointer and its filter. */
typedef struct PointerCandidate {
    bool on;
    float pos[2];
    uint64_t stamp;
    bool direct;
} PointerCandidate;

/** Returns whether the layer holds the stick pointer of p: it is held and the pointer stick has a layered binding. */
static bool pointer_held(const HostInput* input, const HostProfile* p) {
    if (!layer_held(input, p))
        return false;
    const HostBind stick = {.source = SRC_PAD_STICK, .code = p->pointer == HOST_POINTER_RSTICK};
    return points_by_stick(p) && has_layered(p, &stick);
}

/**
 * Moves a stick pointer of profile p by its stick for one sample, unless the layer holds it, and gives it through cand.
 * Returns false while the stick pointer is still unused: it is off until first pushed beyond the dead zone or
 * recentered.
 */
static bool stick_pointer(HostInput* input, HostProfile* p, PointerCandidate* cand) {
    const HostPad* pad = &input->pads[p->pad];
    const bool right = p->pointer == HOST_POINTER_RSTICK;
    const float vx = pad->axes[right ? HOST_PAD_RIGHTX : HOST_PAD_LEFTX];
    const float vy = pad->axes[right ? HOST_PAD_RIGHTY : HOST_PAD_LEFTY];
    if (!pointer_held(input, p) && sqrtf(vx * vx + vy * vy) > POINTER_STICK_DEAD) {
        const float step = p->pointer_speed * 2.0f * POINTER_RANGE * input->dt;
        p->stick_pointer[0] = unit(p->stick_pointer[0] + vx * step);
        p->stick_pointer[1] = unit(p->stick_pointer[1] + vy * step);
        p->stick_stamp = ++input->stamp;
        p->stick_used = true;
    }
    *cand = (PointerCandidate){true, {p->stick_pointer[0], p->stick_pointer[1]}, p->stick_stamp, p->direct};
    return p->stick_used;
}

/** What the present profiles of a channel give together in one sample, besides the buttons. */
typedef struct SampleMix {
    float sticks[STICKS][2];
    float triggers[2];
    bool held[HOST_GESTURE_INPUTS];
    HandRequest hand;
    PointerCandidate pointer;
    bool has_pointer;
} SampleMix;

/** Puts the stick pointer of profile p at the center and lets it take the pointer, unless the layer holds it. */
static void recenter_pointer(HostInput* input, HostProfile* p) {
    if (pointer_held(input, p))
        return;
    p->stick_pointer[0] = p->stick_pointer[1] = 0;
    p->stick_stamp = ++input->stamp;
    p->stick_used = true;
}

/** Adds binding b of profile p, whose input gives v and the stick position xy, to the buttons of out and to mix. */
static void add_binding(HostInput* input, HostProfile* p, const HostBind* b, float v, const float xy[2], SampleMix* mix,
                        KpadHostSample* out) {
    const Target* t = &g_targets[b->target];
    const bool on = v > BUTTON_ON;
    switch (t->kind) {
    case TK_BUTTON:
        if (on && t->part == PART_CLASSIC)
            out->classic_buttons |= t->bit;
        else if (on)
            out->buttons |= t->bit;
        break;
    case TK_STICK:
        mix->sticks[t->index][0] += xy[0];
        mix->sticks[t->index][1] += xy[1];
        break;
    case TK_STICK_DIR:
        if (on)
            mix->sticks[t->index][t->bit >= DIR_LEFT ? 0 : 1] += t->bit == DIR_UP || t->bit == DIR_RIGHT ? 1.0f : -1.0f;
        break;
    case TK_TRIGGER: {
        const float level = b->source == SRC_PAD_AXIS ? v : on ? 1.0f : 0.0f;
        if (level > mix->triggers[t->index])
            mix->triggers[t->index] = level;
        break;
    }
    case TK_GESTURE:
        mix->held[t->index] = mix->held[t->index] || on;
        break;
    case TK_RECENTER:
        if (on && !b->was_on)
            recenter_pointer(input, p);
        break;
    default:
        break;
    }
}

/**
 * Adds the bindings of profile p to the buttons of out and to mix, and notes which are on. A binding of a part device
 * does not present adds nothing and is counted as ignored when it goes on.
 */
static void add_bindings(HostInput* input, HostChannel* c, HostProfile* p, uint32_t device, SampleMix* mix,
                         KpadHostSample* out) {
    for (uint32_t i = 0; i < p->bind_count; i++) {
        HostBind* b = &p->binds[i];
        float xy[2];
        float v = source_value(input, p, b, xy);
        if (!bind_active(input, p, b))
            v = xy[0] = xy[1] = 0;
        const bool on = v > BUTTON_ON;
        if (part_presented(g_targets[b->target].part, device))
            add_binding(input, p, b, v, xy, mix, out);
        else if (on && !b->was_on)
            c->ignored++;
        b->was_on = on;
    }
}

/** Gives the pointer of profile p, from the mouse or a stick, through cand. Returns false when it has none. */
static bool profile_pointer(HostInput* input, HostProfile* p, PointerCandidate* cand) {
    if (p->pointer == HOST_POINTER_MOUSE) {
        const HostMousePointer* m = &p->hold.pointer;
        if (p->hold.active)
            *cand = (PointerCandidate){m->on, {m->pos[0], m->pos[1]}, m->stamp, p->direct};
        else
            *cand = (PointerCandidate){
                input->mouse_on, {input->mouse_pos[0], input->mouse_pos[1]}, input->mouse_stamp, p->direct};
        return true;
    }
    return points_by_stick(p) && stick_pointer(input, p, cand);
}

/** Keeps in mix the pointer that was taken last, that of profile p or the one so far; on a tie one on screen wins. */
static void add_pointer(HostInput* input, HostProfile* p, SampleMix* mix) {
    PointerCandidate cand = {false, {0, 0}, 0, false};
    if (!profile_pointer(input, p, &cand))
        return;
    const PointerCandidate* best = &mix->pointer;
    if (!mix->has_pointer || cand.stamp > best->stamp || (cand.stamp == best->stamp && cand.on && !best->on)) {
        mix->pointer = cand;
        mix->has_pointer = true;
    }
}

/** Writes the sticks, the triggers and the pointer of mix to out, for a channel that presents device. */
static void write_mix(const SampleMix* mix, uint32_t device, KpadHostSample* out) {
    out->stick[0] = unit(mix->sticks[STICK_NUNCHUK][0]);
    out->stick[1] = unit(mix->sticks[STICK_NUNCHUK][1]);
    for (uint32_t i = 0; i < 2u; i++) {
        const float trigger = mix->triggers[i];
        out->classic_left[i] = unit(mix->sticks[STICK_CLASSIC_LEFT][i]);
        out->classic_right[i] = unit(mix->sticks[STICK_CLASSIC_RIGHT][i]);
        out->classic_trigger[i] = trigger < 0 ? 0 : trigger > 1.0f ? 1.0f : trigger;
    }
    if (device == KPAD_DEV_CLASSIC)
        out->classic_buttons |= trigger_buttons(out->classic_trigger[0], out->classic_trigger[1]);
    if (mix->has_pointer && mix->pointer.on) {
        out->pointer = true;
        out->pos[0] = mix->pointer.pos[0];
        out->pos[1] = mix->pointer.pos[1];
        out->direct = mix->pointer.direct;
    }
}

void host_input_sample(HostInput* input, uint32_t channel, KpadHostSample* out) {
    rest_sample(out);
    if (channel >= HOST_CHANNELS)
        return;
    HostChannel* c = &input->ch[channel];
    c->samples++;
    c->sampled = true;
    uint32_t device = 0;
    if (!host_input_presence(input, channel, &device))
        clear_disconnected(c);
    SampleMix mix = {0};
    for (uint32_t pi = 0; pi < input->config.profile_count; pi++) {
        HostProfile* p = &input->config.profiles[pi];
        if (p->channel != channel || !profile_present(input, p))
            continue;
        add_hand_request(input, p, &mix.hand);
        add_bindings(input, c, p, device, &mix, out);
        add_pointer(input, p, &mix);
    }
    write_mix(&mix, device, out);
    move_hand(c, &mix.hand, input->dt);
    const GestureEffect gestures = run_gestures(input, channel, mix.held, device == KPAD_DEV_NUNCHUK, out);
    apply_angles(out, c->angles[HOST_ROLL].value, c->angles[HOST_PITCH].value, gestures);
    if (out->pointer)
        c->pointer_samples++;
}

void host_input_script_sample(HostInput* input, uint64_t retrace, uint16_t buttons, KpadHostSample* out) {
    rest_sample(out);
    out->buttons = buttons;
    const HostScript* s = &input->script;
    if (!input->script_valid)
        return;
    HostChannel* c = &input->ch[0];
    c->samples++;
    c->sampled = true;
    if (!s->item_count)
        return;
    bool held[HOST_GESTURE_INPUTS] = {false};
    float roll = 0;
    float pitch = 0;
    for (uint32_t i = 0; i < s->item_count && s->items[i].retrace <= retrace; i++) {
        const HostScriptItem* it = &s->items[i];
        switch (it->kind) {
        case SI_POINTER:
            out->pointer = true;
            out->pos[0] = it->v[0];
            out->pos[1] = it->v[1];
            break;
        case SI_POINTER_OFF:
            out->pointer = false;
            out->pos[0] = out->pos[1] = 0;
            break;
        case SI_ROLL:
            roll = it->v[0];
            break;
        case SI_PITCH:
            pitch = it->v[0];
            break;
        case SI_STICK:
            out->stick[0] = it->v[0];
            out->stick[1] = it->v[1];
            break;
        case SI_CLASSIC_BUTTONS:
            out->classic_buttons = (uint16_t)it->u;
            break;
        case SI_LSTICK:
            out->classic_left[0] = it->v[0];
            out->classic_left[1] = it->v[1];
            break;
        case SI_RSTICK:
            out->classic_right[0] = it->v[0];
            out->classic_right[1] = it->v[1];
            break;
        case SI_TRIGGERS:
            out->classic_trigger[0] = it->v[0];
            out->classic_trigger[1] = it->v[1];
            break;
        case SI_GESTURE:
            held[it->u] = true;
            break;
        case SI_RELEASE:
            held[it->u] = false;
            break;
        default:
            break;
        }
    }
    const bool nunchuk = host_script_device(s, retrace, KPAD_DEV_NUNCHUK) == KPAD_DEV_NUNCHUK;
    const GestureEffect gestures = run_gestures(input, 0, held, nunchuk, out);
    apply_angles(out, roll, pitch, gestures);
    if (out->pointer)
        c->pointer_samples++;
}

void host_input_script_seek(HostInput* input, uint64_t retrace) {
    if (!input->script_valid)
        return;
    HostChannel* c = &input->ch[0];
    const HostScript* s = &input->script;
    clear_motion(c);
    memset(c->gestures, 0, sizeof(c->gestures));
    for (uint32_t i = 0; i < s->item_count && s->items[i].retrace < retrace; i++)
        if (s->items[i].kind == SI_GESTURE || s->items[i].kind == SI_RELEASE)
            c->gestures[s->items[i].u].held = s->items[i].kind == SI_GESTURE;
    c->gestures[HOST_GESTURE_REPEAT].running = c->gestures[HOST_GESTURE_REPEAT].held;
    c->gestures[HOST_GESTURE_SHAKE].running = c->gestures[HOST_GESTURE_SHAKE].held;
}

void host_input_set_motor(HostInput* input, uint32_t channel, bool on) {
    if (channel < HOST_CHANNELS)
        input->ch[channel].motor = on;
}

bool host_input_pad_rumble(const HostInput* input, uint32_t slot) {
    if (slot >= HOST_PADS || !input->pads[slot].connected)
        return false;
    for (uint32_t ch = 0; ch < HOST_CHANNELS; ch++) {
        if (!input->ch[ch].motor)
            continue;
        for (uint32_t pi = 0; pi < input->config.profile_count; pi++) {
            const HostProfile* p = &input->config.profiles[pi];
            if (p->channel == ch && p->device == HOST_DEVICE_GAMEPAD && p->pad == slot && p->rumble)
                return true;
        }
    }
    return false;
}

void host_input_report(const HostInput* input, FILE* out) {
    for (uint32_t ch = 0; ch < HOST_CHANNELS; ch++) {
        const HostChannel* c = &input->ch[ch];
        if (!c->samples && !c->gestures_fired && !c->ignored)
            continue;
        fprintf(out, "input ch%u     : %llu host samples, %llu pointer-on, %llu gestures fired", ch,
                (unsigned long long)c->samples, (unsigned long long)c->pointer_samples,
                (unsigned long long)c->gestures_fired);
        const char* before = " (";
        for (uint32_t g = 0; g < HOST_GESTURE_COUNT; g++) {
            if (!c->fired_by[g])
                continue;
            fprintf(out, "%s%s %llu", before, g_gesture_names[g], (unsigned long long)c->fired_by[g]);
            before = ", ";
        }
        fprintf(out, "%s, %llu inputs ignored (bound to an extension not presented)\n", c->gestures_fired ? ")" : "",
                (unsigned long long)c->ignored);
    }
}
