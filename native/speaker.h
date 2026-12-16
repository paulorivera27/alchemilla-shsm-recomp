// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_SPEAKER_H
#define THAWMERE_SPEAKER_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SPEAKER_CHANNELS 4u
#define SPEAKER_RATE_HZ 6000u
#define SPEAKER_QUEUE_MAX 1200u
#define SPEAKER_PRIME 120u
#define SPEAKER_RING 2048u
#define SPEAKER_TAPS 8u
#define SPEAKER_TAP_SAMPLES 64u
#define SPEAKER_VOLUME_FULL 127u

/** The PCM of one encoder call, kept until a send of its output buffer: the buffer's guest address and the samples. */
typedef struct SpeakerTap {
    bool used;
    uint32_t out;
    uint32_t count;
    int16_t pcm[SPEAKER_TAP_SAMPLES];
} SpeakerTap;

#define SPEAKER_COMMAND_OFF 0u
#define SPEAKER_COMMAND_ON 1u
#define SPEAKER_COMMAND_MUTE 2u
#define SPEAKER_COMMAND_UNMUTE 3u
#define SPEAKER_COMMAND_PLAY 4u
#define SPEAKER_COMMAND_ON_ALIAS 5u

/**
 * One channel's 6 kHz queue, whether it is muted, its resampler position and its counts; of the samples sent while
 * muted also how many are not 0 and the largest absolute value.
 */
typedef struct SpeakerQueue {
    int16_t ring[SPEAKER_RING];
    uint32_t head;
    uint32_t count;
    bool muted;
    bool playing;
    float frac;
    int16_t a;
    int16_t b;
    uint64_t queued;
    uint64_t played;
    uint64_t dropped;
    uint64_t discarded;
    uint64_t muted_samples;
    uint64_t muted_nonzero;
    uint32_t muted_peak;
    uint64_t underruns;
} SpeakerQueue;

/** The Remote speaker's host side (7.4 path (a)): taps, queues, gain and counts. */
typedef struct Speaker {
    SpeakerTap taps[SPEAKER_TAPS];
    uint32_t tap_next;
    SpeakerQueue q[SPEAKER_CHANNELS];
    bool enabled;
    bool live;
    bool mute_ignored;
    uint32_t gain_percent;
    uint32_t volume;
    uint64_t encodes;
    uint64_t empty_encodes;
    uint64_t paired;
    uint64_t unpaired;
    uint64_t overwritten;
} Speaker;

/**
 * Resets speaker: no taps, empty queues, the user setting (on or off, gain in percent), the console volume and mute
 * honoured.
 */
void speaker_init(Speaker* speaker, bool enabled, uint32_t gain_percent, uint32_t volume);

/** Sets whether a live output drains the queues (the window mode); without one nothing is queued. */
void speaker_set_live(Speaker* speaker, bool live);

/** Sets whether muting is ignored for what reaches the host: a muted channel then queues and plays as an unmuted one.
 */
void speaker_set_mute_ignored(Speaker* speaker, bool ignored);

/** Sets the speaker volume the callers set (the console's value, 0..255); gain is volume / 127, at most 1. */
void speaker_set_volume(Speaker* speaker, uint32_t volume);

/**
 * An accepted speaker command on channel: mute (2) mutes and, unless mute is ignored, empties the queue; off (0)
 * unmutes and empties it; on (1, 5) and unmute (3) unmute; play (4) changes nothing.
 */
void speaker_command(Speaker* speaker, uint32_t channel, uint32_t command);

/** The channel disconnected: it is unmuted and its queue emptied. */
void speaker_disconnect(Speaker* speaker, uint32_t channel);

/**
 * Notes an encoder call: count samples of pcm (host order) will be encoded into the guest buffer at out. A later call
 * for the same buffer replaces it; when every tap is in use the oldest is overwritten and counted. A call without
 * samples is only counted; pcm may then be NULL.
 */
void speaker_note_encode(Speaker* speaker, uint32_t out, const int16_t* pcm, uint32_t count);

/**
 * Notes an accepted send of length bytes from the guest buffer at buffer on channel: the PCM of the encoder call for
 * that buffer with two samples per byte goes to speaker_queue and its tap is freed, muted or not. Returns whether a tap
 * matched; a send without one is counted as unpaired.
 */
bool speaker_note_send(Speaker* speaker, uint32_t channel, uint32_t buffer, uint32_t length);

/**
 * Appends n samples to channel's queue; above SPEAKER_QUEUE_MAX samples the oldest are dropped and counted. While the
 * channel is muted the samples are counted as muted (with the non-zero ones and the peak) and, unless mute is ignored,
 * dropped for good; nothing is queued while the user setting is off or no live output exists.
 */
void speaker_queue(Speaker* speaker, uint32_t channel, const int16_t* pcm, uint32_t n);

/**
 * Mixes every playing queue into frames of interleaved stereo samples at rate Hz, resampled from 6 kHz (linear) and
 * scaled by the gain. A queue starts playing once it holds SPEAKER_PRIME samples; one that runs dry stops (counted as
 * an underrun) until it holds that many again.
 */
void speaker_mix(Speaker* speaker, int16_t* stereo, uint32_t frames, uint32_t rate);

/** Prints the speaker report lines. */
void speaker_report(const Speaker* speaker, FILE* out);

#ifdef __cplusplus
}
#endif

#endif
