// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_WPAD_H
#define THAWMERE_WPAD_H

#include "core/cpu.h"
#include "pad.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WPAD_CHANNELS 4u
#define WPAD_RAW_MAX 0x36u
#define WPAD_CORE_SIZE 0x2Au
#define WPAD_NUNCHUK_SIZE 0x32u
#define WPAD_CLASSIC_SIZE 0x36u
#define WPAD_OBJECTS 4u

#define WPAD_OK 0
#define WPAD_NO_CONTROLLER (-1)
#define WPAD_BUSY (-2)
#define WPAD_INVALID (-4)

#define WPAD_DEV_CORE 0u
#define WPAD_DEV_NUNCHUK 1u
#define WPAD_DEV_CLASSIC 2u
#define WPAD_DEV_NONE 253u

/** One object seen by the pointer camera, in camera pixels; size 0 means no object. */
typedef struct WpadObject {
    s16 x;
    s16 y;
    u16 size;
    u8 id;
} WpadObject;

/** The raw state a sample is built from, in raw units (acceleration counts, camera pixels, stick counts). */
typedef struct WpadRaw {
    u16 buttons;
    s16 acc[3];
    WpadObject objects[WPAD_OBJECTS];
    s8 error;
    s16 ext_acc[3];
    s8 stick[2];
    u16 classic_buttons;
    s16 classic_left[2];
    s16 classic_right[2];
    u8 classic_trigger[2];
} WpadRaw;

/**
 * Returns true when the native WPAD measuring build is requested: THAWMERE_WPAD_STAGE1=1. Unset, empty or 0 is off;
 * any other value is reported on stderr at each call and off is used.
 */
bool wpad_stage1_requested(void);

/**
 * Reports on stderr each measuring-build setting (THAWMERE_WPAD_LOG, _RATE, _STATUS, _DEVICE, _REST,
 * THAWMERE_KPAD_LOG, _DUMP, THAWMERE_KPADPROBE) that is set to a non-empty value while the measuring build is off;
 * returns how many were reported. Each is ignored then.
 */
u32 wpad_report_ignored_settings(void);

/**
 * Parses text as a decimal number from lo to hi into out: digits only, no blanks, no sign, at most nine digits.
 * Returns false, leaving out unchanged, for anything else.
 */
bool wpad_parse_unsigned(const char* text, u32 lo, u32 hi, u32* out);

/**
 * Parses text as three comma-separated decimal integers, each with an optional leading '-' and an absolute value
 * below 512, into out: no blanks, no '+', nothing after the third. Returns false, leaving out unchanged, otherwise.
 */
bool wpad_parse_rest(const char* text, s16 out[3]);

/**
 * Replaces the WPAD entry points and the Balance Board placeholders by name with native code, and watches the
 * game's KPAD connect-callback registration so that a valid script (THAWMERE_PAD syntax, text may be NULL) connects
 * channel 0 when the game's first channel-0 registration of a function returns, with the device type of
 * THAWMERE_WPAD_DEVICE (a Nunchuk attached by default). Returns false, hooking nothing, when a name is missing from
 * the map or already has a handler.
 */
bool wpad_hooks_init(const SymMap* map, const char* script_text);

/** Returns true once wpad_hooks_init succeeded. */
bool wpad_active(void);

/**
 * Returns through the two pointers how many sampling callbacks and how many callbacks of channel requests the full
 * event queue refused since wpad_hooks_init. Callbacks of requests bound to no channel and connect and extension
 * callbacks are not counted.
 */
void wpad_callbacks_lost(u64* sampling, u64* requests);

/**
 * One period of the sampling clock: makes a raw sample for every connected channel and queues its sampling
 * callback. Returns the next period in timebase ticks.
 */
u64 wpad_sample_tick(CPUState* cpu);

/**
 * Called at each signalled retrace: completes every request queued since the previous retrace and queues its
 * callback. The retrace number is not used.
 */
void wpad_retrace(u64 retrace);

/** Returns the number of timebase ticks between samples for the configured rate. */
u64 wpad_sample_period(void);

/**
 * Connects or disconnects channel with device type, queueing the registered connect callback with (channel, 0) or
 * (channel, -1). A connect of a connected channel changes only the device type and queues the extension callback
 * with (channel, device type). A disconnect first does what wpad_force_connected does.
 */
void wpad_set_connected(u32 channel, bool connected, u32 device_type);

/**
 * Changes channel's state as wpad_set_connected does, without queueing any callback. A disconnect turns the pointer,
 * speaker and motor off, drops the channel's pending requests and removes its queued sampling and request callbacks.
 */
void wpad_force_connected(u32 channel, bool connected, u32 device_type);

/** Returns the guest function registered for channel's sampling, connect or extension callback (0 for none). */
u32 wpad_sampling_callback(u32 channel);
u32 wpad_connect_callback(u32 channel);
u32 wpad_extension_callback(u32 channel);

/** Sets the raw state samples of channel are built from until it is cleared; NULL returns to the script. */
void wpad_set_raw(u32 channel, const WpadRaw* raw);

/** Builds channel's raw sample from its current state and stores it as the latest sample. */
void wpad_store_sample(u32 channel);

/** Encodes raw as the big-endian record of the given data format into out; returns the record's public size. */
u32 wpad_encode(const WpadRaw* raw, u32 device_type, u32 format, u8* out);

/**
 * Sets the number of bytes WPADRead copies: size 0 uses the public size of the channel's data format; error_size 0
 * copies a sample with a non-zero error byte with the core record's size, otherwise with that many bytes. Each is
 * capped at the format's public size. For measurements with the game's KPAD.
 */
void wpad_set_copy_sizes(u32 size, u32 error_size);

/**
 * Completes the oldest pending request now, without waiting for the retrace, and returns its callback through the
 * three pointers (argc 2); a request whose completion calls nothing back is completed and skipped. Returns false when
 * no request with a callback is pending. For running callbacks synchronously in measurements.
 */
bool wpad_take_reply(u32* fn, u32* args, u32* argc);

/** Copies the raw state the script controller of channel is built from (rest acceleration, buttons) into out. */
void wpad_script_raw(u32 channel, WpadRaw* out);

/** Returns channel's data format and the pointer command in effect through the two pointers. */
void wpad_channel_state(u32 channel, u32* format, u32* dpd_command);

/** Prints the native WPAD report; nothing when it is off. */
void wpad_report(void);

#ifdef __cplusplus
}
#endif

#endif
