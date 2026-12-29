// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_KPAD_SAMPLE_H
#define ALCHEMILLA_KPAD_SAMPLE_H

#include <stdbool.h>
#include <stdint.h>

#define KPAD_DEV_CORE 0u
#define KPAD_DEV_NUNCHUK 1u
#define KPAD_DEV_CLASSIC 2u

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

#endif
