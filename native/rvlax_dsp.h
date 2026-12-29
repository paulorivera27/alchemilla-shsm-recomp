// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_RVLAX_DSP_H
#define ALCHEMILLA_RVLAX_DSP_H

#include "rvlax_layout.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RVLAX_DSP_SAMPLES 96u
#define RVLAX_DEVICE_WORDS (RVLAX_PARAM_AREA_SIZE / 2u)
#define RVLAX_BUSES 4u
#define RVLAX_CHANNELS 3u
#define RVLAX_ACCUMULATORS (RVLAX_BUSES * RVLAX_CHANNELS)
#define RVLAX_TAP_SETS 3u
#define RVLAX_TAP_PHASES 128u
#define RVLAX_TAPS 4u
#define RVLAX_MIX_SLOTS 12u
#define RVLAX_DSP_REMOTE_SAMPLES 18u
#define RVLAX_REMOTE_ACCUMULATORS 8u

#define RVLAX_PARAM_CONVERTER_TYPE 0x08u
#define RVLAX_PARAM_COEF_SET 0x0Au
#define RVLAX_PARAM_MIXER_CONTROL 0x0Cu
#define RVLAX_PARAM_RUNNING 0x10u
#define RVLAX_PARAM_STREAM 0x12u
#define RVLAX_PARAM_MIX_SLOTS 0x14u
#define RVLAX_PARAM_DELAY_ON 0x44u
#define RVLAX_PARAM_LAST_OUTPUT 0x52u
#define RVLAX_PARAM_ENVELOPE_LEVEL 0x6Au
#define RVLAX_PARAM_ENVELOPE_STEP 0x6Cu
#define RVLAX_PARAM_LOOP_FLAG 0x6Eu
#define RVLAX_PARAM_FORMAT 0x70u
#define RVLAX_PARAM_LOOP_ADDRESS 0x72u
#define RVLAX_PARAM_END_ADDRESS 0x76u
#define RVLAX_PARAM_CURRENT_ADDRESS 0x7Au
#define RVLAX_PARAM_ADPCM_COEFS 0x7Eu
#define RVLAX_PARAM_GAIN 0x9Eu
#define RVLAX_PARAM_PRED_SCALE 0xA0u
#define RVLAX_PARAM_HISTORY1 0xA2u
#define RVLAX_PARAM_HISTORY2 0xA4u
#define RVLAX_PARAM_RATIO 0xA6u
#define RVLAX_PARAM_FRACTION 0xAAu
#define RVLAX_PARAM_LAST_INPUT 0xACu
#define RVLAX_PARAM_LOOP_PRED_SCALE 0xB4u
#define RVLAX_PARAM_LOOP_HISTORY1 0xB6u
#define RVLAX_PARAM_LOOP_HISTORY2 0xB8u
#define RVLAX_PARAM_LOWPASS_ON 0xBAu
#define RVLAX_PARAM_LOWPASS_HISTORY 0xBCu
#define RVLAX_PARAM_BIQUAD_ON 0xC2u
#define RVLAX_PARAM_BIQUAD_X1 0xC4u
#define RVLAX_PARAM_REMOTE_ON 0xD6u
#define RVLAX_PARAM_REMOTE_MIXER_CONTROL 0xD8u
#define RVLAX_PARAM_REMOTE_MIX_SLOTS 0xDAu
#define RVLAX_PARAM_REMOTE_LAST_OUTPUT 0xFAu
#define RVLAX_PARAM_REMOTE_FRACTION 0x10Au
#define RVLAX_PARAM_REMOTE_LAST_INPUT 0x10Cu
#define RVLAX_PARAM_REMOTE_FILTER_MODE 0x114u

/** The device-side copy of one voice's parameter area: the 16-bit words of the guest layout, in host byte order. */
typedef struct RvlaxDevice {
    uint16_t w[RVLAX_DEVICE_WORDS];
} RvlaxDevice;

typedef struct RvlaxDspCounters {
    uint64_t voices;
    uint64_t pcm_gain_zero;
    uint64_t bad_sample_address;
    uint64_t unsupported_format;
    uint64_t unknown_converter;
    uint64_t ratio_clamped;
    uint64_t unknown_coef_set;
    uint64_t delay_on;
    uint64_t lowpass_voices;
    uint64_t biquad_voices;
    uint64_t remote_voices;
    uint64_t remote_lowpass;
    uint64_t remote_biquad;
} RvlaxDspCounters;

typedef struct RvlaxDspEnv {
    void* ctx;
    uint16_t (*load16)(void* ctx, uint32_t where);
    const int32_t (*taps)[RVLAX_TAP_PHASES][RVLAX_TAPS];
    RvlaxDspCounters* counters;
} RvlaxDspEnv;

/** Reads a 16-bit field of a device record. */
uint16_t rvlax_device_get16(const RvlaxDevice* device, uint32_t offset);

/** Reads a 32-bit field (high word first) at a 2-byte aligned offset of a device record. */
uint32_t rvlax_device_get32(const RvlaxDevice* device, uint32_t offset);

/** Writes a 16-bit field of a device record. */
void rvlax_device_set16(RvlaxDevice* device, uint32_t offset, uint16_t value);

/** Writes a 32-bit field (high word first) at a 2-byte aligned offset of a device record. */
void rvlax_device_set32(RvlaxDevice* device, uint32_t offset, uint32_t value);

/** Returns the accumulator index of a bus (0 main, 1 aux A, 2 aux B, 3 aux C) and channel (0 L, 1 R, 2 S). */
uint32_t rvlax_acc_index(uint32_t bus, uint32_t channel);

/**
 * Fills the four-tap conversion tables. Set n (n = 0, 1, 2) is a low-pass design for a cut-off of 8, 12 or 16 kHz at a
 * 32 kHz input rate; row p places the output instant p / 128 of a sample after the second input sample. Each row is the
 * least-squares fit, over a passband ending 1 kHz below the cut-off and a stopband starting 1 kHz above it, of a
 * four-tap response to that delay (stopband energy weighted 1, no constraint in the transition band), with the taps
 * summing to one. Rows are rounded as differences of rounded running sums, so every row sums to 32768.
 */
void rvlax_dsp_build_taps(int32_t taps[RVLAX_TAP_SETS][RVLAX_TAP_PHASES][RVLAX_TAPS]);

/**
 * Processes one running voice for one frame: source decoding, sample-rate conversion, envelope and mixing into
 * acc (twelve accumulators of RVLAX_DSP_SAMPLES values, added to what they hold). The stages run in the order source,
 * conversion, envelope, low-pass, biquad, mix. When the Remote-on word is non-zero the Remote path follows: the
 * filtered samples are filtered again by the Remote filter (mode 2 biquad, any other non-zero mode low-pass), converted
 * to RVLAX_DSP_REMOTE_SAMPLES samples with coefficient set 0 at a fixed ratio of 0x55555, and mixed into remote_acc
 * (eight accumulators in the order main 0, aux 0, main 1, aux 1, ... main 3, aux 3, added to what they hold) by the
 * Remote mixer control and slots. The device record's running, address, history, conversion, envelope, filter-history,
 * mix-level, last-output and Remote fields are updated; a voice that reaches the end of a non-looping sample leaves
 * with its running word 0. Does nothing unless the running word is 1.
 */
void rvlax_dsp_process(RvlaxDevice* device, const RvlaxDspEnv* env, int32_t acc[RVLAX_ACCUMULATORS][RVLAX_DSP_SAMPLES],
                       int32_t remote_acc[RVLAX_REMOTE_ACCUMULATORS][RVLAX_DSP_REMOTE_SAMPLES]);

#ifdef __cplusplus
}
#endif

#endif
