// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_KPAD_H
#define THAWMERE_KPAD_H

#include "kpad_sample.h"
#include "kpad_tuning.h"
#include "state_io.h"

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

#define KPAD_ERROR_FORMAT (-4)
#define KPAD_DEVICE_NONE (-1)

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

/** A sample waiting in a channel's queue, with whether the pointer was on and the data format when it was taken. */
typedef struct KpadQueued {
    KpadHostSample host;
    bool pointer_on;
    uint8_t format;
} KpadQueued;

/**
 * The state of one channel. read_before says that a read was made while the channel was connected, so the next one is
 * not the first (kpad_core_read). samples counts the samples queued and so numbers them from 1. read_device is the
 * device type the last read with records reported, KPAD_DEVICE_NONE before the first; last_bad is the number of the
 * newest sample whose device type differs from it: a read makes format records (error -4) of the samples up to that
 * one.
 */
typedef struct KpadChannel {
    bool connected;
    uint32_t device_type;
    uint32_t format;
    bool read_before;
    int32_t read_device;
    uint64_t last_bad;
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
 * position pair (0, 1) and revise mode 0, the generic tuning numbers.
 */
void kpad_core_reset(KpadCore* core);

/**
 * KPADInit: the first call resets every channel's queue, record, button state, first read, reported device type, pair
 * (0, 1) and revise mode 0 (the connection state and the data format stay) and returns true; a later call changes
 * nothing and returns false.
 */
bool kpad_core_init(KpadCore* core);

/** Sets the tuning numbers in use. */
void kpad_core_set_tuning(KpadCore* core, const KpadTuning* tuning);

/**
 * Connects channel with device_type: the queue is emptied, the button state cleared (buttons held now are reported
 * as pressed), the movement quantities of the last record set to 0, and the pointer counts as lost. The device type of
 * the last read stays, so that a connect with the same one gives no format record.
 */
void kpad_core_connect(KpadCore* core, uint32_t channel, uint32_t device_type);

/** Disconnects channel: its queued samples are discarded; its last record stays. */
void kpad_core_disconnect(KpadCore* core, uint32_t channel);

/** Changes the device type of a connected channel. */
void kpad_core_device_change(KpadCore* core, uint32_t channel, uint32_t device_type);

/** The data format of channel was set to format: that of its samples from now on. */
void kpad_core_format_set(KpadCore* core, uint32_t channel, uint32_t format);

/**
 * Queues a sample of a connected channel, of the device type it names; pointer_on is whether the channel's pointer was
 * on when it was made.
 */
void kpad_core_push(KpadCore* core, uint32_t channel, const KpadHostSample* host, bool pointer_on);

/**
 * Returns how many records a read of count records would return now: the samples readable since the previous read
 * (every queued sample but the newest) when they are fewer than count, else count - 1 but at least 1, never more than
 * the ring holds; 0 when the channel is not connected, before its first read, or when count is not above 0.
 */
uint32_t kpad_core_available(const KpadCore* core, uint32_t channel, int32_t count);

/**
 * KPADRead: computes the records of the samples returned, in sample order, writes them newest first into out (room for
 * count records) and returns how many. The readable samples not returned are discarded without changing any state.
 * The samples up to the newest one whose device type is not that of the previous read, the sample held back counted,
 * become format records: error -4 and the fields of the last record without an error. Every record carries the device
 * type of the newest sample returned and the data format of its own sample. The first read of a channel after the first
 * KPADInit, made while it is connected and with any count, returns 0 and discards every queued sample, the one held
 * back included. out may be NULL when kpad_core_available gives 0.
 */
uint32_t kpad_core_read(KpadCore* core, uint32_t channel, KpadStatus* out, int32_t count);

/** KPADSetPosParam: the pointer smoothing pair of channel. */
void kpad_core_set_pos_param(KpadCore* core, uint32_t channel, float radius, float sensitivity);

/** KPADSetReviseMode: records mode; a value other than 0 and 1 behaves as 0 and is counted per value. */
void kpad_core_set_revise(KpadCore* core, uint32_t channel, int32_t mode);

/** KPADEnableAimingMode: recorded; it changes no record. */
void kpad_core_enable_aiming(KpadCore* core, uint32_t channel);

/**
 * Saves or loads the channels and the revise mode counts; the tuning numbers stay those of core. A state is refused
 * when KPADInit was called in only one of the two runs and when an index, count or device type is out of range.
 */
void kpad_core_state(KpadCore* core, StateIo* io);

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
