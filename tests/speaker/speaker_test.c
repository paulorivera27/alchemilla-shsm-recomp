// SPDX-License-Identifier: GPL-3.0-or-later
#include "speaker.h"
#include "test_util.h"

#include <math.h>
#include <string.h>

#define OUT_RATE 32000u
#define BLOCK 320u
#define PACKET 40u
#define BUFFER_A 0x80300000u
#define BUFFER_B 0x80300020u
#define AMPLITUDE 10000.0f
#define SINE_HZ 500.0

/** Fills a packet of made-up PCM: a sine of SINE_HZ at 6 kHz, continuing from sample index start. */
static void sine_packet(int16_t* pcm, uint32_t start) {
    for (uint32_t i = 0; i < PACKET; i++)
        pcm[i] = (int16_t)lrint(AMPLITUDE * sin(2.0 * M_PI * SINE_HZ * (double)(start + i) / SPEAKER_RATE_HZ));
}

/** V9: made-up PCM queued through path (a) comes out of the mixer at the host rate with its frequency kept. */
static void test_sine(void) {
    Speaker sp;
    speaker_init(&sp, true, 100, SPEAKER_VOLUME_FULL);
    speaker_set_live(&sp, true);
    static int16_t out[OUT_RATE * 2u];
    memset(out, 0, sizeof(out));
    uint32_t made = 0;
    uint32_t frames = 0;
    bool paired = true;
    while (frames + BLOCK <= OUT_RATE) {
        while (sp.q[0].count < 3u * PACKET) {
            int16_t pcm[PACKET];
            sine_packet(pcm, made);
            made += PACKET;
            const uint32_t buffer = made / PACKET % 2u ? BUFFER_A : BUFFER_B;
            speaker_note_encode(&sp, buffer, pcm, PACKET);
            paired = paired && speaker_note_send(&sp, 0, buffer, PACKET / 2u);
        }
        speaker_mix(&sp, out + frames * 2u, BLOCK, OUT_RATE);
        frames += BLOCK;
    }
    check(paired && sp.unpaired == 0, "V9 every send pairs with the encoder call of its buffer");
    uint32_t crossings = 0;
    const uint32_t skip = OUT_RATE / 10u;
    for (uint32_t f = skip + 1u; f < frames; f++)
        if ((out[(f - 1u) * 2u] < 0) != (out[f * 2u] < 0))
            crossings++;
    const double seconds = (double)(frames - skip - 1u) / OUT_RATE;
    const double hz = crossings / 2.0 / seconds;
    check(fabs(hz - SINE_HZ) <= SINE_HZ * 0.01, "V9 the frequency is kept within 1 %");
    bool stereo = true;
    int16_t largest = 0;
    for (uint32_t f = 0; f < frames; f++) {
        stereo = stereo && out[f * 2u] == out[f * 2u + 1u];
        if (out[f * 2u] > largest)
            largest = out[f * 2u];
    }
    check(stereo, "the speaker is mixed into both output channels");
    check(largest > 9000 && largest <= 10000, "at full volume and 100 % the level is kept");
    check(sp.q[0].underruns == 0 && sp.q[0].dropped == 0, "no underrun and no drop while fed in time");
    check(sp.q[0].played + sp.q[0].count == sp.q[0].queued, "every queued sample is played or still queued");
}

/** V25: mute, off and disconnect empty the queue and count; a muted send queues nothing; a 0-sample encoder call. */
static void test_gating(void) {
    Speaker sp;
    int16_t pcm[PACKET];
    sine_packet(pcm, 0);
    int16_t block[BLOCK * 2u];
    speaker_init(&sp, true, 100, SPEAKER_VOLUME_FULL);
    speaker_set_live(&sp, true);
    speaker_command(&sp, 0, SPEAKER_COMMAND_ON);
    for (int i = 0; i < 4; i++)
        speaker_queue(&sp, 0, pcm, PACKET);
    speaker_mix(&sp, block, BLOCK, OUT_RATE);
    const uint32_t waiting = sp.q[0].count;
    check(sp.q[0].playing && waiting > 0, "V25 on and not muted, the queue plays");
    speaker_command(&sp, 0, SPEAKER_COMMAND_MUTE);
    check(sp.q[0].count == 0 && sp.q[0].discarded == waiting && !sp.q[0].playing, "V25 mute empties the queue");
    speaker_command(&sp, 0, SPEAKER_COMMAND_PLAY);
    speaker_note_encode(&sp, BUFFER_A, pcm, PACKET);
    check(speaker_note_send(&sp, 0, BUFFER_A, PACKET / 2u) && sp.paired == 1,
          "V25 a muted send pairs as an unmuted one; play leaves it muted");
    check(sp.q[0].count == 0 && sp.q[0].muted_samples == PACKET, "V25 and queues nothing, counted as muted");
    speaker_command(&sp, 0, SPEAKER_COMMAND_UNMUTE);
    check(sp.q[0].count == 0, "V25 after unmute the muted samples are not played");
    speaker_queue(&sp, 0, pcm, PACKET);
    memset(block, 0, sizeof(block));
    speaker_mix(&sp, block, BLOCK, OUT_RATE);
    check(sp.q[0].count == PACKET && !sp.q[0].playing, "V25 and playback waits for the start amount again");
    speaker_command(&sp, 0, SPEAKER_COMMAND_OFF);
    check(sp.q[0].count == 0 && sp.q[0].discarded == waiting + PACKET, "V25 off empties the queue");
    speaker_command(&sp, 0, SPEAKER_COMMAND_MUTE);
    speaker_command(&sp, 0, SPEAKER_COMMAND_ON_ALIAS);
    speaker_queue(&sp, 0, pcm, PACKET);
    check(sp.q[0].count == PACKET, "on unmutes");
    speaker_disconnect(&sp, 0);
    check(sp.q[0].count == 0 && sp.q[0].discarded == waiting + 2u * PACKET, "V25 a disconnect empties the queue");
    speaker_command(&sp, 0, SPEAKER_COMMAND_MUTE);
    speaker_disconnect(&sp, 0);
    speaker_queue(&sp, 0, pcm, PACKET);
    check(sp.q[0].count == PACKET, "a disconnect clears the mute");
    check(sp.q[0].underruns == 0, "V25 none of these is an underrun");

    speaker_init(&sp, true, 100, SPEAKER_VOLUME_FULL);
    speaker_note_encode(&sp, BUFFER_A, pcm, PACKET);
    speaker_note_encode(&sp, BUFFER_A, NULL, 0);
    check(sp.encodes == 2 && sp.empty_encodes == 1, "a call without samples is counted apart");
    check(speaker_note_send(&sp, 0, BUFFER_A, PACKET / 2u), "and leaves the buffer's samples");
}

/** The muted samples' non-zero count and peak, and mute honoured against ignored. */
static void test_mute_setting(void) {
    static const int16_t pcm[PACKET] = {0, 100, -300, 200};
    static const int16_t zeros[PACKET];
    static const int16_t lowest[1] = {INT16_MIN};
    Speaker sp;
    speaker_init(&sp, true, 100, SPEAKER_VOLUME_FULL);
    speaker_set_live(&sp, true);
    speaker_command(&sp, 0, SPEAKER_COMMAND_MUTE);
    speaker_queue(&sp, 0, zeros, PACKET);
    check(sp.q[0].muted_samples == PACKET && sp.q[0].muted_nonzero == 0 && sp.q[0].muted_peak == 0,
          "muted silence has no non-zero sample and no peak");
    speaker_queue(&sp, 0, pcm, PACKET);
    check(sp.q[0].muted_samples == 2u * PACKET && sp.q[0].muted_nonzero == 3 && sp.q[0].muted_peak == 300,
          "muted sound is counted with its non-zero samples and peak");
    speaker_queue(&sp, 0, lowest, 1);
    check(sp.q[0].muted_peak == 32768u, "the peak of the most negative sample is 32768");
    check(sp.q[0].count == 0 && sp.q[0].queued == 0, "honoured, nothing muted is queued");

    speaker_init(&sp, true, 100, SPEAKER_VOLUME_FULL);
    speaker_set_live(&sp, true);
    speaker_set_mute_ignored(&sp, true);
    speaker_queue(&sp, 0, pcm, PACKET);
    speaker_command(&sp, 0, SPEAKER_COMMAND_MUTE);
    check(sp.q[0].count == PACKET && sp.q[0].discarded == 0, "ignored, mute keeps the queue");
    speaker_queue(&sp, 0, pcm, PACKET);
    check(sp.q[0].count == 2u * PACKET, "ignored, a muted send is queued");
    check(sp.q[0].muted_samples == PACKET && sp.q[0].muted_nonzero == 3 && sp.q[0].muted_peak == 300,
          "and still counted as sent while muted");
    speaker_command(&sp, 0, SPEAKER_COMMAND_OFF);
    check(sp.q[0].count == 0 && sp.q[0].discarded == 2u * PACKET, "ignored, off still empties the queue");
}

/** Queue rules: nothing without a live output, the 200 ms cap, priming and underruns, pairing misses, gain. */
static void test_queue(void) {
    Speaker sp;
    int16_t pcm[PACKET];
    sine_packet(pcm, 0);
    speaker_init(&sp, true, 100, SPEAKER_VOLUME_FULL);
    speaker_note_encode(&sp, BUFFER_A, pcm, PACKET);
    check(speaker_note_send(&sp, 0, BUFFER_A, PACKET / 2u), "a send pairs without a live output");
    check(sp.q[0].queued == 0, "without a live output nothing is queued");
    check(!speaker_note_send(&sp, 0, BUFFER_A, PACKET / 2u) && sp.unpaired == 1, "a tap is used once");
    speaker_note_encode(&sp, BUFFER_A, pcm, PACKET);
    check(!speaker_note_send(&sp, 0, BUFFER_B, PACKET / 2u), "a send of another buffer does not pair");
    check(!speaker_note_send(&sp, 0, BUFFER_A, PACKET / 4u), "a send whose length does not match does not pair");

    speaker_set_live(&sp, true);
    for (uint32_t i = 0; i < 1300u / 10u; i++)
        speaker_queue(&sp, 1, pcm, 10);
    check(sp.q[1].count == SPEAKER_QUEUE_MAX && sp.q[1].dropped == 100, "above 200 ms the oldest samples are dropped");

    speaker_init(&sp, true, 100, SPEAKER_VOLUME_FULL);
    speaker_set_live(&sp, true);
    int16_t block[BLOCK * 2u];
    speaker_queue(&sp, 0, pcm, PACKET);
    memset(block, 0, sizeof(block));
    speaker_mix(&sp, block, BLOCK, OUT_RATE);
    bool silent = true;
    for (uint32_t i = 0; i < BLOCK * 2u; i++)
        silent = silent && block[i] == 0;
    check(silent && sp.q[0].played == 0, "a queue below the priming level does not play");
    speaker_queue(&sp, 0, pcm, PACKET);
    speaker_queue(&sp, 0, pcm, PACKET);
    speaker_mix(&sp, block, BLOCK, OUT_RATE);
    speaker_mix(&sp, block, BLOCK, OUT_RATE);
    check(sp.q[0].underruns == 1 && !sp.q[0].playing && sp.q[0].count == 0, "a queue that runs dry stops, counted");
    speaker_queue(&sp, 0, pcm, PACKET);
    const uint64_t played = sp.q[0].played;
    speaker_mix(&sp, block, BLOCK, OUT_RATE);
    check(sp.q[0].played == played, "after an underrun it waits for the priming level again");

    speaker_init(&sp, true, 100, 0);
    speaker_set_live(&sp, true);
    for (int i = 0; i < 4; i++)
        speaker_queue(&sp, 0, pcm, PACKET);
    memset(block, 0, sizeof(block));
    speaker_mix(&sp, block, BLOCK, OUT_RATE);
    silent = true;
    for (uint32_t i = 0; i < BLOCK * 2u; i++)
        silent = silent && block[i] == 0;
    check(silent && sp.q[0].played > 0, "at volume 0 the queue drains silently");

    speaker_init(&sp, false, 100, SPEAKER_VOLUME_FULL);
    speaker_set_live(&sp, true);
    speaker_queue(&sp, 0, pcm, PACKET);
    check(sp.q[0].queued == 0, "with the speaker setting off nothing is queued");

    speaker_init(&sp, true, 100, SPEAKER_VOLUME_FULL);
    for (uint32_t i = 0; i < SPEAKER_TAPS + 1u; i++)
        speaker_note_encode(&sp, BUFFER_A + i * 0x40u, pcm, PACKET);
    check(sp.overwritten == 1 && sp.encodes == SPEAKER_TAPS + 1u, "more encoder calls than taps overwrite the oldest");
}

int main(void) {
    test_sine();
    test_gating();
    test_mute_setting();
    test_queue();
    return test_finish("speaker test passed");
}
