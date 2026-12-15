// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_KPAD_H
#define THAWMERE_KPAD_H

#include "kpad_tuning.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KPAD_CHANNELS 4u
#define KPAD_RECORD_SIZE 0xB0u
#define KPAD_QUEUE_DEPTH 16u
#define KPAD_RING 64u
#define KPAD_REVISE_VALUES_MAX 8u

#define KPAD_DEV_CORE 0u
#define KPAD_DEV_NUNCHUK 1u
#define KPAD_DEV_CLASSIC 2u

#define KPAD_ERROR_FORMAT (-4)

/**
 * The host state of one sample of a channel, in host units: buttons (Wii Remote bits, Nunchuk C and Z included),
 * the pointer (on screen or not, position in pos units, passed straight through when direct), roll angle in radians,
 * distance, Remote and Nunchuk acceleration in g on KPAD's axes, Nunchuk stick (-1..1), Classic Controller buttons,
 * sticks (-1..1) and triggers (0..1), the device type of the channel and the sample's error (0, or -2 while busy).
 */
typedef struct KpadHostSample {
    uint32_t device_type;
    uint16_t buttons;
    int8_t error;
    bool pointer;
    bool direct;
    float pos[2];
    float roll;
    float dist;
    float acc[3];
    float ext_acc[3];
    float stick[2];
    uint16_t classic_buttons;
    float classic_left[2];
    float classic_right[2];
    float classic_trigger[2];
} KpadHostSample;

/**
 * One status record, decoded. ext_kind says which extension layout the union part holds (0 none, 1 Nunchuk, 2
 * Classic Controller); fields of the other layouts are 0.
 */
typedef struct KpadStatus {
    uint32_t hold;
    uint32_t trigger;
    uint32_t release;
    float acc[3];
    float acc_value;
    float acc_speed;
    float pos[2];
    float vec[2];
    float speed;
    float horizon[2];
    float horizon_vec[2];
    float horizon_speed;
    float dist;
    float dist_vec;
    float dist_speed;
    float acc_vertical[2];
    uint8_t device_type;
    int8_t error;
    int8_t pointer_valid;
    uint8_t format;
    uint8_t ext_kind;
    float stick[2];
    float ext_acc[3];
    float ext_acc_value;
    float ext_acc_speed;
    uint32_t classic_hold;
    uint32_t classic_trigger;
    uint32_t classic_release;
    float classic_left[2];
    float classic_right[2];
    float classic_trigger_left;
    float classic_trigger_right;
} KpadStatus;

/**
 * A sample waiting in a channel's queue, with whether the pointer was on, whether it is a format record, and the
 * device type and data format in effect when it was taken (what a format record reports).
 */
typedef struct KpadQueued {
    KpadHostSample host;
    bool pointer_on;
    bool format_error;
    uint8_t device_type;
    uint8_t format;
} KpadQueued;

/** The state of one channel. */
typedef struct KpadChannel {
    bool connected;
    uint32_t device_type;
    uint32_t format;
    uint32_t target_format;
    bool format_pending;
    bool old_device_next;
    uint32_t old_device;
    uint32_t stretch_left;
    KpadQueued ring[KPAD_RING];
    uint32_t head;
    uint64_t pending;
    KpadStatus last;
    uint32_t last_hold;
    uint32_t last_classic_hold;
    uint32_t read_hold;
    uint32_t read_classic_hold;
    bool last_valid;
    bool fresh;
    float radius;
    float sensitivity;
    int32_t revise;
    bool aiming;
    uint64_t samples;
    uint64_t reads;
    uint64_t records;
    uint64_t format_records;
    uint64_t discarded;
    uint64_t presses;
    uint64_t pointer_records;
} KpadChannel;

/** Native KPAD: every channel and the tuning numbers in use. */
typedef struct KpadCore {
    KpadChannel ch[KPAD_CHANNELS];
    KpadTuning tuning;
    bool initialised;
    uint32_t stretch_samples;
    int32_t revise_values[KPAD_REVISE_VALUES_MAX];
    uint64_t revise_counts[KPAD_REVISE_VALUES_MAX];
    uint32_t revise_value_count;
    uint64_t revise_other;
} KpadCore;

/** Returns the rest record of 5.6 for a channel with the given device type and data format. */
KpadStatus kpad_rest_status(uint32_t device_type, uint32_t format);

/** Returns the data format native KPAD asks for with the pointer on: 2, 5 or 8 for device types 0, 1 and 2. */
uint32_t kpad_format_for(uint32_t device_type);

/**
 * Sets core to its state before the first KPADInit: no channel connected, every channel at the rest record with the
 * position pair (0, 1) and revise mode 0, the generic tuning numbers, a format stretch of stretch_samples samples.
 */
void kpad_core_reset(KpadCore* core, uint32_t stretch_samples);

/**
 * KPADInit: the first call resets every channel's queue, record, button state, pair (0, 1) and revise mode 0 (the
 * connection state, the data format and its pending request stay) and returns true; a later call changes nothing and
 * returns false.
 */
bool kpad_core_init(KpadCore* core);

/** Sets the tuning numbers in use. */
void kpad_core_set_tuning(KpadCore* core, const KpadTuning* tuning);

/**
 * Connects channel with device_type: the queue is emptied, the button state cleared (buttons held now are reported
 * as pressed), the movement quantities of the last record set to 0, and the pointer counts as lost. Returns the data
 * format native KPAD asks for; when it differs from the channel's data format, every sample is a format record until
 * kpad_core_format_set is called with it.
 */
uint32_t kpad_core_connect(KpadCore* core, uint32_t channel, uint32_t device_type);

/** Disconnects channel: its queued samples are discarded; its last record stays. */
void kpad_core_disconnect(KpadCore* core, uint32_t channel);

/**
 * Changes the device type of a connected channel; returns the data format asked for, as kpad_core_connect does. When
 * that format differs from the channel's, the next sample is a format record with the old device type, and the ones
 * after it carry the new device type with the channel's format until kpad_core_format_set.
 */
uint32_t kpad_core_device_change(KpadCore* core, uint32_t channel, uint32_t device_type);

/**
 * The data format of channel was set to format: when it differs from the one it had, a pending format request ends
 * and the next stretch_samples samples are format records; the same format changes nothing.
 */
void kpad_core_format_set(KpadCore* core, uint32_t channel, uint32_t format);

/** Queues a sample of a connected channel; pointer_on is whether the channel's pointer was on when it was made. */
void kpad_core_push(KpadCore* core, uint32_t channel, const KpadHostSample* host, bool pointer_on);

/**
 * Returns how many records a read of count records would return now: the samples readable since the previous read
 * (every queued sample but the newest) when they are at most count, else count - 1 but at least 1, never more than the
 * ring holds; 0 when the channel is not connected or count is not above 0.
 */
uint32_t kpad_core_available(const KpadCore* core, uint32_t channel, int32_t count);

/**
 * KPADRead: computes the records of the samples returned, in sample order, writes them newest first into out (room for
 * count records) and returns how many. The readable samples not returned are discarded without changing any state.
 */
uint32_t kpad_core_read(KpadCore* core, uint32_t channel, KpadStatus* out, int32_t count);

/** KPADSetPosParam: the pointer smoothing pair of channel. */
void kpad_core_set_pos_param(KpadCore* core, uint32_t channel, float radius, float sensitivity);

/** KPADSetReviseMode: records mode; a value other than 0 and 1 behaves as 0 and is counted per value. */
void kpad_core_set_revise(KpadCore* core, uint32_t channel, int32_t mode);

/** KPADEnableAimingMode: recorded; it changes no record. */
void kpad_core_enable_aiming(KpadCore* core, uint32_t channel);

/** Encodes status as the 0xB0-byte big-endian record, unused bytes 0. */
void kpad_encode_status(const KpadStatus* status, uint8_t out[KPAD_RECORD_SIZE]);

/** Maps a stick given in counts (x, y) radially with dead zone dead and upper bound upper into out. */
void kpad_map_stick(double x, double y, double dead, double upper, float out[2]);

/** Maps a trigger given in counts with dead zone dead and upper bound upper to 0..1. */
float kpad_map_trigger(double counts, double dead, double upper);

#ifdef __cplusplus
}
#endif

#endif
