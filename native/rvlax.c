// SPDX-License-Identifier: GPL-3.0-or-later
#include "rvlax.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define POISON_PATTERN 0xDEAD0000u

#define PARAM_LOWPASS_COEFS (RVLAX_PARAM_LOWPASS_HISTORY + 2u)
#define PARAM_BIQUAD_COEFS 0xCCu

#define FORMAT_PCM16 0x000Au
#define FORMAT_PCM8 0x0019u
#define GAIN_PCM16 0x0800u
#define GAIN_PCM8 0x0100u

#define ADDRESS_WORDS ((RVLAX_PARAM_ADPCM_COEFS - RVLAX_PARAM_LOOP_FLAG) / 2u)
#define ADPCM_WORDS ((RVLAX_PARAM_RATIO - RVLAX_PARAM_ADPCM_COEFS) / 2u)
#define ADDRESS_PCM_WORDS (ADDRESS_WORDS + ADPCM_WORDS)
#define CONVERTER_WORDS ((RVLAX_PARAM_LOOP_PRED_SCALE - RVLAX_PARAM_RATIO) / 2u)
#define ADPCM_LOOP_WORDS ((RVLAX_PARAM_LOWPASS_ON - RVLAX_PARAM_LOOP_PRED_SCALE) / 2u)
#define LOWPASS_WORDS ((RVLAX_PARAM_BIQUAD_ON - RVLAX_PARAM_LOWPASS_ON) / 2u)
#define BIQUAD_WORDS ((RVLAX_PARAM_REMOTE_ON - RVLAX_PARAM_BIQUAD_ON) / 2u)
#define SOURCE_WORDS_MAX ADPCM_WORDS

_Static_assert(ADDRESS_WORDS == 8u && ADPCM_WORDS == 20u && CONVERTER_WORDS == 7u && ADPCM_LOOP_WORDS == 3u &&
                   LOWPASS_WORDS == 4u && BIQUAD_WORDS == 10u,
               "the setter structures have their public sizes");

_Static_assert(RVLAX_AUX_POINTER_BYTES + RVLAX_CHANNELS * RVLAX_FRAME_BYTES <= RVLAX_AUX_STRIDE,
               "an aux exchange block fits its stride");
_Static_assert(RVLAX_AUX_STRIDE % 32u == 0u, "aux exchange blocks stay 32-byte aligned");
_Static_assert(RVLAX_AUX_POINTER_BYTES % 32u == 0u && (4u * RVLAX_FRAME_PAIRS) % 32u == 0u,
               "every aux channel buffer is 32-byte aligned");

typedef enum CallResult {
    CALL_RETURNED,
    CALL_REFUSED,
    CALL_NOT_RETURNED,
} CallResult;

void rvlax_attach(Rvlax* rx, const RvlaxGuest* guest, const RvlaxLayout* layout, const RvlaxWiring* wiring) {
    memset(rx, 0, sizeof(*rx));
    rx->guest = *guest;
    rx->layout = *layout;
    rx->wiring = *wiring;
    rvlax_dsp_build_taps(rx->taps);
}

void rvlax_set_poison(Rvlax* rx, uint32_t poison) {
    rx->poison = poison;
}

uint32_t rvlax_voice_address(const Rvlax* rx, uint32_t index) {
    return index < rx->layout.count ? rx->layout.array_base + index * rx->layout.stride : 0u;
}

bool rvlax_index_of_voice_address(const Rvlax* rx, uint32_t address, uint32_t* index) {
    if (address < rx->layout.array_base)
        return false;
    const uint32_t offset = address - rx->layout.array_base;
    if (offset % rx->layout.stride)
        return false;
    const uint32_t found = offset / rx->layout.stride;
    if (found >= rx->layout.count)
        return false;
    *index = found;
    return true;
}

/** Runs a guest function by way of the guest interface, bounding how deep the library's own calls may nest. */
static CallResult guest_call(Rvlax* rx, uint32_t function, const uint32_t* args, uint32_t argc) {
    if (rx->depth >= RVLAX_CALL_DEPTH_MAX) {
        rx->counters.depth_refused++;
        return CALL_REFUSED;
    }
    rx->depth++;
    const bool returned = rx->guest.invoke(rx->guest.ctx, function, args, argc, NULL);
    rx->depth--;
    if (!returned)
        rx->counters.calls_not_returned++;
    return returned ? CALL_RETURNED : CALL_NOT_RETURNED;
}

/** Returns the guest address of a word of voice index. */
static uint32_t voice_word(const Rvlax* rx, uint32_t index, uint32_t offset) {
    return rx->layout.array_base + index * rx->layout.stride + offset;
}

static void write_u16(Rvlax* rx, uint32_t address, uint16_t value) {
    rx->guest.store16(rx->guest.ctx, address, value);
}

static void write_u32(Rvlax* rx, uint32_t address, uint32_t value) {
    rx->guest.store32(rx->guest.ctx, address, value);
}

/** Writes a 32-bit value at a 2-byte aligned address as two halfwords. */
static void write_split32(Rvlax* rx, uint32_t address, uint32_t value) {
    write_u16(rx, address, (uint16_t)(value >> 16));
    write_u16(rx, address + 2u, (uint16_t)value);
}

/** Copies the guest parameter area of a voice into out as host-order 16-bit words. */
static void read_area(Rvlax* rx, uint32_t index, uint16_t out[RVLAX_DEVICE_WORDS]) {
    const uint32_t base = voice_word(rx, index, rx->layout.param_area);
    if (rx->guest.read16_block && rx->guest.read16_block(rx->guest.ctx, base, out, RVLAX_DEVICE_WORDS))
        return;
    for (uint32_t i = 0; i < RVLAX_DEVICE_WORDS; i++)
        out[i] = rx->guest.load16(rx->guest.ctx, base + 2u * i);
}

/** Returns the Remote accumulator slot that the Remote last-output word index belongs to (main words 0-3, aux 4-7). */
static uint32_t remote_slot_of_word(uint32_t word) {
    return word < RVLAX_REMOTE_CHANNELS ? 2u * word : 2u * (word - RVLAX_REMOTE_CHANNELS) + 1u;
}

/** Adds the last outputs held in the arrays to the depop values. */
static void add_depop(Rvlax* rx, const uint16_t last[RVLAX_ACCUMULATORS],
                      const uint16_t remote_last[RVLAX_REMOTE_ACCUMULATORS]) {
    for (uint32_t slot = 0; slot < RVLAX_ACCUMULATORS; slot++)
        rx->depop[slot] += (int16_t)last[slot];
    for (uint32_t word = 0; word < RVLAX_REMOTE_ACCUMULATORS; word++)
        rx->remote_depop[remote_slot_of_word(word)] += (int16_t)remote_last[word];
}

/** Copies the twelve and the eight last-output words of a device record. */
static void read_last_outputs(const RvlaxDevice* device, uint16_t last[RVLAX_ACCUMULATORS],
                              uint16_t remote_last[RVLAX_REMOTE_ACCUMULATORS]) {
    for (uint32_t slot = 0; slot < RVLAX_ACCUMULATORS; slot++)
        last[slot] = rvlax_device_get16(device, RVLAX_PARAM_LAST_OUTPUT + 2u * slot);
    for (uint32_t word = 0; word < RVLAX_REMOTE_ACCUMULATORS; word++)
        remote_last[word] = rvlax_device_get16(device, RVLAX_PARAM_REMOTE_LAST_OUTPUT + 2u * word);
}

/** Clears the twelve and the eight last-output words of a device record. */
static void clear_last_outputs(RvlaxDevice* device) {
    for (uint32_t slot = 0; slot < RVLAX_ACCUMULATORS; slot++)
        rvlax_device_set16(device, RVLAX_PARAM_LAST_OUTPUT + 2u * slot, 0);
    for (uint32_t word = 0; word < RVLAX_REMOTE_ACCUMULATORS; word++)
        rvlax_device_set16(device, RVLAX_PARAM_REMOTE_LAST_OUTPUT + 2u * word, 0);
}

/** Adds a running voice's last outputs, main and Remote, to the depop values and clears them from the record. */
static void depop_voice(Rvlax* rx, RvlaxDevice* device) {
    uint16_t last[RVLAX_ACCUMULATORS];
    uint16_t remote_last[RVLAX_REMOTE_ACCUMULATORS];
    read_last_outputs(device, last, remote_last);
    add_depop(rx, last, remote_last);
    clear_last_outputs(device);
}

/** Takes a voice out of play: its last outputs fade out when it was running, and its device record is cleared. */
static void retire_voice(Rvlax* rx, uint32_t index) {
    RvlaxDevice* device = &rx->voices[index].device;
    if (rvlax_device_get16(device, RVLAX_PARAM_RUNNING) == 1u)
        depop_voice(rx, device);
    memset(device, 0, sizeof(*device));
}

/** Forgets what the client had written to a voice: the next frame takes every non-zero word it finds. */
static void forget_seen(Rvlax* rx, uint32_t index) {
    memset(rx->voices[index].seen, 0, sizeof(rx->voices[index].seen));
}

/** Puts the optional stages of a voice back to off and its change flags back to the layout's default. */
static void reset_stages(Rvlax* rx, uint32_t index) {
    const uint32_t area = rx->layout.param_area;
    const uint32_t stage_words[] = {RVLAX_PARAM_RUNNING,   RVLAX_PARAM_DELAY_ON,  RVLAX_PARAM_LOWPASS_ON,
                                    RVLAX_PARAM_BIQUAD_ON, RVLAX_PARAM_REMOTE_ON, RVLAX_PARAM_REMOTE_FILTER_MODE};
    for (uint32_t i = 0; i < sizeof(stage_words) / sizeof(stage_words[0]); i++)
        write_u16(rx, voice_word(rx, index, area + stage_words[i]), 0);
    for (uint32_t i = 0; i < rx->layout.reset_zero_count; i++)
        write_u16(rx, voice_word(rx, index, rx->layout.reset_zero_words[i]), 0);
    write_u32(rx, voice_word(rx, index, rx->layout.flag_word), rx->layout.reset_flag_word);
}

/** Returns the value init writes into word offset of voice index when poisoning. */
static uint32_t poison_value(uint32_t index, uint32_t offset) {
    return POISON_PATTERN | ((index & 0xFFu) << 8) | (offset & 0xFFu);
}

/** Returns the guest address of output buffer slot. */
static uint32_t buffer_address(const Rvlax* rx, uint32_t slot) {
    return rx->wiring.output_base + slot * RVLAX_FRAME_BYTES;
}

static int32_t clamp_sample(int64_t value) {
    return value > 32767 ? 32767 : (value < -32768 ? -32768 : (int32_t)value);
}

/** Limits a sum to the range of an accumulator. */
static int32_t saturate_accumulator(int64_t value) {
    return value > INT32_MAX ? INT32_MAX : (value < INT32_MIN ? INT32_MIN : (int32_t)value);
}

/**
 * Returns the volume of sample j (0 to 95) of a frame that ramps linearly from previous and reaches current at the
 * last.
 */
static int64_t ramp_volume(int32_t previous, int32_t current, uint32_t j) {
    return previous + (int64_t)(current - previous) * (int64_t)(j + 1u) / (int64_t)RVLAX_FRAME_PAIRS;
}

/**
 * Writes the next output buffer in the rotation and arms it for the DMA: the main left and right accumulators, with the
 * surround accumulator added to left and taken from right unless the mode is 0, scaled by the master volume, which
 * moves linearly from its previous value to its current one across the frame, or silence when sound is false. Each
 * pair holds the right sample first.
 */
static void arm_next_buffer(Rvlax* rx, bool sound) {
    const uint32_t address = buffer_address(rx, rx->buffer_next);
    rx->buffer_next = (rx->buffer_next + 1u) % RVLAX_BUFFERS;
    const int32_t previous = rx->master_previous;
    const int32_t current = rx->master_volume;
    const bool surround = rx->mode != 0u;
    uint32_t peak = 0;
    for (uint32_t j = 0; j < RVLAX_FRAME_PAIRS; j++) {
        uint32_t pair = 0;
        if (sound) {
            const int64_t volume = ramp_volume(previous, current, j);
            const int64_t centre = surround ? rx->acc[rvlax_acc_index(0, 2)][j] : 0;
            const int32_t left = clamp_sample(((int64_t)rx->acc[rvlax_acc_index(0, 0)][j] + centre) * volume >> 15);
            const int32_t right = clamp_sample(((int64_t)rx->acc[rvlax_acc_index(0, 1)][j] - centre) * volume >> 15);
            pair = ((uint32_t)(uint16_t)right << 16) | (uint16_t)left;
            const uint32_t magnitude = (uint32_t)(abs(left) > abs(right) ? abs(left) : abs(right));
            if (magnitude > peak)
                peak = magnitude;
        }
        write_u32(rx, address + 4u * j, pair);
    }
    if (sound)
        rx->master_previous = rx->master_volume;
    if (peak) {
        rx->counters.sounding_frames++;
        if (peak > rx->counters.output_peak)
            rx->counters.output_peak = peak;
    }
    const uint32_t args[2] = {address, RVLAX_FRAME_BYTES};
    guest_call(rx, rx->wiring.ai_init_dma, args, 2);
}

void rvlax_remote_append(Rvlax* rx, const int16_t samples[RVLAX_REMOTE_CHANNELS]) {
    if (rx->remote_left == RVLAX_REMOTE_CAPACITY) {
        rx->remote_head = (rx->remote_head + 1u) % RVLAX_REMOTE_CAPACITY;
        rx->remote_left--;
    }
    const uint32_t slot = (rx->remote_head + rx->remote_left) % RVLAX_REMOTE_CAPACITY;
    for (uint32_t channel = 0; channel < RVLAX_REMOTE_CHANNELS; channel++)
        rx->remote[channel][slot] = (uint16_t)samples[channel];
    rx->remote_left++;
}

void rvlax_init(Rvlax* rx) {
    if (rx->initialised)
        return;
    const RvlaxLayout* layout = &rx->layout;
    memset(rx->voices, 0, sizeof(rx->voices));
    rx->frame_callback = 0;
    memset(rx->aux_callback, 0, sizeof(rx->aux_callback));
    memset(rx->aux_context, 0, sizeof(rx->aux_context));
    rx->mode = 0;
    rx->master_volume = RVLAX_VOLUME_UNITY;
    rx->master_previous = RVLAX_VOLUME_UNITY;
    memset(rx->depop, 0, sizeof(rx->depop));
    memset(rx->acc, 0, sizeof(rx->acc));
    memset(rx->remote_depop, 0, sizeof(rx->remote_depop));
    memset(rx->remote_acc, 0, sizeof(rx->remote_acc));
    for (uint32_t bus = 0; bus < RVLAX_AUX_BUSES; bus++) {
        rx->aux_volume[bus] = RVLAX_VOLUME_UNITY;
        rx->aux_previous[bus] = RVLAX_VOLUME_UNITY;
    }
    rx->cycle_limit = 0;
    rx->buffer_next = 0;
    rx->remote_head = 0;
    rx->remote_left = 0;
    memset(rx->remote, 0, sizeof(rx->remote));
    for (uint32_t i = 0; i < layout->count; i++) {
        for (uint32_t offset = 0; offset < layout->stride; offset += 4u)
            write_u32(rx, voice_word(rx, i, offset), 0);
        write_u32(rx, voice_word(rx, i, layout->index_word), i);
        write_u32(rx, voice_word(rx, i, layout->flag_word), layout->reset_flag_word);
        if (rx->poison & RVLAX_POISON_LINKS)
            for (uint32_t k = 0; k < layout->link_count; k++)
                write_u32(rx, voice_word(rx, i, layout->link_words[k]), poison_value(i, layout->link_words[k]));
        if (rx->poison & RVLAX_POISON_INTERNAL)
            for (uint32_t k = 0; k < layout->internal_count; k++)
                write_split32(rx, voice_word(rx, i, layout->internal_words[k]),
                              poison_value(i, layout->internal_words[k]));
    }
    rx->initialised = true;
    rx->epoch++;
    const uint64_t epoch = rx->epoch;
    const uint32_t callback[1] = {rx->wiring.frame_function};
    guest_call(rx, rx->wiring.ai_register_callback, callback, 1);
    if (rx->epoch != epoch || !rx->initialised)
        return;
    arm_next_buffer(rx, false);
    if (rx->epoch != epoch || !rx->initialised)
        return;
    guest_call(rx, rx->wiring.ai_start_dma, NULL, 0);
}

void rvlax_quit(Rvlax* rx) {
    if (!rx->initialised)
        return;
    rx->initialised = false;
    rx->epoch++;
    memset(rx->voices, 0, sizeof(rx->voices));
    rx->frame_callback = 0;
    memset(rx->aux_callback, 0, sizeof(rx->aux_callback));
    memset(rx->aux_context, 0, sizeof(rx->aux_context));
    guest_call(rx, rx->wiring.ai_stop_dma, NULL, 0);
    const uint32_t none[1] = {0};
    guest_call(rx, rx->wiring.ai_register_callback, none, 1);
}

/** Returns true when rx is between two frames and every index, count and enumeration it holds is in range. */
static bool state_valid(const Rvlax* rx) {
    for (uint32_t i = 0; i < RVLAX_VOICES_MAX; i++)
        if ((uint32_t)rx->voices[i].state > RVLAX_VOICE_RESERVED)
            return false;
    return !rx->depth && !rx->in_frame && rx->buffer_next < RVLAX_BUFFERS && rx->remote_head < RVLAX_REMOTE_CAPACITY &&
           rx->remote_left <= RVLAX_REMOTE_CAPACITY;
}

void rvlax_state(Rvlax* rx, StateIo* io) {
    state_begin(io, "rvlax", 1);
    STATE_VALUE(io, rx->initialised);
    STATE_VALUE(io, rx->epoch);
    STATE_VALUE(io, rx->voices);
    STATE_VALUE(io, rx->frame_callback);
    STATE_VALUE(io, rx->aux_callback);
    STATE_VALUE(io, rx->aux_context);
    STATE_VALUE(io, rx->mode);
    STATE_VALUE(io, rx->master_volume);
    STATE_VALUE(io, rx->master_previous);
    STATE_VALUE(io, rx->aux_volume);
    STATE_VALUE(io, rx->aux_previous);
    STATE_VALUE(io, rx->cycle_limit);
    STATE_VALUE(io, rx->buffer_next);
    STATE_VALUE(io, rx->depop);
    STATE_VALUE(io, rx->acc);
    STATE_VALUE(io, rx->remote_depop);
    STATE_VALUE(io, rx->remote_acc);
    STATE_VALUE(io, rx->depth);
    STATE_VALUE(io, rx->in_frame);
    STATE_VALUE(io, rx->remote);
    STATE_VALUE(io, rx->remote_head);
    STATE_VALUE(io, rx->remote_left);
    STATE_VALUE(io, rx->counters);
    state_end(io);
    if (!state_valid(rx))
        state_fail(io);
}

bool rvlax_is_init(const Rvlax* rx) {
    return rx->initialised;
}

/** Returns the lowest-index free voice, or RVLAX_VOICES_MAX when none is free. */
static uint32_t find_free(const Rvlax* rx) {
    for (uint32_t i = 0; i < rx->layout.count; i++)
        if (rx->voices[i].state == RVLAX_VOICE_FREE)
            return i;
    return RVLAX_VOICES_MAX;
}

/**
 * Picks the voice to take when none is free: among owned voices with a priority below the one requested, the one with
 * the lowest priority, ties going to the lowest index. Returns RVLAX_VOICES_MAX when no voice qualifies.
 */
static uint32_t find_victim(const Rvlax* rx, uint32_t priority) {
    uint32_t best = RVLAX_VOICES_MAX;
    for (uint32_t i = 0; i < rx->layout.count; i++) {
        const RvlaxVoice* v = &rx->voices[i];
        if (v->state != RVLAX_VOICE_OWNED || v->priority >= priority)
            continue;
        if (best == RVLAX_VOICES_MAX || v->priority < rx->voices[best].priority)
            best = i;
    }
    return best;
}

uint32_t rvlax_acquire(Rvlax* rx, uint32_t priority, uint32_t callback, uint32_t context) {
    if (!rx->initialised) {
        rx->counters.calls_while_idle++;
        return 0;
    }
    uint32_t index = find_free(rx);
    if (index == RVLAX_VOICES_MAX) {
        index = find_victim(rx, priority);
        if (index == RVLAX_VOICES_MAX) {
            rx->counters.acquire_refused++;
            return 0;
        }
        const uint64_t epoch = rx->epoch;
        const uint32_t victim = rvlax_voice_address(rx, index);
        rx->voices[index].state = RVLAX_VOICE_RESERVED;
        rx->counters.voices_dropped++;
        retire_voice(rx, index);
        const uint32_t drop = rx->guest.load32(rx->guest.ctx, voice_word(rx, index, rx->layout.callback_word));
        if (drop) {
            const uint32_t args[1] = {victim};
            guest_call(rx, drop, args, 1);
        }
        if (rx->epoch != epoch || !rx->initialised)
            return 0;
    }
    RvlaxVoice* v = &rx->voices[index];
    v->state = RVLAX_VOICE_OWNED;
    v->priority = priority;
    rx->counters.voices_acquired++;
    const uint32_t owned = rvlax_owned_count(rx);
    if (owned > rx->counters.owned_peak)
        rx->counters.owned_peak = owned;
    write_u32(rx, voice_word(rx, index, rx->layout.priority_word), priority);
    write_u32(rx, voice_word(rx, index, rx->layout.callback_word), callback);
    write_u32(rx, voice_word(rx, index, rx->layout.context_word), context);
    reset_stages(rx, index);
    forget_seen(rx, index);
    return rvlax_voice_address(rx, index);
}

void rvlax_free(Rvlax* rx, uint32_t voice) {
    if (!rx->initialised) {
        rx->counters.calls_while_idle++;
        return;
    }
    uint32_t index = 0;
    if (!rvlax_index_of_voice_address(rx, voice, &index)) {
        rx->counters.bad_voice_pointers++;
        rx->counters.free_ignored++;
        return;
    }
    if (rx->voices[index].state != RVLAX_VOICE_OWNED) {
        rx->counters.free_ignored++;
        return;
    }
    retire_voice(rx, index);
    reset_stages(rx, index);
    rx->voices[index].state = RVLAX_VOICE_FREE;
    rx->counters.voices_freed++;
}

void rvlax_set_priority(Rvlax* rx, uint32_t voice, uint32_t priority) {
    if (!rx->initialised) {
        rx->counters.calls_while_idle++;
        return;
    }
    uint32_t index = 0;
    if (!rvlax_index_of_voice_address(rx, voice, &index)) {
        rx->counters.bad_voice_pointers++;
        rx->counters.priority_ignored++;
        return;
    }
    if (rx->voices[index].state != RVLAX_VOICE_OWNED) {
        rx->counters.priority_ignored++;
        return;
    }
    rx->voices[index].priority = priority;
    write_u32(rx, voice_word(rx, index, rx->layout.priority_word), priority);
}

uint32_t rvlax_register_callback(Rvlax* rx, uint32_t callback) {
    if (!rx->initialised) {
        rx->counters.calls_while_idle++;
        return 0;
    }
    const uint32_t previous = rx->frame_callback;
    rx->frame_callback = callback;
    return previous;
}

void rvlax_register_aux(Rvlax* rx, uint32_t bus, uint32_t callback, uint32_t context) {
    if (!rx->initialised || bus >= RVLAX_AUX_BUSES) {
        if (rx->initialised)
            rx->counters.bad_arguments++;
        else
            rx->counters.calls_while_idle++;
        return;
    }
    rx->aux_callback[bus] = callback;
    rx->aux_context[bus] = context;
}

void rvlax_get_aux(Rvlax* rx, uint32_t bus, uint32_t callback_pointer, uint32_t context_pointer) {
    if (!rx->initialised || bus >= RVLAX_AUX_BUSES) {
        if (rx->initialised)
            rx->counters.bad_arguments++;
        else
            rx->counters.calls_while_idle++;
        return;
    }
    if (callback_pointer)
        write_u32(rx, callback_pointer, rx->aux_callback[bus]);
    if (context_pointer)
        write_u32(rx, context_pointer, rx->aux_context[bus]);
}

void rvlax_set_mode(Rvlax* rx, uint32_t mode) {
    if (!rx->initialised) {
        rx->counters.calls_while_idle++;
        return;
    }
    rx->mode = mode;
}

uint32_t rvlax_get_mode(const Rvlax* rx) {
    return rx->initialised ? rx->mode : 0u;
}

void rvlax_set_master_volume(Rvlax* rx, uint16_t volume) {
    if (!rx->initialised) {
        rx->counters.calls_while_idle++;
        return;
    }
    rx->master_volume = volume;
}

uint16_t rvlax_get_master_volume(const Rvlax* rx) {
    return rx->initialised ? rx->master_volume : 0u;
}

void rvlax_set_aux_volume(Rvlax* rx, uint32_t bus, uint16_t volume) {
    if (!rx->initialised || bus >= RVLAX_AUX_BUSES) {
        if (rx->initialised)
            rx->counters.bad_arguments++;
        else
            rx->counters.calls_while_idle++;
        return;
    }
    rx->aux_volume[bus] = volume;
}

uint16_t rvlax_get_aux_volume(const Rvlax* rx, uint32_t bus) {
    return rx->initialised && bus < RVLAX_AUX_BUSES ? rx->aux_volume[bus] : 0u;
}

uint32_t rvlax_max_voices(const Rvlax* rx) {
    return rx->initialised ? rx->layout.count : 0u;
}

void rvlax_set_cycle_limit(Rvlax* rx, uint32_t limit) {
    if (!rx->initialised) {
        rx->counters.calls_while_idle++;
        return;
    }
    rx->cycle_limit = limit;
}

uint32_t rvlax_get_cycle_limit(const Rvlax* rx) {
    return rx->initialised ? rx->cycle_limit : 0u;
}

uint32_t rvlax_remote_left(const Rvlax* rx) {
    return rx->initialised ? rx->remote_left : 0u;
}

uint32_t rvlax_remote_get(Rvlax* rx, uint32_t channel, uint32_t buffer, uint32_t count) {
    if (!rx->initialised || channel >= RVLAX_REMOTE_CHANNELS)
        return 0;
    const uint32_t n = count < rx->remote_left ? count : rx->remote_left;
    for (uint32_t i = 0; i < n; i++)
        write_u16(rx, buffer + 2u * i, rx->remote[channel][(rx->remote_head + i) % RVLAX_REMOTE_CAPACITY]);
    return n;
}

uint32_t rvlax_remote_advance(Rvlax* rx, uint32_t count) {
    if (!rx->initialised)
        return 0;
    const uint32_t n = count < rx->remote_left ? count : rx->remote_left;
    rx->remote_head = (rx->remote_head + n) % RVLAX_REMOTE_CAPACITY;
    rx->remote_left -= n;
    return n;
}

/** Marks the words of the parameter area that the set bits of the flag word say the client wrote. */
static void mark_flagged(const RvlaxLayout* layout, uint32_t flag, bool flagged[RVLAX_DEVICE_WORDS]) {
    for (uint32_t i = 0; i < layout->change_count; i++) {
        if (!(flag & layout->change_mask[i]))
            continue;
        const uint32_t first = layout->change_offset[i] / 2u;
        const uint32_t last = (layout->change_offset[i] + layout->change_size[i] - 1u) / 2u;
        for (uint32_t w = first; w <= last; w++)
            flagged[w] = true;
    }
}

/** Adds one to the counter of every bit set in bits. */
static void count_bits(uint64_t counts[RVLAX_FLAG_BITS], uint32_t bits) {
    for (uint32_t bit = 0; bits; bit++, bits >>= 1)
        if (bits & 1u)
            counts[bit]++;
}

/** Takes the words of the guest parameter area of an owned voice that the client changed, as the frame function does.
 */
static void apply_voice(Rvlax* rx, uint32_t index) {
    RvlaxVoice* v = &rx->voices[index];
    uint16_t guest[RVLAX_DEVICE_WORDS];
    read_area(rx, index, guest);
    const uint32_t flag = rx->guest.load32(rx->guest.ctx, voice_word(rx, index, rx->layout.flag_word));
    uint32_t mapped = 0;
    for (uint32_t i = 0; i < rx->layout.change_count; i++)
        mapped |= rx->layout.change_mask[i];
    const uint32_t unmapped_bits = flag & ~mapped;
    const bool unmapped = unmapped_bits != 0;
    if (unmapped)
        rx->counters.unmapped_bit_events++;
    count_bits(rx->counters.unmapped_bit_voice_frames, unmapped_bits);
    const bool was_running = rvlax_device_get16(&v->device, RVLAX_PARAM_RUNNING) == 1u;
    const bool take_all = unmapped && !was_running && guest[RVLAX_PARAM_RUNNING / 2u] == 1u;
    if (take_all) {
        rx->counters.take_all_events++;
        count_bits(rx->counters.take_all_bit_events, unmapped_bits);
    }
    uint16_t last_outputs[RVLAX_ACCUMULATORS];
    uint16_t remote_last_outputs[RVLAX_REMOTE_ACCUMULATORS];
    read_last_outputs(&v->device, last_outputs, remote_last_outputs);
    bool flagged[RVLAX_DEVICE_WORDS] = {false};
    mark_flagged(&rx->layout, flag, flagged);
    for (uint32_t w = RVLAX_FIRST_COMPARED_WORD; w < RVLAX_DEVICE_WORDS; w++)
        if (take_all || flagged[w] || guest[w] != v->seen[w])
            v->device.w[w] = guest[w];
    if (was_running && rvlax_device_get16(&v->device, RVLAX_PARAM_RUNNING) != 1u) {
        add_depop(rx, last_outputs, remote_last_outputs);
        clear_last_outputs(&v->device);
        rx->counters.client_stops++;
    }
    memcpy(v->seen, guest, sizeof(v->seen));
}

/** Starts every accumulator from its depop value and lets that value fall towards zero across the frame. */
static void start_accumulators(Rvlax* rx) {
    for (uint32_t slot = 0; slot < RVLAX_ACCUMULATORS; slot++) {
        int32_t value = rx->depop[slot];
        for (uint32_t j = 0; j < RVLAX_DSP_SAMPLES; j++) {
            rx->acc[slot][j] = value;
            if (value > RVLAX_DEPOP_SLOPE)
                value -= RVLAX_DEPOP_SLOPE;
            else if (value < -RVLAX_DEPOP_SLOPE)
                value += RVLAX_DEPOP_SLOPE;
            else
                value = 0;
        }
        rx->depop[slot] = value;
    }
    for (uint32_t slot = 0; slot < RVLAX_REMOTE_ACCUMULATORS; slot++) {
        int32_t value = rx->remote_depop[slot];
        for (uint32_t j = 0; j < RVLAX_DSP_REMOTE_SAMPLES; j++) {
            rx->remote_acc[slot][j] = value;
            if (value > RVLAX_REMOTE_DEPOP_SLOPE)
                value -= RVLAX_REMOTE_DEPOP_SLOPE;
            else if (value < -RVLAX_REMOTE_DEPOP_SLOPE)
                value += RVLAX_REMOTE_DEPOP_SLOPE;
            else
                value = 0;
        }
        rx->remote_depop[slot] = value;
    }
}

/** Gives the client the values the device owns: the running word, envelope level and current address. */
static void write_back(Rvlax* rx, uint32_t index) {
    RvlaxVoice* v = &rx->voices[index];
    const uint32_t area = rx->layout.param_area;
    const uint16_t running = rvlax_device_get16(&v->device, RVLAX_PARAM_RUNNING);
    if (running != v->seen[RVLAX_PARAM_RUNNING / 2u]) {
        write_u16(rx, voice_word(rx, index, area + RVLAX_PARAM_RUNNING), running);
        v->seen[RVLAX_PARAM_RUNNING / 2u] = running;
    }
    const uint16_t level = rvlax_device_get16(&v->device, RVLAX_PARAM_ENVELOPE_LEVEL);
    if (level != v->seen[RVLAX_PARAM_ENVELOPE_LEVEL / 2u]) {
        write_u16(rx, voice_word(rx, index, area + RVLAX_PARAM_ENVELOPE_LEVEL), level);
        v->seen[RVLAX_PARAM_ENVELOPE_LEVEL / 2u] = level;
    }
    for (uint32_t half = 0; half < 2u; half++) {
        const uint32_t offset = RVLAX_PARAM_CURRENT_ADDRESS + 2u * half;
        const uint16_t value = rvlax_device_get16(&v->device, offset);
        if (value != v->seen[offset / 2u]) {
            write_u16(rx, voice_word(rx, index, area + offset), value);
            v->seen[offset / 2u] = value;
        }
    }
    write_u32(rx, voice_word(rx, index, rx->layout.flag_word), 0);
}

/** Returns the guest address of the exchange block of an aux bus: three pointers, then the left, right and surround
 * buffers. */
static uint32_t aux_block(const Rvlax* rx, uint32_t bus) {
    return rx->wiring.output_base + RVLAX_BUFFERS * RVLAX_FRAME_BYTES + bus * RVLAX_AUX_STRIDE;
}

/** Returns the guest address of channel (0 left, 1 right, 2 surround) of an aux bus's exchange block. */
static uint32_t aux_buffer(const Rvlax* rx, uint32_t bus, uint32_t channel) {
    return aux_block(rx, bus) + RVLAX_AUX_POINTER_BYTES + channel * 4u * RVLAX_FRAME_PAIRS;
}

/**
 * Sends one aux bus through its registered callback and mixes what comes back into the main accumulators, scaled by the
 * bus's return volume ramped from its value of the previous frame. A bus without a callback is discarded, as is one
 * whose callback is refused or does not return. Returns false when the callback re-initialised or quit the library,
 * which ends the frame.
 */
static bool run_aux(Rvlax* rx, uint32_t bus) {
    const int32_t previous = rx->aux_previous[bus];
    const int32_t current = rx->aux_volume[bus];
    rx->aux_previous[bus] = rx->aux_volume[bus];
    const uint32_t callback = rx->aux_callback[bus];
    if (!callback)
        return true;
    const uint64_t epoch = rx->epoch;
    write_u32(rx, aux_block(rx, bus) + 4u * RVLAX_CHANNELS, 0);
    for (uint32_t channel = 0; channel < RVLAX_CHANNELS; channel++) {
        write_u32(rx, aux_block(rx, bus) + 4u * channel, aux_buffer(rx, bus, channel));
        for (uint32_t j = 0; j < RVLAX_FRAME_PAIRS; j++)
            write_u32(rx, aux_buffer(rx, bus, channel) + 4u * j,
                      (uint32_t)rx->acc[rvlax_acc_index(1u + bus, channel)][j]);
    }
    const uint32_t args[2] = {aux_block(rx, bus), rx->aux_context[bus]};
    const CallResult result = guest_call(rx, callback, args, 2);
    if (!rx->initialised || rx->epoch != epoch)
        return false;
    if (result != CALL_RETURNED) {
        rx->counters.aux_refused[bus]++;
        if (result == CALL_NOT_RETURNED && rx->aux_callback[bus] == callback)
            rx->aux_callback[bus] = 0;
        return true;
    }
    rx->counters.aux_calls[bus]++;
    for (uint32_t channel = 0; channel < RVLAX_CHANNELS; channel++)
        for (uint32_t j = 0; j < RVLAX_FRAME_PAIRS; j++) {
            const int64_t value = (int32_t)rx->guest.load32(rx->guest.ctx, aux_buffer(rx, bus, channel) + 4u * j);
            int32_t* target = &rx->acc[rvlax_acc_index(0, channel)][j];
            *target = saturate_accumulator((int64_t)*target + ((value * ramp_volume(previous, current, j)) >> 15));
        }
    return true;
}

static uint16_t dsp_load16(void* ctx, uint32_t where) {
    const Rvlax* rx = (const Rvlax*)ctx;
    return rx->guest.load16(rx->guest.ctx, where);
}

/** Runs one audio frame; rvlax_frame guards it against nesting. */
static void frame_body(Rvlax* rx) {
    if (!rx->initialised) {
        rx->counters.calls_while_idle++;
        return;
    }
    const uint64_t epoch = rx->epoch;
    rx->counters.frames++;
    if (rx->frame_callback) {
        const uint32_t callback = rx->frame_callback;
        if (guest_call(rx, callback, NULL, 0) == CALL_NOT_RETURNED && rx->epoch == epoch &&
            rx->frame_callback == callback)
            rx->frame_callback = 0;
    }
    if (!rx->initialised || rx->epoch != epoch)
        return;
    for (uint32_t i = 0; i < rx->layout.count; i++)
        if (rx->voices[i].state == RVLAX_VOICE_OWNED)
            apply_voice(rx, i);
    start_accumulators(rx);
    const RvlaxDspEnv env = {rx, dsp_load16, rx->taps, &rx->counters.dsp};
    for (uint32_t i = 0; i < rx->layout.count; i++)
        if (rx->voices[i].state == RVLAX_VOICE_OWNED)
            rvlax_dsp_process(&rx->voices[i].device, &env, rx->acc, rx->remote_acc);
    for (uint32_t i = 0; i < rx->layout.count; i++)
        if (rx->voices[i].state == RVLAX_VOICE_OWNED)
            write_back(rx, i);
    for (uint32_t bus = 0; bus < RVLAX_AUX_BUSES; bus++)
        if (!run_aux(rx, bus))
            return;
    for (uint32_t j = 0; j < RVLAX_REMOTE_PER_FRAME; j++) {
        int16_t samples[RVLAX_REMOTE_CHANNELS];
        for (uint32_t channel = 0; channel < RVLAX_REMOTE_CHANNELS; channel++)
            samples[channel] = (int16_t)clamp_sample(rx->remote_acc[2u * channel][j]);
        rvlax_remote_append(rx, samples);
    }
    rx->counters.mode_frames[rx->mode < RVLAX_MODES - 1u ? rx->mode : RVLAX_MODES - 1u]++;
    arm_next_buffer(rx, true);
}

void rvlax_frame(Rvlax* rx) {
    if (rx->in_frame) {
        rx->counters.nested_frames_refused++;
        return;
    }
    rx->in_frame = true;
    frame_body(rx);
    rx->in_frame = false;
}

/** Returns true when the guest range can be accessed. */
static bool is_mapped(const Rvlax* rx, uint32_t where, uint32_t size) {
    return !rx->guest.mapped || rx->guest.mapped(rx->guest.ctx, where, size);
}

/** Removes the clear mask of setter from the flag word of voice and adds its set mask. */
static void mark_change(Rvlax* rx, RvlaxSetter setter, uint32_t voice) {
    const RvlaxSetterEntry* entry = &rx->layout.setters[setter];
    const uint32_t address = voice + rx->layout.flag_word;
    const uint32_t flag = rx->guest.load32(rx->guest.ctx, address);
    write_u32(rx, address, (flag & ~entry->clear) | entry->set);
}

/**
 * Finishes a setter call that stores count words at a parameter-area offset of voice and then updates the flag word;
 * nothing is stored when either place cannot be accessed.
 */
static void set_words(Rvlax* rx, RvlaxSetter setter, uint32_t voice, uint32_t offset, const uint16_t* words,
                      uint32_t count) {
    rx->counters.setter_calls++;
    const uint32_t base = voice + rx->layout.param_area + offset;
    if ((count && !is_mapped(rx, base, 2u * count)) || !is_mapped(rx, voice + rx->layout.flag_word, 4u)) {
        rx->counters.setter_bad_pointers++;
        return;
    }
    for (uint32_t i = 0; i < count; i++)
        write_u16(rx, base + 2u * i, words[i]);
    mark_change(rx, setter, voice);
}

/** Reads count halfwords of a source structure; an inaccessible one counts as a refused call and returns false. */
static bool read_source(Rvlax* rx, uint32_t source, uint16_t* words, uint32_t count) {
    if (!is_mapped(rx, source, 2u * count)) {
        rx->counters.setter_calls++;
        rx->counters.setter_bad_pointers++;
        return false;
    }
    for (uint32_t i = 0; i < count; i++)
        words[i] = rx->guest.load16(rx->guest.ctx, source + 2u * i);
    return true;
}

/** A setter that copies a structure of count halfwords to a parameter-area offset. */
static void copy_structure(Rvlax* rx, RvlaxSetter setter, uint32_t voice, uint32_t offset, uint32_t source,
                           uint32_t count) {
    uint16_t words[SOURCE_WORDS_MAX];
    if (read_source(rx, source, words, count))
        set_words(rx, setter, voice, offset, words, count);
}

void rvlax_set_voice_state(Rvlax* rx, uint32_t voice, uint32_t state) {
    rx->counters.setter_calls++;
    const uint32_t field = voice + rx->layout.param_area + RVLAX_PARAM_RUNNING;
    if (!is_mapped(rx, field, 2u)) {
        rx->counters.setter_bad_pointers++;
        return;
    }
    if (state == rx->guest.load16(rx->guest.ctx, field))
        return;
    const uint32_t pending = voice + rx->layout.stop_pending_word;
    if (!is_mapped(rx, voice + rx->layout.flag_word, 4u) || (!state && !is_mapped(rx, pending, 4u))) {
        rx->counters.setter_bad_pointers++;
        return;
    }
    write_u16(rx, field, (uint16_t)state);
    if (!state)
        write_u32(rx, pending, 1u);
    mark_change(rx, RVLAX_SETTER_STATE, voice);
}

void rvlax_set_voice_type(Rvlax* rx, uint32_t voice, uint16_t type) {
    set_words(rx, RVLAX_SETTER_TYPE, voice, RVLAX_PARAM_STREAM, &type, 1);
}

void rvlax_set_voice_src_type(Rvlax* rx, uint32_t voice, uint32_t type) {
    static const struct {
        uint16_t words[2];
        uint16_t count;
    } converters[] = {{{2, 0}, 1}, {{1, 0}, 1}, {{0, 0}, 2}, {{0, 1}, 2}, {{0, 2}, 2}};
    const bool known = type < sizeof(converters) / sizeof(converters[0]);
    set_words(rx, RVLAX_SETTER_SRC_TYPE, voice, RVLAX_PARAM_CONVERTER_TYPE, known ? converters[type].words : NULL,
              known ? converters[type].count : 0u);
}

void rvlax_set_voice_addr(Rvlax* rx, uint32_t voice, uint32_t source) {
    uint16_t words[ADDRESS_PCM_WORDS] = {0};
    if (!read_source(rx, source, words, ADDRESS_WORDS))
        return;
    const uint16_t format = words[(RVLAX_PARAM_FORMAT - RVLAX_PARAM_LOOP_FLAG) / 2u];
    uint32_t count = ADDRESS_WORDS;
    if (format == FORMAT_PCM16 || format == FORMAT_PCM8) {
        words[(RVLAX_PARAM_GAIN - RVLAX_PARAM_LOOP_FLAG) / 2u] = format == FORMAT_PCM16 ? GAIN_PCM16 : GAIN_PCM8;
        count = ADDRESS_PCM_WORDS;
    }
    set_words(rx, RVLAX_SETTER_ADDR, voice, RVLAX_PARAM_LOOP_FLAG, words, count);
}

void rvlax_set_voice_current_addr(Rvlax* rx, uint32_t voice, uint32_t address) {
    const uint16_t words[2] = {(uint16_t)(address >> 16), (uint16_t)address};
    set_words(rx, RVLAX_SETTER_CURRENT_ADDR, voice, RVLAX_PARAM_CURRENT_ADDRESS, words, 2);
}

void rvlax_set_voice_adpcm(Rvlax* rx, uint32_t voice, uint32_t source) {
    copy_structure(rx, RVLAX_SETTER_ADPCM, voice, RVLAX_PARAM_ADPCM_COEFS, source, ADPCM_WORDS);
}

void rvlax_set_voice_adpcm_loop(Rvlax* rx, uint32_t voice, uint32_t source) {
    copy_structure(rx, RVLAX_SETTER_ADPCM_LOOP, voice, RVLAX_PARAM_LOOP_PRED_SCALE, source, ADPCM_LOOP_WORDS);
}

void rvlax_set_voice_src(Rvlax* rx, uint32_t voice, uint32_t source) {
    copy_structure(rx, RVLAX_SETTER_SRC, voice, RVLAX_PARAM_RATIO, source, CONVERTER_WORDS);
}

/** Converts a conversion ratio to 16.16, saturating to the unsigned 32-bit range; NaN gives the upper limit. */
static uint32_t ratio_to_fixed(float ratio) {
    const double scaled = (double)ratio * 65536.0;
    if (isnan(scaled) || scaled >= 4294967296.0)
        return 0xFFFFFFFFu;
    if (scaled <= 0.0)
        return 0u;
    return (uint32_t)scaled;
}

void rvlax_set_voice_src_ratio(Rvlax* rx, uint32_t voice, float ratio) {
    const uint32_t fixed = ratio_to_fixed(ratio);
    const uint16_t words[2] = {(uint16_t)(fixed >> 16), (uint16_t)fixed};
    set_words(rx, RVLAX_SETTER_SRC_RATIO, voice, RVLAX_PARAM_RATIO, words, 2);
}

void rvlax_set_voice_lpf(Rvlax* rx, uint32_t voice, uint32_t source) {
    copy_structure(rx, RVLAX_SETTER_LPF, voice, RVLAX_PARAM_LOWPASS_ON, source, LOWPASS_WORDS);
}

void rvlax_set_voice_lpf_coefs(Rvlax* rx, uint32_t voice, uint16_t a0, uint16_t b0) {
    const uint16_t words[2] = {a0, b0};
    set_words(rx, RVLAX_SETTER_LPF_COEFS, voice, PARAM_LOWPASS_COEFS, words, 2);
}

void rvlax_set_voice_biquad(Rvlax* rx, uint32_t voice, uint32_t source) {
    copy_structure(rx, RVLAX_SETTER_BIQUAD, voice, RVLAX_PARAM_BIQUAD_ON, source, BIQUAD_WORDS);
}

void rvlax_set_voice_biquad_coefs(Rvlax* rx, uint32_t voice, const uint16_t coefs[5]) {
    set_words(rx, RVLAX_SETTER_BIQUAD_COEFS, voice, PARAM_BIQUAD_COEFS, coefs, 5);
}

void rvlax_set_voice_rmt_on(Rvlax* rx, uint32_t voice, uint16_t on) {
    set_words(rx, RVLAX_SETTER_RMT_ON, voice, RVLAX_PARAM_REMOTE_ON, &on, 1);
}

void rvlax_lpf_coefs(uint16_t freq, uint16_t* a0, uint16_t* b0) {
    const float angle = 0x1.921fb6p+2f * (float)freq / 32000.0f;
    const float c = 2.0f - (float)cos((double)angle);
    const float gain = c - sqrtf(c * c - 1.0f);
    const uint32_t q = (uint32_t)(gain * 32768.0f);
    *b0 = (uint16_t)q;
    *a0 = (uint16_t)(32767u - q);
}

void rvlax_get_lpf_coefs(Rvlax* rx, uint16_t freq, uint32_t a0_pointer, uint32_t b0_pointer) {
    rx->counters.setter_calls++;
    if (!is_mapped(rx, a0_pointer, 2u) || !is_mapped(rx, b0_pointer, 2u)) {
        rx->counters.setter_bad_pointers++;
        return;
    }
    uint16_t a0 = 0;
    uint16_t b0 = 0;
    rvlax_lpf_coefs(freq, &a0, &b0);
    write_u16(rx, a0_pointer, a0);
    write_u16(rx, b0_pointer, b0);
}

uint32_t rvlax_owned_count(const Rvlax* rx) {
    uint32_t owned = 0;
    for (uint32_t i = 0; i < rx->layout.count; i++)
        if (rx->voices[i].state == RVLAX_VOICE_OWNED)
            owned++;
    return owned;
}

const RvlaxDevice* rvlax_device(const Rvlax* rx, uint32_t index) {
    return index < rx->layout.count ? &rx->voices[index].device : NULL;
}

int32_t rvlax_accumulator(const Rvlax* rx, uint32_t bus, uint32_t channel, uint32_t sample) {
    if (bus >= RVLAX_BUSES || channel >= RVLAX_CHANNELS || sample >= RVLAX_DSP_SAMPLES)
        return 0;
    return rx->acc[rvlax_acc_index(bus, channel)][sample];
}

int32_t rvlax_remote_accumulator(const Rvlax* rx, uint32_t slot, uint32_t sample) {
    if (slot >= RVLAX_REMOTE_ACCUMULATORS || sample >= RVLAX_DSP_REMOTE_SAMPLES)
        return 0;
    return rx->remote_acc[slot][sample];
}

int32_t rvlax_remote_depop_value(const Rvlax* rx, uint32_t slot) {
    return slot < RVLAX_REMOTE_ACCUMULATORS ? rx->remote_depop[slot] : 0;
}

int32_t rvlax_depop_value(const Rvlax* rx, uint32_t slot) {
    return slot < RVLAX_ACCUMULATORS ? rx->depop[slot] : 0;
}

/** Prints the unmapped line of the report: mask, voice-frames and take-all events of every bit seen, or none. */
static void report_unmapped(const RvlaxCounters* c) {
    printf("rvlax unmapped:");
    bool any = false;
    for (uint32_t bit = 0; bit < RVLAX_FLAG_BITS; bit++) {
        if (!c->unmapped_bit_voice_frames[bit])
            continue;
        printf("%s 0x%08x %" PRIu64 " voice-frames (%" PRIu64 " take-all)", any ? "," : "", 1u << bit,
               c->unmapped_bit_voice_frames[bit], c->take_all_bit_events[bit]);
        any = true;
    }
    printf("%s\n", any ? "" : " none");
}

/** Prints one labelled row of signed values. */
static void dump_values(const char* label, const int32_t* values, uint32_t count) {
    printf("rvlax depop   : %s", label);
    for (uint32_t i = 0; i < count; i++)
        printf(" %" PRId32, values[i]);
    printf("\n");
}

void rvlax_dump(const Rvlax* rx) {
    dump_values("main and aux", rx->depop, RVLAX_ACCUMULATORS);
    dump_values("Remote", rx->remote_depop, RVLAX_REMOTE_ACCUMULATORS);
    for (uint32_t i = 0; i < rx->layout.count; i++) {
        if (rx->voices[i].state != RVLAX_VOICE_OWNED)
            continue;
        for (uint32_t w = 0; w < RVLAX_DEVICE_WORDS; w++) {
            if (w % 16u == 0u)
                printf("rvlax device  : voice %u +0x%03x", i, 2u * w);
            printf(" %04x", rx->voices[i].device.w[w]);
            if (w % 16u == 15u || w == RVLAX_DEVICE_WORDS - 1u)
                printf("\n");
        }
    }
}

void rvlax_report(const Rvlax* rx) {
    const RvlaxCounters* c = &rx->counters;
    printf("rvlax         : %" PRIu64 " frames, %" PRIu64 " voices dropped, %" PRIu64 " acquires refused, %" PRIu64
           " frees ignored, %" PRIu64 " priority sets ignored\n",
           c->frames, c->voices_dropped, c->acquire_refused, c->free_ignored, c->priority_ignored);
    printf("rvlax voices  : %u owned now (peak %u), %" PRIu64 " acquired, %" PRIu64 " freed\n", rvlax_owned_count(rx),
           c->owned_peak, c->voices_acquired, c->voices_freed);
    printf("rvlax output  : %" PRIu64 " frames with sound, peak %u\n", c->sounding_frames, c->output_peak);
    printf("rvlax mix     : aux calls %" PRIu64 "/%" PRIu64 "/%" PRIu64 " (A/B/C), aux refused or not returned %" PRIu64
           "/%" PRIu64 "/%" PRIu64 ", mode frames %" PRIu64 " stereo %" PRIu64 " surround %" PRIu64 " DPL2 %" PRIu64
           " other, voice-frames with low-pass %" PRIu64 " biquad %" PRIu64 "\n",
           c->aux_calls[0], c->aux_calls[1], c->aux_calls[2], c->aux_refused[0], c->aux_refused[1], c->aux_refused[2],
           c->mode_frames[0], c->mode_frames[1], c->mode_frames[2], c->mode_frames[3], c->dsp.lowpass_voices,
           c->dsp.biquad_voices);
    printf("rvlax frames  : %" PRIu64 " voice-frames processed, %" PRIu64 " client stops, %" PRIu64
           " unmapped-bit events, %" PRIu64 " take-all events, %" PRIu64 " PCM gain zero\n",
           c->dsp.voices, c->client_stops, c->unmapped_bit_events, c->take_all_events, c->dsp.pcm_gain_zero);
    report_unmapped(c);
    printf("rvlax gaps    : %" PRIu64 " bad sample addresses, %" PRIu64 " unsupported formats, %" PRIu64
           " unknown converters, %" PRIu64 " clamped ratios, %" PRIu64 " unknown coefficient sets, %" PRIu64
           " initial-delay, %" PRIu64 " Remote voices processed (low-pass %" PRIu64 ", biquad %" PRIu64 ")\n",
           c->dsp.bad_sample_address, c->dsp.unsupported_format, c->dsp.unknown_converter, c->dsp.ratio_clamped,
           c->dsp.unknown_coef_set, c->dsp.delay_on, c->dsp.remote_voices, c->dsp.remote_lowpass, c->dsp.remote_biquad);
    printf("rvlax faults  : %" PRIu64 " bad voice pointers, %" PRIu64 " bad arguments, %" PRIu64
           " guest calls not returned, %" PRIu64 " refused by the depth bound, %" PRIu64
           " nested frames refused, %" PRIu64 " calls while idle\n",
           c->bad_voice_pointers, c->bad_arguments, c->calls_not_returned, c->depth_refused, c->nested_frames_refused,
           c->calls_while_idle);
}
