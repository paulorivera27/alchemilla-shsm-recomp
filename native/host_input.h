// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_HOST_INPUT_H
#define THAWMERE_HOST_INPUT_H

#include "kpad_sample.h"
#include "pad_script.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HOST_CHANNELS 4u
#define HOST_PADS 4u
#define HOST_PROFILES_MAX 8u
#define HOST_BINDS_MAX 96u
#define HOST_NAME_MAX 32u
#define HOST_KEYS_DOWN_MAX 32u
#define HOST_SCRIPT_ITEMS_MAX 256u
#define HOST_SCRIPT_TEXT_MAX 8192u
#define HOST_DEVICE_DEFAULT 0xFFFFFFFFu

/**
 * The gestures of the host layer. Those before HOST_GESTURE_COUNT add a made-up waveform to the acceleration of the
 * Remote, the Nunchuk or both and have settings; push, pull, left and right move both. The others are inputs without
 * settings that choose one of these four: shove by the Nunchuk stick, flick (not in scripts) by a quick mouse movement.
 */
typedef enum HostGesture {
    HOST_GESTURE_PUSH,
    HOST_GESTURE_PULL,
    HOST_GESTURE_LEFT,
    HOST_GESTURE_RIGHT,
    HOST_GESTURE_DOWN,
    HOST_GESTURE_REPEAT,
    HOST_GESTURE_GRAB,
    HOST_GESTURE_SHAKE,
    HOST_GESTURE_TWIST,
    HOST_GESTURE_COUNT,
    HOST_GESTURE_SHOVE = HOST_GESTURE_COUNT,
    HOST_GESTURE_FLICK,
    HOST_GESTURE_INPUTS
} HostGesture;

/** The buttons of a gamepad, by position. */
typedef enum HostPadButton {
    HOST_PAD_SOUTH,
    HOST_PAD_EAST,
    HOST_PAD_WEST,
    HOST_PAD_NORTH,
    HOST_PAD_BACK,
    HOST_PAD_GUIDE,
    HOST_PAD_START,
    HOST_PAD_LSTICK,
    HOST_PAD_RSTICK,
    HOST_PAD_LSHOULDER,
    HOST_PAD_RSHOULDER,
    HOST_PAD_DPUP,
    HOST_PAD_DPDOWN,
    HOST_PAD_DPLEFT,
    HOST_PAD_DPRIGHT,
    HOST_PAD_BUTTON_COUNT
} HostPadButton;

/** The axes of a gamepad: sticks -1..1 with x to the right and y downwards, triggers 0..1. */
typedef enum HostPadAxis {
    HOST_PAD_LEFTX,
    HOST_PAD_LEFTY,
    HOST_PAD_RIGHTX,
    HOST_PAD_RIGHTY,
    HOST_PAD_LTRIGGER,
    HOST_PAD_RTRIGGER,
    HOST_PAD_AXIS_COUNT
} HostPadAxis;

/** The mouse buttons. */
typedef enum HostMouseButton {
    HOST_MOUSE_LEFT,
    HOST_MOUSE_RIGHT,
    HOST_MOUSE_MIDDLE,
    HOST_MOUSE_X1,
    HOST_MOUSE_X2,
    HOST_MOUSE_BUTTON_COUNT
} HostMouseButton;

/** The device kind of a profile. */
typedef enum HostDeviceKind { HOST_DEVICE_KEYBOARD, HOST_DEVICE_GAMEPAD } HostDeviceKind;

/** Where a profile's pointer comes from. */
typedef enum HostPointerSource {
    HOST_POINTER_MOUSE,
    HOST_POINTER_RSTICK,
    HOST_POINTER_LSTICK,
    HOST_POINTER_NONE
} HostPointerSource;

/**
 * One host input bound to a target: a key (by name), a mouse button, a gamepad button, stick or axis. A layered binding
 * applies under the gesture layer. down and under_layer hold the state of the input's last press: whether it is down,
 * and whether it was pressed with the layer held while it has a layered binding.
 */
typedef struct HostBind {
    uint8_t target;
    uint8_t source;
    uint8_t code;
    bool layered;
    bool down;
    bool under_layer;
    bool was_on;
    char key[HOST_NAME_MAX];
} HostBind;

/** A held mouse pointer: on the picture or not, the position there and when the mouse last took the pointer. */
typedef struct HostMousePointer {
    bool on;
    float pos[2];
    uint64_t stamp;
} HostMousePointer;

/**
 * The pointer a flick or the mouse tilt holds. While active, pointer replaces the mouse's own; it outlasts the inputs
 * until the next mouse event.
 */
typedef struct HostPointerHold {
    bool active;
    HostMousePointer pointer;
} HostPointerHold;

/**
 * The mouse flick of a profile. sum is the movement in picture heights since since_us; spent marks a gesture made,
 * after which movement is ignored until the mouse has rested.
 */
typedef struct HostFlick {
    bool held;
    bool spent;
    float sum[2];
    uint64_t since_us;
} HostFlick;

/**
 * A profile of the bindings file (6.3) and its run-time state. roll_max_deg bounds the roll and the pitch, which never
 * passes 90 degrees; roll_hold keeps both angles where they were left; tilt says that the mouse tilt input is held.
 */
typedef struct HostProfile {
    char name[HOST_NAME_MAX];
    HostDeviceKind device;
    uint32_t channel;
    uint32_t pad;
    uint32_t extension;
    HostPointerSource pointer;
    bool direct;
    bool rumble;
    float pointer_speed;
    float roll_max_deg;
    bool roll_hold;
    bool has_layer;
    HostBind layer;
    HostBind binds[HOST_BINDS_MAX];
    uint32_t bind_count;
    bool stick_used;
    float stick_pointer[2];
    uint64_t stick_stamp;
    HostFlick flick;
    bool tilt;
    HostPointerHold hold;
} HostProfile;

/** The settings of one gesture: peak (g, radians for twist), duration in samples and frequency in Hz. */
typedef struct HostGestureSetting {
    float peak;
    uint32_t samples;
    float hz;
} HostGestureSetting;

/** Everything the bindings file sets. */
typedef struct HostConfig {
    HostProfile profiles[HOST_PROFILES_MAX];
    uint32_t profile_count;
    int32_t active[HOST_CHANNELS];
    HostGestureSetting gestures[HOST_GESTURE_COUNT];
} HostConfig;

/** One optional item of a script: from retrace on, kind with its values. */
typedef struct HostScriptItem {
    uint64_t retrace;
    uint32_t kind;
    float v[2];
    uint32_t u;
} HostScriptItem;

/** A parsed script: the button steps (pad_script syntax) and the optional items in retrace order. */
typedef struct HostScript {
    PadScript pad;
    HostScriptItem items[HOST_SCRIPT_ITEMS_MAX];
    uint32_t item_count;
} HostScript;

/** A gesture's run on one channel. */
typedef struct HostGestureRun {
    bool held;
    bool running;
    uint32_t step;
} HostGestureRun;

/**
 * The push, pull, left or right that runs on a channel. pause counts down the samples until the next one may start;
 * waiting marks the latest one pressed too early (next), which starts as soon as it may.
 */
typedef struct HostMotion {
    bool running;
    HostGesture gesture;
    uint32_t step;
    uint32_t pause;
    bool waiting;
    HostGesture next;
} HostMotion;

/** A gamepad slot: the n-th connected gamepad. */
typedef struct HostPad {
    bool connected;
    uint32_t id;
    uint32_t buttons;
    float axes[HOST_PAD_AXIS_COUNT];
} HostPad;

/** The two angles of the hand: the roll, and the pitch, positive with the front end of the Remote raised. */
typedef enum HostHandAngle { HOST_ROLL, HOST_PITCH, HOST_ANGLES } HostHandAngle;

/** What an angle does when nothing turns it: go back to 0, stay, or go back to 0 because roll.center was pressed. */
typedef enum HostAngleState { HOST_ANGLE_IDLE, HOST_ANGLE_HELD, HOST_ANGLE_CENTERING } HostAngleState;

/** An angle of the bindings, sticks and mouse tilt in radians. */
typedef struct HostAngle {
    float value;
    HostAngleState state;
} HostAngle;

/**
 * The mouse tilt's movement on one angle since the last sample, in picture heights. hold says that a profile with roll
 * hold took part; fresh, that some of it came after the last press of roll.center.
 */
typedef struct HostTiltWay {
    float sum;
    bool hold;
    bool fresh;
} HostTiltWay;

/**
 * The mouse tilt of a channel. While settling, after a press of roll.center, movement only adds to dropped, until that
 * is long enough.
 */
typedef struct HostTilt {
    HostTiltWay ways[HOST_ANGLES];
    bool settling;
    float dropped[2];
} HostTilt;

/**
 * The run-time state of one channel. angles and tilt turn the hand. mouse_held says that the mouse tilt holds the mouse
 * pointer of every profile; a flick held with it keeps that up after its release. flicks holds a bit per gesture the
 * mouse flick asked for since the last sample; sampled says that the channel was sampled in this period, which only a
 * connected one is.
 */
typedef struct HostChannel {
    HostAngle angles[HOST_ANGLES];
    HostTilt tilt;
    bool mouse_held;
    HostGestureRun gestures[HOST_GESTURE_INPUTS];
    HostMotion motion;
    uint32_t flicks;
    bool sampled;
    bool motor;
    uint64_t gestures_fired;
    uint64_t fired_by[HOST_GESTURE_COUNT];
    uint64_t ignored;
    uint64_t samples;
    uint64_t pointer_samples;
    bool named_absent;
} HostChannel;

/**
 * The host input layer: configuration, device state, the script and every channel. mouse_stamp is when the mouse last
 * took the pointer by a real movement; mouse_sum is its net movement in picture heights since mouse_since_us.
 */
typedef struct HostInput {
    HostConfig config;
    bool live;
    char keys_down[HOST_KEYS_DOWN_MAX][HOST_NAME_MAX];
    uint32_t key_count;
    uint32_t mouse_buttons;
    bool mouse_on;
    float mouse_pos[2];
    uint64_t mouse_stamp;
    bool mouse_known;
    float mouse_at[2];
    uint64_t mouse_moved_us;
    float mouse_sum[2];
    uint64_t mouse_since_us;
    uint64_t clock_us;
    uint64_t stamp;
    HostPad pads[HOST_PADS];
    HostChannel ch[HOST_CHANNELS];
    HostScript script;
    bool script_valid;
    float dt;
} HostInput;

/** Returns the generic name of a gesture (gesture_push style without the prefix: "push"). */
const char* host_gesture_name(HostGesture gesture);

/** Returns the name of a mouse button as the bindings file takes it after "mouse:", "?" when button is out of range. */
const char* host_mouse_button_name(HostMouseButton button);

/**
 * Fills config with the defaults: a keyboard and mouse profile and a gamepad profile with a gesture layer, both on
 * channel 1 and both presenting a Wii Remote with a Nunchuk.
 */
void host_config_defaults(HostConfig* config);

/**
 * Parses the bindings file text into config, starting from the defaults. Of several valid lines for one target the last
 * counts. An invalid line is reported once on report (when not NULL) with its line number and reason, and is ignored as
 * a whole: it changes nothing, so its target keeps what an earlier valid line gave it. A line of 512 characters or more
 * is invalid; the lines under a refused section header are ignored without a report. A gamepad profile that selects the
 * Classic Controller writes one line saying the game does not support it, which is not counted. When memory runs out
 * that is reported and the defaults are kept. Returns the number of problems reported.
 */
uint32_t host_config_parse(HostConfig* config, const char* text, FILE* report);

/**
 * Writes config as a bindings file to out with every section header and setting commented out ('#' with no blank after
 * it; lines of prose start with "# "), so that reading the file back changes nothing.
 */
void host_config_write(const HostConfig* config, FILE* out);

/**
 * Writes into out the host inputs of profile bound to key, separated by ", " as the bindings file takes them: a target
 * name, "layer.<target>" for its layered binding or "layer" for the layer input. Returns false, with out empty, when
 * there are none.
 */
bool host_binding_text(const HostProfile* profile, const char* key, char* out, size_t size);

/**
 * Loads the bindings file at path into config; when it does not exist, writes the defaults there first (the folder
 * must exist). A file that cannot be read or written is reported and the defaults are used. Returns the number of
 * problems reported.
 */
uint32_t host_config_load(HostConfig* config, const char* path, FILE* report);

/**
 * Parses a script: the button steps of pad_parse_script, unchanged, and optional items "retrace:name=value" mixed in
 * (README). A text without '=' is parsed by pad_parse_script alone. Returns false and leaves script empty for an
 * invalid text.
 */
bool host_script_parse(const char* text, HostScript* script);

/**
 * Returns the device type the script presents at retrace: that of its last extension item at or before retrace,
 * fallback before any.
 */
uint32_t host_script_device(const HostScript* script, uint64_t retrace, uint32_t fallback);

/** Resets input to no devices, no script and config. */
void host_input_init(HostInput* input, const HostConfig* config);

/**
 * Replaces the whole configuration while the game runs, from the next sample on; config must not be NULL, and its
 * run-time state is ignored. The devices, the script, the clock and the channels' state stay, and so does the stick
 * pointer of a profile that has the same name and a stick as its pointer source in both configurations. Everything else
 * of a profile starts anew: a flick and the mouse tilt end, and an input held now counts as pressed now. Release every
 * input first.
 */
void host_input_set_config(HostInput* input, const HostConfig* config);

/** Sets the script that drives channel 1 (index 0); NULL or an invalid text clears it. Returns whether it is valid. */
bool host_input_set_script(HostInput* input, const char* text);

/**
 * Marks whether live devices exist (the window mode); without, keyboard and mouse profiles are never present. Levels
 * the roll and pitch of every channel and drops the mouse tilt's waiting movement when live is set.
 */
void host_input_set_live(HostInput* input, bool live);

/** A key went down or up; name is the host's key name (case does not matter). */
void host_input_key(HostInput* input, const char* name, bool down);

/** A mouse button went down or up. */
void host_input_mouse_button(HostInput* input, HostMouseButton button, bool down);

/**
 * The mouse moved to (x, y) in window units; the game picture is the rectangle at (left, top) of size width x height.
 * Inside it the pointer is on, mapped linearly to -1..1 on both axes (x to the right, y downwards); outside it is off.
 * A picture without a size means that the mouse left the window: the pointer is off, and the way to the position of the
 * next call is no movement. Position and state follow every call, but the mouse takes the pointer from a stick only by
 * a net movement of 0.05 picture heights within 0.25 s, outside the picture too; a movement with a flick or the mouse
 * tilt held does not count.
 */
void host_input_mouse_move(HostInput* input, float x, float y, float left, float top, float width, float height);

/**
 * The mouse moved by (dx, dy), x to the right and y downwards, with the game picture picture_height high in the same
 * unit. Call it for every mouse movement, after host_input_mouse_move. While the mouse tilt is held on a connected
 * channel that no script drives, the way turns that channel's roll and pitch with the next sample, 225 degrees per
 * picture height; a held flick on the channel takes it instead. A height that is not positive or a way that is not
 * finite is ignored.
 */
void host_input_mouse_way(HostInput* input, float dx, float dy, float picture_height);

/**
 * Returns whether a present keyboard and mouse profile holds the mouse tilt on a connected channel that no script
 * drives. A channel counts as connected once it is sampled in the present period.
 */
bool host_input_tilting(const HostInput* input);

/** A gamepad with the host's id was connected; it takes the lowest free slot. Returns the slot or -1 when full. */
int32_t host_input_pad_added(HostInput* input, uint32_t id);

/** The gamepad with id was disconnected. */
void host_input_pad_removed(HostInput* input, uint32_t id);

/** A button of the gamepad with id went down or up. */
void host_input_pad_button(HostInput* input, uint32_t id, HostPadButton button, bool down);

/** An axis of the gamepad with id moved (sticks -1..1 with y downwards, triggers 0..1). */
void host_input_pad_axis(HostInput* input, uint32_t id, HostPadAxis axis, float value);

/**
 * Starts a sampling period of dt seconds; call once per period before the channels are sampled. The clock of the
 * mouse's movements runs by dt. A channel not sampled in the period before was disconnected: its running and waiting
 * push, pull, left or right end, the next one may start at once, its roll and pitch are 0 and the mouse tilt's waiting
 * movement is dropped.
 */
void host_input_advance(HostInput* input, float dt);

/**
 * Returns whether a live device presents a controller on channel, and through device_type its device type (that of the
 * active profile, 6.2). Changes nothing.
 */
bool host_input_presence(const HostInput* input, uint32_t channel, uint32_t* device_type);

/**
 * Gives the buttons the live devices of channel hold now: through buttons the Wii Remote's and, with a Nunchuk
 * presented, C and Z; through classic the Classic Controller's when it is presented, else 0. Changes nothing.
 */
void host_input_buttons_now(const HostInput* input, uint32_t channel, uint16_t* buttons, uint16_t* classic);

/** Returns the name of channel's active profile (6.2), or NULL when no profile bound to it is present. */
const char* host_input_active_name(const HostInput* input, uint32_t channel);

/** Returns whether the mouse is the pointer source of a present profile bound to channel. */
bool host_input_mouse_pointer(const HostInput* input, uint32_t channel);

/**
 * For each channel whose named active profile has no device, writes one line to out each time that begins (the default
 * rule applies meanwhile). Call once per period; does nothing without live devices.
 */
void host_input_log_fallback(HostInput* input, FILE* out);

/** Fills out with the live sample of channel for this period (device type set by the caller) and advances it. */
void host_input_sample(HostInput* input, uint32_t channel, KpadHostSample* out);

/**
 * Fills out with the script's sample at retrace, with buttons as the held buttons: the controller at rest (pointer off,
 * acceleration (0, -1, 0), distance 1) changed by the script's optional items, and advances the channel's gestures.
 */
void host_input_script_sample(HostInput* input, uint64_t retrace, uint16_t buttons, KpadHostSample* out);

/**
 * Moves the script to retrace as if it had been followed until then: its gestures of earlier retraces are held or
 * released without running now, and those of retrace and later start in time. Does nothing without a script.
 */
void host_input_script_seek(HostInput* input, uint64_t retrace);

/** Sets whether the motor of channel runs. */
void host_input_set_motor(HostInput* input, uint32_t channel, bool on);

/**
 * Returns whether the gamepad in slot should rumble: the motor of a channel runs and a profile bound to the channel
 * that uses this gamepad has rumble on.
 */
bool host_input_pad_rumble(const HostInput* input, uint32_t slot);

/** Returns the slot of the gamepad with id, or -1. */
int32_t host_input_pad_slot(const HostInput* input, uint32_t id);

/** Prints the host input report lines for every channel that was sampled. */
void host_input_report(const HostInput* input, FILE* out);

#ifdef __cplusplus
}
#endif

#endif
