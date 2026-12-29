// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_RVLAX_H
#define ALCHEMILLA_RVLAX_H

#include "rvlax_dsp.h"
#include "rvlax_layout.h"
#include "state_io.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RVLAX_FRAME_PAIRS 96u
#define RVLAX_FRAME_BYTES 0x180u
#define RVLAX_BUFFERS 3u
#define RVLAX_AUX_BUSES 3u
#define RVLAX_AUX_POINTER_BYTES 32u
#define RVLAX_AUX_STRIDE 0x4A0u
#define RVLAX_RESERVE_BYTES (RVLAX_BUFFERS * RVLAX_FRAME_BYTES + RVLAX_AUX_BUSES * RVLAX_AUX_STRIDE)
#define RVLAX_MODES 4u
#define RVLAX_REMOTE_CHANNELS 4u
#define RVLAX_REMOTE_PER_FRAME RVLAX_DSP_REMOTE_SAMPLES
#define RVLAX_REMOTE_CAPACITY 126u
#define RVLAX_CALL_DEPTH_MAX 4u
#define RVLAX_VOLUME_UNITY 0x8000u

#define RVLAX_DEPOP_SLOPE 32
#define RVLAX_REMOTE_DEPOP_SLOPE 171
#define RVLAX_FIRST_COMPARED_WORD 4u
#define RVLAX_FLAG_BITS 32u

#define RVLAX_POISON_NONE 0u
#define RVLAX_POISON_LINKS 1u
#define RVLAX_POISON_INTERNAL 2u

typedef struct RvlaxGuest {
    void* ctx;
    bool (*invoke)(void* ctx, uint32_t function, const uint32_t* args, uint32_t argc, uint32_t* result);
    void (*store16)(void* ctx, uint32_t where, uint16_t what);
    void (*store32)(void* ctx, uint32_t where, uint32_t what);
    uint16_t (*load16)(void* ctx, uint32_t where);
    uint32_t (*load32)(void* ctx, uint32_t where);
    bool (*read16_block)(void* ctx, uint32_t where, uint16_t* out, uint32_t count);
    bool (*mapped)(void* ctx, uint32_t where, uint32_t size);
} RvlaxGuest;

typedef struct RvlaxWiring {
    uint32_t ai_register_callback;
    uint32_t ai_init_dma;
    uint32_t ai_start_dma;
    uint32_t ai_stop_dma;
    uint32_t frame_function;
    uint32_t output_base;
} RvlaxWiring;

typedef struct RvlaxCounters {
    uint64_t frames;
    uint64_t bad_voice_pointers;
    uint64_t free_ignored;
    uint64_t priority_ignored;
    uint64_t acquire_refused;
    uint64_t bad_arguments;
    uint64_t voices_dropped;
    uint64_t calls_not_returned;
    uint64_t depth_refused;
    uint64_t nested_frames_refused;
    uint64_t calls_while_idle;
    uint64_t unmapped_bit_events;
    uint64_t take_all_events;
    uint64_t unmapped_bit_voice_frames[RVLAX_FLAG_BITS];
    uint64_t take_all_bit_events[RVLAX_FLAG_BITS];
    uint64_t client_stops;
    uint64_t voices_acquired;
    uint64_t voices_freed;
    uint32_t owned_peak;
    uint32_t output_peak;
    uint64_t sounding_frames;
    uint64_t aux_calls[RVLAX_AUX_BUSES];
    uint64_t aux_refused[RVLAX_AUX_BUSES];
    uint64_t mode_frames[RVLAX_MODES];
    uint64_t setter_calls;
    uint64_t setter_bad_pointers;
    RvlaxDspCounters dsp;
} RvlaxCounters;

typedef enum RvlaxVoiceState {
    RVLAX_VOICE_FREE = 0,
    RVLAX_VOICE_OWNED,
    RVLAX_VOICE_RESERVED,
} RvlaxVoiceState;

typedef struct RvlaxVoice {
    RvlaxVoiceState state;
    uint32_t priority;
    RvlaxDevice device;
    uint16_t seen[RVLAX_DEVICE_WORDS];
} RvlaxVoice;

typedef struct Rvlax {
    RvlaxGuest guest;
    RvlaxLayout layout;
    RvlaxWiring wiring;
    uint32_t poison;
    bool initialised;
    uint64_t epoch;
    RvlaxVoice voices[RVLAX_VOICES_MAX];
    uint32_t frame_callback;
    uint32_t aux_callback[RVLAX_AUX_BUSES];
    uint32_t aux_context[RVLAX_AUX_BUSES];
    uint32_t mode;
    uint16_t master_volume;
    uint16_t master_previous;
    uint16_t aux_volume[RVLAX_AUX_BUSES];
    uint16_t aux_previous[RVLAX_AUX_BUSES];
    uint32_t cycle_limit;
    uint32_t buffer_next;
    int32_t depop[RVLAX_ACCUMULATORS];
    int32_t acc[RVLAX_ACCUMULATORS][RVLAX_DSP_SAMPLES];
    int32_t remote_depop[RVLAX_REMOTE_ACCUMULATORS];
    int32_t remote_acc[RVLAX_REMOTE_ACCUMULATORS][RVLAX_DSP_REMOTE_SAMPLES];
    int32_t taps[RVLAX_TAP_SETS][RVLAX_TAP_PHASES][RVLAX_TAPS];
    uint32_t depth;
    bool in_frame;
    uint16_t remote[RVLAX_REMOTE_CHANNELS][RVLAX_REMOTE_CAPACITY];
    uint32_t remote_head;
    uint32_t remote_left;
    RvlaxCounters counters;
} Rvlax;

/**
 * Prepares the state with its guest access, validated layout and wiring (the guest functions and memory the output
 * path uses: output_base starts RVLAX_RESERVE_BYTES of guest memory, 32-byte aligned, holding RVLAX_BUFFERS output
 * buffers of RVLAX_FRAME_BYTES and then one block of RVLAX_AUX_STRIDE bytes per aux bus). AX is not
 * initialised afterwards. The AX-internal words init poisons are chosen with rvlax_set_poison (RVLAX_POISON_*).
 */
void rvlax_attach(Rvlax* rx, const RvlaxGuest* guest, const RvlaxLayout* layout, const RvlaxWiring* wiring);

/** Chooses which AX-internal words the next init fills with recognisable invalid values instead of zero. */
void rvlax_set_poison(Rvlax* rx, uint32_t poison);

/**
 * AXInit. No effect when already initialised. Otherwise frees every voice, zeroes every voice structure and gives
 * it its index word and the layout's reset flag word, clears callbacks, mode (0), volumes (unity), the cycle limit
 * and the Remote store, then registers the frame function as the AI DMA callback, arms the first silent output
 * buffer and starts the DMA, each through a guest call.
 */
void rvlax_init(Rvlax* rx);

/**
 * AXQuit. Does nothing when not initialised. Stops the DMA, clears the AI DMA callback, the frame and aux callbacks
 * and all voices; every other entry point is inactive until the next init. Makes no guest callback of its own.
 */
void rvlax_quit(Rvlax* rx);

/**
 * Saves or loads everything the library keeps apart from guest memory: voices, callbacks, volumes, mix and Remote
 * stores and counters. The guest access, layout, wiring, poison setting and conversion tables stay those of rx. A state
 * is refused while a frame or a guest call of the library is in progress, and when an index or count is out of range.
 */
void rvlax_state(Rvlax* rx, StateIo* io);

/** AXIsInit. */
bool rvlax_is_init(const Rvlax* rx);

/**
 * AXAcquireVoice. Hands out a free voice when there is one, always the free voice with the lowest index. When no
 * voice is free (a voice whose drop callback is still running does not count as free), only voices of lower priority
 * than the request are candidates: the one with the lowest priority is taken (the lowest index if several share it),
 * and its drop callback, if it has one, is called first with the voice as the single argument. Returns 0 when no voice
 * qualifies, when the library is not initialised, and when the library is quit or initialised again during the drop
 * callback. The returned voice carries the priority, callback and context given and has every optional stage off.
 */
uint32_t rvlax_acquire(Rvlax* rx, uint32_t priority, uint32_t callback, uint32_t context);

/** AXFreeVoice. A free, reserved or foreign pointer is ignored and counted. */
void rvlax_free(Rvlax* rx, uint32_t voice);

/** Changes the priority word and the host-side priority of an owned voice; anything else is counted and ignored. */
void rvlax_set_priority(Rvlax* rx, uint32_t voice, uint32_t priority);

/** AXRegisterCallback: stores the per-frame callback and returns the previous one (0 when idle). */
uint32_t rvlax_register_callback(Rvlax* rx, uint32_t callback);

/** Registers (callback, context) for aux bus 0, 1 or 2 (A, B, C); callback 0 unregisters. */
void rvlax_register_aux(Rvlax* rx, uint32_t bus, uint32_t callback, uint32_t context);

/** Writes the registered callback and context of an aux bus through the two guest pointers; a 0 pointer is skipped. */
void rvlax_get_aux(Rvlax* rx, uint32_t bus, uint32_t callback_pointer, uint32_t context_pointer);

void rvlax_set_mode(Rvlax* rx, uint32_t mode);
uint32_t rvlax_get_mode(const Rvlax* rx);
void rvlax_set_master_volume(Rvlax* rx, uint16_t volume);
uint16_t rvlax_get_master_volume(const Rvlax* rx);
void rvlax_set_aux_volume(Rvlax* rx, uint32_t bus, uint16_t volume);
uint16_t rvlax_get_aux_volume(const Rvlax* rx, uint32_t bus);
uint32_t rvlax_max_voices(const Rvlax* rx);
void rvlax_set_cycle_limit(Rvlax* rx, uint32_t limit);
uint32_t rvlax_get_cycle_limit(const Rvlax* rx);

/** Number of Remote samples produced and not yet consumed. */
uint32_t rvlax_remote_left(const Rvlax* rx);

/** Appends one sample per channel to the Remote store, discarding the oldest sample when it is full. */
void rvlax_remote_append(Rvlax* rx, const int16_t samples[RVLAX_REMOTE_CHANNELS]);

/** Copies min(count, left) oldest samples of a channel to the guest buffer as s16 without consuming; returns the count.
 */
uint32_t rvlax_remote_get(Rvlax* rx, uint32_t channel, uint32_t buffer, uint32_t count);

/** Consumes min(count, left) samples for every channel and returns how many. */
uint32_t rvlax_remote_advance(Rvlax* rx, uint32_t count);

/**
 * One audio frame: calls the frame callback; then, for every owned voice, takes the parameter-area words the client
 * changed (a word that differs from the last copy seen, or one a set flag-word bit of the layout's change map covers;
 * a voice that starts while a flag bit outside the map is set takes every word), processes the running voices
 * into the accumulators (which start from the depop values), writes the running word, envelope level and current
 * address back to the guest and clears the flag word. Each aux bus with a registered callback then has its left, right
 * and surround accumulators written to guest buffers, the callback called with an array of three pointers to them and
 * the registered context, and the buffers read back and added, scaled by the ramped return volume, to the main
 * accumulators; an aux bus without a callback is discarded. The main accumulators, with the surround one added to
 * left and taken from right unless the mode is 0, scaled by the ramped master volume, become the stereo frame in the
 * next output buffer, which is armed. The Remote accumulators (which also start from depop values) are filled by the
 * running voices that have the Remote path on; the four main ones, clamped, are appended to the Remote store, the aux
 * ones are dropped. Does nothing when not initialised, and
 * refuses (counting it) a frame entered from a guest call made by the frame in progress.
 */
void rvlax_frame(Rvlax* rx);

/**
 * AXSetVoiceState: no effect at all when the 32-bit state equals the running word of the voice. Otherwise stores the
 * low half there, sets the stop-pending word to 1 when all 32 bits of state are zero, and updates the flag word.
 *
 * Common to this and the other voice setters and to AXGetLpfCoefs: they write guest memory only, whether or not AX is
 * initialised, and take any voice pointer, in the voice array or not. Each setter ends by removing its clear mask from
 * the voice's flag word and adding its set mask (both from the layout). A call is counted in setter_calls; when the
 * guest interface's mapped function (NULL: everything is accessible) refuses a range the call needs, nothing is stored
 * and the call is also counted in setter_bad_pointers. A source structure is read whole before anything is stored.
 * The mapped function of rvlax_hooks accepts only ranges wholly in one virtual mapping of MEM1 or MEM2: physical
 * addresses, the locked-cache window and all other pointers are refused and counted.
 */
void rvlax_set_voice_state(Rvlax* rx, uint32_t voice, uint32_t state);

/** AXSetVoiceType. */
void rvlax_set_voice_type(Rvlax* rx, uint32_t voice, uint16_t type);

/** AXSetVoiceSrcType: only the values 0 to 4 store converter fields; every value updates the flag word. */
void rvlax_set_voice_src_type(Rvlax* rx, uint32_t voice, uint32_t type);

/**
 * AXSetVoiceAddr: copies the 16-byte address structure at source; for the two PCM formats it also zeroes the ADPCM
 * coefficients and state and sets the gain.
 */
void rvlax_set_voice_addr(Rvlax* rx, uint32_t voice, uint32_t source);

/** AXSetVoiceCurrentAddr. */
void rvlax_set_voice_current_addr(Rvlax* rx, uint32_t voice, uint32_t address);

/** AXSetVoiceAdpcm: copies the 40-byte structure at source. */
void rvlax_set_voice_adpcm(Rvlax* rx, uint32_t voice, uint32_t source);

/** AXSetVoiceAdpcmLoop: copies the 6-byte structure at source. */
void rvlax_set_voice_adpcm_loop(Rvlax* rx, uint32_t voice, uint32_t source);

/** AXSetVoiceSrc: copies the 14-byte converter structure at source. */
void rvlax_set_voice_src(Rvlax* rx, uint32_t voice, uint32_t source);

/**
 * AXSetVoiceSrcRatio: stores ratio * 65536 truncated toward zero as a 32-bit value, 0 for ratios of 0 or less and
 * 0xFFFFFFFF for NaN and for products of 2^32 or more.
 */
void rvlax_set_voice_src_ratio(Rvlax* rx, uint32_t voice, float ratio);

/** AXSetVoiceLpf: copies the 8-byte low-pass structure at source. */
void rvlax_set_voice_lpf(Rvlax* rx, uint32_t voice, uint32_t source);

/** AXSetVoiceLpfCoefs. */
void rvlax_set_voice_lpf_coefs(Rvlax* rx, uint32_t voice, uint16_t a0, uint16_t b0);

/** AXSetVoiceBiquad: copies the 20-byte biquad structure at source. */
void rvlax_set_voice_biquad(Rvlax* rx, uint32_t voice, uint32_t source);

/** AXSetVoiceBiquadCoefs: coefs holds b0, b1, b2, a1, a2. */
void rvlax_set_voice_biquad_coefs(Rvlax* rx, uint32_t voice, const uint16_t coefs[5]);

/** AXSetVoiceRmtOn. */
void rvlax_set_voice_rmt_on(Rvlax* rx, uint32_t voice, uint16_t on);

/**
 * Computes the one-pole low-pass coefficients for a cut-off of freq Hz at 32000 Hz: with w = 2 pi freq / 32000 and
 * c = 2 - cos w, the feedback gain b = c - sqrt(c^2 - 1) in Q15 truncated, and a0 = 32767 - b0 modulo 2^16. The
 * rounding of each single-precision step is part of the result: the source file must be compiled without
 * floating-point contraction and run in round-to-nearest mode.
 */
void rvlax_lpf_coefs(uint16_t freq, uint16_t* a0, uint16_t* b0);

/** AXGetLpfCoefs: stores the coefficients of rvlax_lpf_coefs through the two guest pointers; no flag word. */
void rvlax_get_lpf_coefs(Rvlax* rx, uint16_t freq, uint32_t a0_pointer, uint32_t b0_pointer);

/** Returns how many voices are owned right now. */
uint32_t rvlax_owned_count(const Rvlax* rx);

/** Returns the device-side record of a voice, or NULL for an index outside the array. For tests and reports. */
const RvlaxDevice* rvlax_device(const Rvlax* rx, uint32_t index);

/** Returns one sample of an accumulator as left by the last frame (bus 0 main, 1-3 aux A-C; channel 0 L, 1 R, 2 S). */
int32_t rvlax_accumulator(const Rvlax* rx, uint32_t bus, uint32_t channel, uint32_t sample);

/** Returns the depop value still to fade out in an accumulator slot (rvlax_acc_index order). */
int32_t rvlax_depop_value(const Rvlax* rx, uint32_t slot);

/** Returns one sample of a Remote accumulator as left by the last frame (slot 0 main 0, 1 aux 0, 2 main 1, ... 7 aux
 * 3). */
int32_t rvlax_remote_accumulator(const Rvlax* rx, uint32_t slot, uint32_t sample);

/** Returns the depop value still to fade out in a Remote accumulator slot. */
int32_t rvlax_remote_depop_value(const Rvlax* rx, uint32_t slot);

/** Returns the guest address of voice index, or 0 for an index outside the array. */
uint32_t rvlax_voice_address(const Rvlax* rx, uint32_t index);

/**
 * Looks address up among the voice structures: true, with the voice's position in the array stored in index, when it
 * is exactly where a voice structure begins.
 */
bool rvlax_index_of_voice_address(const Rvlax* rx, uint32_t address, uint32_t* index);

/**
 * Prints the counters to stdout. The unmapped line gives, for each flag-word bit outside the change map that an owned
 * voice carried, its mask, the voice-frames it was set in and how many take-all events it was part of.
 */
void rvlax_report(const Rvlax* rx);

/**
 * Prints the host-side state guest memory does not hold: the depop values, then the device record of every owned
 * voice as 16-bit words, sixteen to a line, each line labelled with the voice and the byte offset of its first word.
 */
void rvlax_dump(const Rvlax* rx);

#ifdef __cplusplus
}
#endif

#endif
