// SPDX-License-Identifier: GPL-3.0-or-later
#include "speaker.h"

#include <string.h>

void speaker_init(Speaker* speaker, bool enabled, uint32_t gain_percent, uint32_t volume) {
    memset(speaker, 0, sizeof(*speaker));
    speaker->enabled = enabled;
    speaker->gain_percent = gain_percent;
    speaker->volume = volume;
}

void speaker_set_live(Speaker* speaker, bool live) {
    speaker->live = live;
}

void speaker_set_mute_ignored(Speaker* speaker, bool ignored) {
    speaker->mute_ignored = ignored;
}

void speaker_set_volume(Speaker* speaker, uint32_t volume) {
    speaker->volume = volume;
}

/** Empties q and counts its samples as discarded; playback waits for the start amount again. */
static void discard(SpeakerQueue* q) {
    q->discarded += q->count;
    q->head = 0;
    q->count = 0;
    q->playing = false;
    q->frac = 0;
}

void speaker_command(Speaker* speaker, uint32_t channel, uint32_t command) {
    if (channel >= SPEAKER_CHANNELS || command == SPEAKER_COMMAND_PLAY || command > SPEAKER_COMMAND_ON_ALIAS)
        return;
    SpeakerQueue* q = &speaker->q[channel];
    q->muted = command == SPEAKER_COMMAND_MUTE;
    if (command == SPEAKER_COMMAND_OFF || (command == SPEAKER_COMMAND_MUTE && !speaker->mute_ignored))
        discard(q);
}

void speaker_disconnect(Speaker* speaker, uint32_t channel) {
    if (channel >= SPEAKER_CHANNELS)
        return;
    speaker->q[channel].muted = false;
    discard(&speaker->q[channel]);
}

void speaker_note_encode(Speaker* speaker, uint32_t out, const int16_t* pcm, uint32_t count) {
    speaker->encodes++;
    if (!count) {
        speaker->empty_encodes++;
        return;
    }
    if (count > SPEAKER_TAP_SAMPLES)
        count = SPEAKER_TAP_SAMPLES;
    SpeakerTap* tap = NULL;
    for (uint32_t i = 0; i < SPEAKER_TAPS && !tap; i++)
        if (speaker->taps[i].used && speaker->taps[i].out == out)
            tap = &speaker->taps[i];
    for (uint32_t i = 0; i < SPEAKER_TAPS && !tap; i++)
        if (!speaker->taps[i].used)
            tap = &speaker->taps[i];
    if (!tap) {
        tap = &speaker->taps[speaker->tap_next];
        speaker->tap_next = (speaker->tap_next + 1u) % SPEAKER_TAPS;
        speaker->overwritten++;
    }
    tap->used = true;
    tap->out = out;
    tap->count = count;
    memcpy(tap->pcm, pcm, count * sizeof(int16_t));
}

bool speaker_note_send(Speaker* speaker, uint32_t channel, uint32_t buffer, uint32_t length) {
    for (uint32_t i = 0; i < SPEAKER_TAPS; i++) {
        SpeakerTap* tap = &speaker->taps[i];
        if (!tap->used || tap->out != buffer || tap->count != length * 2u)
            continue;
        tap->used = false;
        speaker->paired++;
        speaker_queue(speaker, channel, tap->pcm, tap->count);
        return true;
    }
    speaker->unpaired++;
    return false;
}

/** Counts n samples sent to a muted channel: all of them, those that are not 0 and the largest absolute value. */
static void count_muted(SpeakerQueue* q, const int16_t* pcm, uint32_t n) {
    q->muted_samples += n;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t level = (uint32_t)(pcm[i] < 0 ? -(int32_t)pcm[i] : pcm[i]);
        q->muted_nonzero += level != 0;
        if (level > q->muted_peak)
            q->muted_peak = level;
    }
}

void speaker_queue(Speaker* speaker, uint32_t channel, const int16_t* pcm, uint32_t n) {
    if (channel >= SPEAKER_CHANNELS)
        return;
    SpeakerQueue* q = &speaker->q[channel];
    if (q->muted) {
        count_muted(q, pcm, n);
        if (!speaker->mute_ignored)
            return;
    }
    if (!speaker->enabled || !speaker->live)
        return;
    for (uint32_t i = 0; i < n; i++) {
        if (q->count == SPEAKER_QUEUE_MAX) {
            q->head = (q->head + 1u) % SPEAKER_RING;
            q->count--;
            q->dropped++;
        }
        q->ring[(q->head + q->count) % SPEAKER_RING] = pcm[i];
        q->count++;
        q->queued++;
    }
}

/** Takes the oldest sample of q into out; false when q is empty. */
static bool take(SpeakerQueue* q, int16_t* out) {
    if (!q->count)
        return false;
    *out = q->ring[q->head];
    q->head = (q->head + 1u) % SPEAKER_RING;
    q->count--;
    q->played++;
    return true;
}

/** Clamps v to the s16 range. */
static int16_t clamp16(float v) {
    return v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : (int16_t)v;
}

void speaker_mix(Speaker* speaker, int16_t* stereo, uint32_t frames, uint32_t rate) {
    if (!speaker->enabled || !rate)
        return;
    const uint32_t volume = speaker->volume < SPEAKER_VOLUME_FULL ? speaker->volume : SPEAKER_VOLUME_FULL;
    const float gain = (float)volume / (float)SPEAKER_VOLUME_FULL * (float)speaker->gain_percent / 100.0f;
    const float step = (float)SPEAKER_RATE_HZ / (float)rate;
    for (uint32_t ch = 0; ch < SPEAKER_CHANNELS; ch++) {
        SpeakerQueue* q = &speaker->q[ch];
        if (!q->playing) {
            if (q->count < SPEAKER_PRIME)
                continue;
            take(q, &q->a);
            take(q, &q->b);
            q->frac = 0;
            q->playing = true;
        }
        for (uint32_t f = 0; f < frames && q->playing; f++) {
            const float v = ((float)q->a + ((float)q->b - (float)q->a) * q->frac) * gain;
            stereo[f * 2u] = clamp16((float)stereo[f * 2u] + v);
            stereo[f * 2u + 1u] = clamp16((float)stereo[f * 2u + 1u] + v);
            q->frac += step;
            while (q->frac >= 1.0f && q->playing) {
                q->frac -= 1.0f;
                q->a = q->b;
                if (!take(q, &q->b)) {
                    q->playing = false;
                    q->underruns++;
                }
            }
        }
    }
}

void speaker_report(const Speaker* speaker, FILE* out) {
    fprintf(out,
            "speaker       : %s, gain %u%%, volume %u, mute %s, live output %s, %llu encoder calls seen (%llu without "
            "samples), "
            "%llu sends paired, %llu unpaired, %llu encoder calls never sent (overwritten)\n",
            speaker->enabled ? "on" : "off", speaker->gain_percent, speaker->volume,
            speaker->mute_ignored ? "ignored" : "honoured", speaker->live ? "on" : "off",
            (unsigned long long)speaker->encodes, (unsigned long long)speaker->empty_encodes,
            (unsigned long long)speaker->paired, (unsigned long long)speaker->unpaired,
            (unsigned long long)speaker->overwritten);
    for (uint32_t ch = 0; ch < SPEAKER_CHANNELS; ch++) {
        const SpeakerQueue* q = &speaker->q[ch];
        if (!q->queued && !q->dropped && !q->discarded && !q->muted_samples)
            continue;
        fprintf(out,
                "speaker ch%u   : %llu samples queued, %llu played, %llu dropped (queue full), %llu discarded (mute, "
                "off, disconnect), %llu muted (%llu non-zero, peak %u), %llu underruns\n",
                ch, (unsigned long long)q->queued, (unsigned long long)q->played, (unsigned long long)q->dropped,
                (unsigned long long)q->discarded, (unsigned long long)q->muted_samples,
                (unsigned long long)q->muted_nonzero, q->muted_peak, (unsigned long long)q->underruns);
    }
}
