// SPDX-License-Identifier: GPL-3.0-or-later
#include "rvlax_dsp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI_VALUE 3.14159265358979323846
#define ADDRESS_MASK 0x3FFFFFFFu
#define ADDRESS_BIT30 0x40000000u
#define PREFIX_NIBBLE_MASK 0xE0000000u
#define PREFIX_NIBBLE 0x80000000u
#define PREFIX_STRIP 0x1FFFFFFFu
#define MEM1_SIZE 0x01800000u
#define MEM2_BASE 0x10000000u
#define MEM2_SIZE 0x04000000u
#define GUEST_PREFIX 0x80000000u
#define TAP_SUM 32768
#define TAP_UNKNOWNS (RVLAX_TAPS + 1u)
#define TAP_NYQUIST_HZ 16000.0
#define TAP_TRANSITION (PI_VALUE / 16.0)
#define TAP_STOP_WEIGHT 1.0
#define SAMPLE_CLAMP_ADPCM 32767
#define FORMAT_ADPCM 0u
#define FORMAT_PCM 2u
#define CONVERTER_FOUR_TAP 0u
#define CONVERTER_LINEAR 1u
#define CONVERTER_NONE 2u
#define POSITION_UNIT 0x10000u
#define RATIO_LIMIT 0x100000u
#define REMOTE_RATIO 0x55555u
#define REMOTE_COEFFICIENT_SET 0u
#define REMOTE_BIQUAD_MODE 2u

uint16_t rvlax_device_get16(const RvlaxDevice* device, uint32_t offset) {
    return device->w[offset / 2u];
}

uint32_t rvlax_device_get32(const RvlaxDevice* device, uint32_t offset) {
    return ((uint32_t)device->w[offset / 2u] << 16) | device->w[offset / 2u + 1u];
}

void rvlax_device_set16(RvlaxDevice* device, uint32_t offset, uint16_t value) {
    device->w[offset / 2u] = value;
}

void rvlax_device_set32(RvlaxDevice* device, uint32_t offset, uint32_t value) {
    device->w[offset / 2u] = (uint16_t)(value >> 16);
    device->w[offset / 2u + 1u] = (uint16_t)value;
}

uint32_t rvlax_acc_index(uint32_t bus, uint32_t channel) {
    return channel * RVLAX_BUSES + bus;
}

/** Returns the integral of cos(m w) for w from a to b. */
static double band_integral(double a, double b, double m) {
    if (fabs(m) < 1e-12)
        return b - a;
    return (sin(b * m) - sin(a * m)) / m;
}

/** Solves the TAP_UNKNOWNS-square system a x = rhs by Gaussian elimination with row pivoting. */
static void solve_system(double a[TAP_UNKNOWNS][TAP_UNKNOWNS], double rhs[TAP_UNKNOWNS], double x[TAP_UNKNOWNS]) {
    for (uint32_t col = 0; col < TAP_UNKNOWNS; col++) {
        uint32_t pivot = col;
        for (uint32_t r = col + 1u; r < TAP_UNKNOWNS; r++)
            if (fabs(a[r][col]) > fabs(a[pivot][col]))
                pivot = r;
        for (uint32_t k = 0; k < TAP_UNKNOWNS; k++) {
            const double t = a[col][k];
            a[col][k] = a[pivot][k];
            a[pivot][k] = t;
        }
        const double t = rhs[col];
        rhs[col] = rhs[pivot];
        rhs[pivot] = t;
        for (uint32_t r = col + 1u; r < TAP_UNKNOWNS; r++) {
            const double factor = a[r][col] / a[col][col];
            for (uint32_t k = col; k < TAP_UNKNOWNS; k++)
                a[r][k] -= factor * a[col][k];
            rhs[r] -= factor * rhs[col];
        }
    }
    for (uint32_t r = TAP_UNKNOWNS; r-- > 0;) {
        double sum = rhs[r];
        for (uint32_t k = r + 1u; k < TAP_UNKNOWNS; k++)
            sum -= a[r][k] * x[k];
        x[r] = sum / a[r][r];
    }
}

/**
 * Computes one row of real tap weights summing to 1: the least-squares fit of the four-tap response to a delay of
 * delay input samples over the passband, plus the stopband energy times TAP_STOP_WEIGHT, with the sum fixed by a
 * Lagrange multiplier. Passband and stopband are the frequency ranges (radians per sample) below pass_edge and from
 * stop_edge to pi.
 */
static void design_row(double pass_edge, double stop_edge, double delay, double weight[RVLAX_TAPS]) {
    double a[TAP_UNKNOWNS][TAP_UNKNOWNS];
    double rhs[TAP_UNKNOWNS];
    double x[TAP_UNKNOWNS];
    for (uint32_t k = 0; k < RVLAX_TAPS; k++) {
        for (uint32_t l = 0; l < RVLAX_TAPS; l++) {
            const double m = (double)k - (double)l;
            a[k][l] = band_integral(0.0, pass_edge, m);
            if (stop_edge < PI_VALUE)
                a[k][l] += TAP_STOP_WEIGHT * band_integral(stop_edge, PI_VALUE, m);
        }
        a[k][RVLAX_TAPS] = 1.0;
        a[RVLAX_TAPS][k] = 1.0;
        rhs[k] = band_integral(0.0, pass_edge, (double)k - delay);
    }
    a[RVLAX_TAPS][RVLAX_TAPS] = 0.0;
    rhs[RVLAX_TAPS] = 1.0;
    solve_system(a, rhs, x);
    for (uint32_t k = 0; k < RVLAX_TAPS; k++)
        weight[k] = x[k];
}

void rvlax_dsp_build_taps(int32_t taps[RVLAX_TAP_SETS][RVLAX_TAP_PHASES][RVLAX_TAPS]) {
    static const double cutoff_hz[RVLAX_TAP_SETS] = {8000.0, 12000.0, 16000.0};
    for (uint32_t set = 0; set < RVLAX_TAP_SETS; set++) {
        const double cutoff = PI_VALUE * cutoff_hz[set] / TAP_NYQUIST_HZ;
        for (uint32_t phase = 0; phase < RVLAX_TAP_PHASES; phase++) {
            double weight[RVLAX_TAPS];
            design_row(cutoff - TAP_TRANSITION, cutoff + TAP_TRANSITION, 1.0 + (double)phase / (double)RVLAX_TAP_PHASES,
                       weight);
            double running = 0.0;
            int32_t previous = 0;
            for (uint32_t k = 0; k < RVLAX_TAPS; k++) {
                running += weight[k];
                const int32_t edge = k + 1u == RVLAX_TAPS ? TAP_SUM : (int32_t)lround((double)TAP_SUM * running);
                taps[set][phase][k] = edge - previous;
                previous = edge;
            }
        }
    }
}

typedef struct Reader {
    const RvlaxDspEnv* env;
    uint32_t address;
    uint32_t loop_address;
    uint32_t end_address;
    uint32_t size;
    uint32_t decoding;
    uint32_t shift;
    uint16_t pred_scale;
    uint16_t loop_pred_scale;
    uint16_t gain;
    int32_t history1;
    int32_t history2;
    int32_t loop_history1;
    int32_t loop_history2;
    int16_t coef[16];
    bool loop_flag;
    bool stream;
    bool stopped;
    bool supported;
    bool bad_address;
} Reader;

/**
 * Returns the 16-bit big-endian word at an even byte address, or 0 and a fault note when it is outside memory. An
 * address with the 0x80000000 or 0x90000000 prefix names MEM1 or MEM2 like the unprefixed physical form.
 */
static uint16_t load_half(Reader* r, uint32_t address) {
    const uint32_t physical = (address & PREFIX_NIBBLE_MASK) == PREFIX_NIBBLE ? address & PREFIX_STRIP : address;
    const bool in_mem1 = physical < MEM1_SIZE;
    const bool in_mem2 = physical >= MEM2_BASE && physical < MEM2_BASE + MEM2_SIZE;
    if (!in_mem1 && !in_mem2) {
        r->bad_address = true;
        return 0;
    }
    return r->env->load16(r->env->ctx, GUEST_PREFIX | physical);
}

/** Returns the byte at a byte address, with the address forms of load_half. */
static uint32_t load_byte(Reader* r, uint32_t physical) {
    const uint16_t half = load_half(r, physical & ~1u);
    return (physical & 1u) ? (half & 0xFFu) : (uint32_t)(half >> 8);
}

/** Returns the coefficient pair selected by the predictor word as (first, second). */
static void pick_pair(const Reader* r, int32_t* c1, int32_t* c2) {
    const uint32_t select = (r->pred_scale >> 4) & 7u;
    *c1 = r->coef[2u * select];
    *c2 = r->coef[2u * select + 1u];
}

static int32_t clamp16(int64_t value) {
    return value > 32767 ? 32767 : (value < -32768 ? -32768 : (int32_t)value);
}

/** Moves the running address on by count units and clears bit 30; bit 31 stays. */
static void advance(Reader* r, uint32_t count) {
    r->address = (r->address + count) & ~ADDRESS_BIT30;
}

/** Applies the end-of-sample rule: back to the loop address, then loop or stop. */
static void reach_end(Reader* r) {
    r->address = r->loop_address;
    if (!r->loop_flag) {
        r->stopped = true;
        return;
    }
    r->pred_scale = r->loop_pred_scale;
    if (!r->stream) {
        r->history1 = r->loop_history1;
        r->history2 = r->loop_history2;
    }
}

/** Decodes the next source sample and moves the reader on. */
static int32_t reader_next(Reader* r) {
    if (r->stopped || !r->supported)
        return 0;
    int32_t c1;
    int32_t c2;
    pick_pair(r, &c1, &c2);
    int32_t value;
    const bool adpcm = r->decoding == FORMAT_ADPCM;
    if (adpcm) {
        const uint32_t byte = load_byte(r, r->address >> 1);
        const uint32_t nibble = (r->address & 1u) ? (byte & 0xFu) : (byte >> 4);
        const int32_t raw = (int32_t)nibble >= 8 ? (int32_t)nibble - 16 : (int32_t)nibble;
        const int64_t predicted = (1024 + (int64_t)c1 * r->history1 + (int64_t)c2 * r->history2) >> 11;
        int64_t sum = (int64_t)raw * ((int64_t)1 << (r->pred_scale & 0xFu)) + predicted;
        sum = sum > SAMPLE_CLAMP_ADPCM ? SAMPLE_CLAMP_ADPCM : (sum < -SAMPLE_CLAMP_ADPCM ? -SAMPLE_CLAMP_ADPCM : sum);
        value = (int32_t)sum;
    } else {
        int64_t raw;
        if (r->size == 2u)
            raw = (int16_t)load_half(r, r->address * 2u);
        else
            raw = (int64_t)load_byte(r, r->address);
        const int64_t sum = ((r->gain * raw) >> r->shift) + (((int64_t)c1 * r->history1) >> r->shift) +
                            (((int64_t)c2 * r->history2) >> r->shift);
        value = (int16_t)(uint16_t)((uint64_t)sum & 0xFFFFu);
    }
    r->history2 = r->history1;
    r->history1 = value;
    advance(r, 1u);
    bool header = false;
    if (adpcm) {
        if ((r->end_address & 15u) == 0u && r->address == r->end_address) {
            r->address = r->loop_address;
            advance(r, 1u);
            return value;
        }
        if ((r->end_address & 15u) == 1u && r->address == r->end_address - 1u) {
            r->address = r->loop_address;
            return value;
        }
        if ((r->address & 15u) == 0u) {
            r->pred_scale = (uint16_t)load_byte(r, r->address >> 1);
            r->address += 2u;
            header = true;
        }
    }
    const uint32_t after_end = r->end_address + (header ? 3u : 1u);
    if (r->address == after_end)
        reach_end(r);
    return value;
}

/** Fills the reader from the device record. */
static void reader_load(Reader* r, const RvlaxDevice* d, const RvlaxDspEnv* env) {
    memset(r, 0, sizeof(*r));
    r->env = env;
    const uint16_t format = rvlax_device_get16(d, RVLAX_PARAM_FORMAT);
    r->size = format & 3u;
    r->decoding = (format >> 2) & 3u;
    const uint32_t divisor = (format >> 4) & 3u;
    r->shift = divisor == 0u ? 11u : (divisor == 1u ? 0u : 16u);
    r->supported = (r->decoding == FORMAT_ADPCM && r->size == 0u) ||
                   (r->decoding == FORMAT_PCM && (r->size == 1u || r->size == 2u) && divisor != 3u);
    r->address = rvlax_device_get32(d, RVLAX_PARAM_CURRENT_ADDRESS) & ~ADDRESS_BIT30;
    r->loop_address = rvlax_device_get32(d, RVLAX_PARAM_LOOP_ADDRESS) & ADDRESS_MASK;
    r->end_address = rvlax_device_get32(d, RVLAX_PARAM_END_ADDRESS) & ADDRESS_MASK;
    r->pred_scale = rvlax_device_get16(d, RVLAX_PARAM_PRED_SCALE);
    r->loop_pred_scale = rvlax_device_get16(d, RVLAX_PARAM_LOOP_PRED_SCALE);
    r->gain = rvlax_device_get16(d, RVLAX_PARAM_GAIN);
    r->history1 = (int16_t)rvlax_device_get16(d, RVLAX_PARAM_HISTORY1);
    r->history2 = (int16_t)rvlax_device_get16(d, RVLAX_PARAM_HISTORY2);
    r->loop_history1 = (int16_t)rvlax_device_get16(d, RVLAX_PARAM_LOOP_HISTORY1);
    r->loop_history2 = (int16_t)rvlax_device_get16(d, RVLAX_PARAM_LOOP_HISTORY2);
    for (uint32_t i = 0; i < 16u; i++)
        r->coef[i] = (int16_t)rvlax_device_get16(d, RVLAX_PARAM_ADPCM_COEFS + 2u * i);
    r->loop_flag = rvlax_device_get16(d, RVLAX_PARAM_LOOP_FLAG) != 0u;
    r->stream = rvlax_device_get16(d, RVLAX_PARAM_STREAM) == 1u;
}

/** Writes the reader's state back into the device record. */
static void reader_store(const Reader* r, RvlaxDevice* d) {
    rvlax_device_set32(d, RVLAX_PARAM_CURRENT_ADDRESS, r->address);
    rvlax_device_set16(d, RVLAX_PARAM_PRED_SCALE, r->pred_scale);
    rvlax_device_set16(d, RVLAX_PARAM_HISTORY1, (uint16_t)r->history1);
    rvlax_device_set16(d, RVLAX_PARAM_HISTORY2, (uint16_t)r->history2);
    if (r->stopped)
        rvlax_device_set16(d, RVLAX_PARAM_RUNNING, 0);
}

/**
 * Produces the 96 converted samples of a voice into out. A conversion ratio above RATIO_LIMIT (16.0 input samples per
 * output sample in 16.16 fixed point) is replaced by RATIO_LIMIT and counted once for the voice-frame; the limit is a
 * robustness bound, and the none converter ignores the ratio.
 */
static void convert(RvlaxDevice* d, Reader* r, const RvlaxDspEnv* env, int32_t out[RVLAX_DSP_SAMPLES]) {
    uint32_t type = rvlax_device_get16(d, RVLAX_PARAM_CONVERTER_TYPE);
    if (type > CONVERTER_NONE) {
        env->counters->unknown_converter++;
        type = CONVERTER_LINEAR;
    }
    uint32_t set = rvlax_device_get16(d, RVLAX_PARAM_COEF_SET);
    if (type == CONVERTER_FOUR_TAP && set >= RVLAX_TAP_SETS) {
        env->counters->unknown_coef_set++;
        set = 0;
    }
    int32_t history[RVLAX_TAPS];
    for (uint32_t i = 0; i < RVLAX_TAPS; i++)
        history[i] = (int16_t)rvlax_device_get16(d, RVLAX_PARAM_LAST_INPUT + 2u * i);
    uint64_t fraction = rvlax_device_get16(d, RVLAX_PARAM_FRACTION);
    uint64_t ratio = rvlax_device_get32(d, RVLAX_PARAM_RATIO);
    if (type != CONVERTER_NONE && ratio > RATIO_LIMIT) {
        env->counters->ratio_clamped++;
        ratio = RATIO_LIMIT;
    }
    for (uint32_t j = 0; j < RVLAX_DSP_SAMPLES; j++) {
        if (type == CONVERTER_NONE) {
            const int32_t next = reader_next(r);
            history[0] = history[1];
            history[1] = history[2];
            history[2] = history[3];
            history[3] = next;
            out[j] = next;
            continue;
        }
        fraction += ratio;
        for (uint64_t whole = fraction >> 16; whole > 0; whole--) {
            history[0] = history[1];
            history[1] = history[2];
            history[2] = history[3];
            history[3] = reader_next(r);
        }
        fraction &= 0xFFFFu;
        if (type == CONVERTER_LINEAR) {
            const int64_t f = (int64_t)fraction;
            out[j] =
                f == 0
                    ? history[0]
                    : (int32_t)(((int64_t)history[0] * ((int64_t)POSITION_UNIT - f) + (int64_t)history[1] * f) >> 16);
        } else {
            const int32_t* tap = env->taps[set][fraction >> 9];
            int64_t sum = 0;
            for (uint32_t k = 0; k < RVLAX_TAPS; k++)
                sum += (int64_t)history[k] * tap[k];
            out[j] = clamp16(sum >> 15);
        }
    }
    rvlax_device_set16(d, RVLAX_PARAM_FRACTION, (uint16_t)fraction);
    for (uint32_t i = 0; i < RVLAX_TAPS; i++)
        rvlax_device_set16(d, RVLAX_PARAM_LAST_INPUT + 2u * i, (uint16_t)history[i]);
}

/** Applies the amplitude envelope to the converted samples. */
static void envelope(RvlaxDevice* d, int32_t samples[RVLAX_DSP_SAMPLES]) {
    uint32_t level = rvlax_device_get16(d, RVLAX_PARAM_ENVELOPE_LEVEL);
    const uint32_t step = rvlax_device_get16(d, RVLAX_PARAM_ENVELOPE_STEP);
    for (uint32_t j = 0; j < RVLAX_DSP_SAMPLES; j++) {
        samples[j] = clamp16(((int64_t)samples[j] * (int64_t)level) >> 15);
        level = (level + step) & 0xFFFFu;
    }
    rvlax_device_set16(d, RVLAX_PARAM_ENVELOPE_LEVEL, (uint16_t)level);
}

/**
 * Runs the one-pole low-pass over the samples. The block starts at the history word: history, then a0, then b0, each
 * 16 bits.
 */
static void lowpass_run(RvlaxDevice* d, int32_t samples[RVLAX_DSP_SAMPLES], uint32_t block) {
    const int64_t a0 = rvlax_device_get16(d, block + 2u);
    const int64_t b0 = (int16_t)rvlax_device_get16(d, block + 4u);
    int64_t previous = (int16_t)rvlax_device_get16(d, block);
    for (uint32_t j = 0; j < RVLAX_DSP_SAMPLES; j++) {
        previous = clamp16((a0 * samples[j] + b0 * previous) >> 15);
        samples[j] = (int32_t)previous;
    }
    rvlax_device_set16(d, block, (uint16_t)previous);
}

/**
 * Runs the biquad over the samples. The block starts at the first input history word: x1, x2, y1, y2, then b0, b1, b2,
 * a1 and a2, each 16 bits.
 */
static void biquad_run(RvlaxDevice* d, int32_t samples[RVLAX_DSP_SAMPLES], uint32_t block) {
    int64_t x1 = (int16_t)rvlax_device_get16(d, block);
    int64_t x2 = (int16_t)rvlax_device_get16(d, block + 2u);
    int64_t y1 = (int16_t)rvlax_device_get16(d, block + 4u);
    int64_t y2 = (int16_t)rvlax_device_get16(d, block + 6u);
    const int64_t b0 = (int16_t)rvlax_device_get16(d, block + 8u);
    const int64_t b1 = (int16_t)rvlax_device_get16(d, block + 10u);
    const int64_t b2 = (int16_t)rvlax_device_get16(d, block + 12u);
    const int64_t a1 = (int16_t)rvlax_device_get16(d, block + 14u);
    const int64_t a2 = (int16_t)rvlax_device_get16(d, block + 16u);
    for (uint32_t j = 0; j < RVLAX_DSP_SAMPLES; j++) {
        const int64_t x = samples[j];
        const int64_t scaled = (b0 * x + b1 * x1 + b2 * x2 + a1 * y1 + a2 * y2) * 4;
        const int64_t rounding = (scaled & 0x10000) ? 0x8000 : 0x7FFF;
        const int64_t y = clamp16((scaled + rounding) >> 16);
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        samples[j] = (int32_t)y;
    }
    rvlax_device_set16(d, block, (uint16_t)x1);
    rvlax_device_set16(d, block + 2u, (uint16_t)x2);
    rvlax_device_set16(d, block + 4u, (uint16_t)y1);
    rvlax_device_set16(d, block + 6u, (uint16_t)y2);
}

/** Applies the one-pole low-pass to the samples when its on word is non-zero. */
static void lowpass(RvlaxDevice* d, int32_t samples[RVLAX_DSP_SAMPLES], RvlaxDspCounters* counters) {
    if (!rvlax_device_get16(d, RVLAX_PARAM_LOWPASS_ON))
        return;
    counters->lowpass_voices++;
    lowpass_run(d, samples, RVLAX_PARAM_LOWPASS_HISTORY);
}

/** Applies the biquad to the samples when its on word is non-zero. */
static void biquad(RvlaxDevice* d, int32_t samples[RVLAX_DSP_SAMPLES], RvlaxDspCounters* counters) {
    if (!rvlax_device_get16(d, RVLAX_PARAM_BIQUAD_ON))
        return;
    counters->biquad_voices++;
    biquad_run(d, samples, RVLAX_PARAM_BIQUAD_X1);
}

/** Mixes the samples into every destination the mixer control enables. */
static void mix(RvlaxDevice* d, const int32_t samples[RVLAX_DSP_SAMPLES],
                int32_t acc[RVLAX_ACCUMULATORS][RVLAX_DSP_SAMPLES]) {
    static const uint32_t bus_first_bit[RVLAX_BUSES] = {0u, 16u, 21u, 26u};
    const uint32_t control = rvlax_device_get32(d, RVLAX_PARAM_MIXER_CONTROL);
    for (uint32_t slot = 0; slot < RVLAX_MIX_SLOTS; slot++) {
        const uint32_t channel = slot < 8u ? (slot & 1u) : 2u;
        const uint32_t bus = slot < 8u ? (slot >> 1) : slot - 8u;
        const uint32_t first = bus_first_bit[bus];
        uint32_t plain;
        uint32_t ramp;
        if (channel == 2u) {
            plain = 1u << (first + 3u);
            ramp = 1u << (first + 4u);
        } else {
            plain = 1u << (first + channel);
            ramp = 1u << (first + 2u);
        }
        if (!(control & (plain | ramp)))
            continue;
        const uint32_t offset = RVLAX_PARAM_MIX_SLOTS + 4u * slot;
        uint32_t level = rvlax_device_get16(d, offset);
        const uint32_t step = rvlax_device_get16(d, offset + 2u);
        const uint32_t index = rvlax_acc_index(bus, channel);
        int32_t last = 0;
        for (uint32_t j = 0; j < RVLAX_DSP_SAMPLES; j++) {
            last = clamp16(((int64_t)samples[j] * (int64_t)level) >> 15);
            acc[index][j] += last;
            if (control & ramp)
                level = (level + step) & 0xFFFFu;
        }
        rvlax_device_set16(d, offset, (uint16_t)level);
        rvlax_device_set16(d, RVLAX_PARAM_LAST_OUTPUT + 2u * index, (uint16_t)last);
    }
}

/** Applies the Remote filter, selected by its mode word, to a copy of the filtered samples. */
static void remote_filter(RvlaxDevice* d, int32_t samples[RVLAX_DSP_SAMPLES], RvlaxDspCounters* counters) {
    const uint32_t mode = rvlax_device_get16(d, RVLAX_PARAM_REMOTE_FILTER_MODE);
    if (mode == 0u)
        return;
    if (mode == REMOTE_BIQUAD_MODE) {
        counters->remote_biquad++;
        biquad_run(d, samples, RVLAX_PARAM_REMOTE_FILTER_MODE + 2u);
    } else {
        counters->remote_lowpass++;
        lowpass_run(d, samples, RVLAX_PARAM_REMOTE_FILTER_MODE + 2u);
    }
}

/**
 * Converts the 96 filtered samples to RVLAX_DSP_REMOTE_SAMPLES with the four-tap method of coefficient set 0 at the
 * fixed Remote ratio. A position that asks for more than 96 inputs in one frame repeats the last input.
 */
static void remote_convert(RvlaxDevice* d, const int32_t in[RVLAX_DSP_SAMPLES], const RvlaxDspEnv* env,
                           int32_t out[RVLAX_DSP_REMOTE_SAMPLES]) {
    int32_t history[RVLAX_TAPS];
    for (uint32_t i = 0; i < RVLAX_TAPS; i++)
        history[i] = (int16_t)rvlax_device_get16(d, RVLAX_PARAM_REMOTE_LAST_INPUT + 2u * i);
    uint64_t fraction = rvlax_device_get16(d, RVLAX_PARAM_REMOTE_FRACTION);
    uint32_t used = 0;
    for (uint32_t j = 0; j < RVLAX_DSP_REMOTE_SAMPLES; j++) {
        fraction += REMOTE_RATIO;
        for (uint64_t whole = fraction >> 16; whole > 0; whole--) {
            const int32_t next = in[used < RVLAX_DSP_SAMPLES ? used : RVLAX_DSP_SAMPLES - 1u];
            used++;
            history[0] = history[1];
            history[1] = history[2];
            history[2] = history[3];
            history[3] = next;
        }
        fraction &= 0xFFFFu;
        const int32_t* tap = env->taps[REMOTE_COEFFICIENT_SET][fraction >> 9];
        int64_t sum = 0;
        for (uint32_t k = 0; k < RVLAX_TAPS; k++)
            sum += (int64_t)history[k] * tap[k];
        out[j] = clamp16(sum >> 15);
    }
    rvlax_device_set16(d, RVLAX_PARAM_REMOTE_FRACTION, (uint16_t)fraction);
    for (uint32_t i = 0; i < RVLAX_TAPS; i++)
        rvlax_device_set16(d, RVLAX_PARAM_REMOTE_LAST_INPUT + 2u * i, (uint16_t)history[i]);
}

/**
 * Mixes the converted Remote samples into the eight Remote accumulators. Slot k of the Remote mixer control (two bits
 * at bit 2k, non-zero enables, bit 1 of the field adds the per-sample level step) belongs to channel k / 2, main for an
 * even k and aux for an odd k; its last output goes to word k / 2 for main and 4 + k / 2 for aux.
 */
static void remote_mix(RvlaxDevice* d, const int32_t samples[RVLAX_DSP_REMOTE_SAMPLES],
                       int32_t remote_acc[RVLAX_REMOTE_ACCUMULATORS][RVLAX_DSP_REMOTE_SAMPLES]) {
    const uint32_t control = rvlax_device_get16(d, RVLAX_PARAM_REMOTE_MIXER_CONTROL);
    for (uint32_t slot = 0; slot < RVLAX_REMOTE_ACCUMULATORS; slot++) {
        const uint32_t field = (control >> (2u * slot)) & 3u;
        if (!field)
            continue;
        const uint32_t offset = RVLAX_PARAM_REMOTE_MIX_SLOTS + 4u * slot;
        uint32_t level = rvlax_device_get16(d, offset);
        const uint32_t step = rvlax_device_get16(d, offset + 2u);
        int32_t last = 0;
        for (uint32_t j = 0; j < RVLAX_DSP_REMOTE_SAMPLES; j++) {
            last = clamp16(((int64_t)samples[j] * (int64_t)level) >> 15);
            remote_acc[slot][j] += last;
            if (field & 2u)
                level = (level + step) & 0xFFFFu;
        }
        rvlax_device_set16(d, offset, (uint16_t)level);
        const uint32_t last_word = (slot & 1u) ? RVLAX_REMOTE_ACCUMULATORS / 2u + slot / 2u : slot / 2u;
        rvlax_device_set16(d, RVLAX_PARAM_REMOTE_LAST_OUTPUT + 2u * last_word, (uint16_t)last);
    }
}

/** Runs the Remote path of a voice: filter, conversion and mix. */
static void remote_path(RvlaxDevice* d, const RvlaxDspEnv* env, const int32_t samples[RVLAX_DSP_SAMPLES],
                        int32_t remote_acc[RVLAX_REMOTE_ACCUMULATORS][RVLAX_DSP_REMOTE_SAMPLES]) {
    env->counters->remote_voices++;
    int32_t filtered[RVLAX_DSP_SAMPLES];
    memcpy(filtered, samples, sizeof(filtered));
    remote_filter(d, filtered, env->counters);
    int32_t converted[RVLAX_DSP_REMOTE_SAMPLES];
    remote_convert(d, filtered, env, converted);
    remote_mix(d, converted, remote_acc);
}

void rvlax_dsp_process(RvlaxDevice* device, const RvlaxDspEnv* env, int32_t acc[RVLAX_ACCUMULATORS][RVLAX_DSP_SAMPLES],
                       int32_t remote_acc[RVLAX_REMOTE_ACCUMULATORS][RVLAX_DSP_REMOTE_SAMPLES]) {
    if (rvlax_device_get16(device, RVLAX_PARAM_RUNNING) != 1u)
        return;
    RvlaxDspCounters* counters = env->counters;
    counters->voices++;
    if (rvlax_device_get16(device, RVLAX_PARAM_DELAY_ON))
        counters->delay_on++;
    Reader reader;
    reader_load(&reader, device, env);
    if (!reader.supported)
        counters->unsupported_format++;
    if (reader.supported && reader.decoding == FORMAT_PCM && reader.gain == 0u)
        counters->pcm_gain_zero++;
    int32_t samples[RVLAX_DSP_SAMPLES];
    convert(device, &reader, env, samples);
    if (reader.bad_address)
        counters->bad_sample_address++;
    reader_store(&reader, device);
    envelope(device, samples);
    lowpass(device, samples, counters);
    biquad(device, samples, counters);
    mix(device, samples, acc);
    if (rvlax_device_get16(device, RVLAX_PARAM_REMOTE_ON))
        remote_path(device, env, samples, remote_acc);
}
