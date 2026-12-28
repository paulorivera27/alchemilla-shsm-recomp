// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Bit-exactness test for the interpreter's fused multiply-add. The ref_* functions are copies, changed only by
 * formatting, of ni_madd_msub, ppc_fmadd_op, ppc_ps_madd_op, ppc_ps_madds0 and ppc_ps_madds1 from GXRuntime's
 * src/core/cpu_interpreter_float.c in extern/RecompCore (GPL-3.0-or-later; GXRuntime's THIRD_PARTY.md says its PPC core
 * follows Dolphin's interpreter, GPL-2.0-or-later), taken before recompcore patch 0028 changed the file. The live
 * functions must give the same result bits, exception and FPSCR for every input, rounding mode and NI/VE setting.
 */
#include "core/cpu_interpreter_private.h"
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/** Frozen copy of ni_madd_msub. */
static FPRes ref_madd_msub(CPUState* cpu, f64 a, f64 c, f64 b, bool sub, bool single) {
    FPRes result = {0.0, 0};

    if (!single) {
        result.value = fma(a, c, sub ? -b : b);
    } else {
        f64 c_round = force_25bit_c(c);
        f64 b_sign = sub ? -b : b;
        result.value = fma(a, c_round, b_sign);

        u64 result_bits = f64_bits(result.value);
        const u64 D_MASK = 0x000000001FFFFFFFull;
        const u64 EVEN_TIE = 0x0000000010000000ull;
        if ((result_bits & D_MASK) == EVEN_TIE) {
            f64 a_prime = b_sign - result.value;
            f64 b_prime = result.value + a_prime;
            f64 delta_a = fma(a, c_round, a_prime);
            f64 delta_b = b_sign - b_prime;
            f64 error = delta_a + delta_b;
            if (error != 0.0) {
                if ((error > 0.0) == (result.value > 0.0))
                    result.value = f64_value(result_bits + 1);
                else
                    result.value = f64_value(result_bits - 1);
            }
        }
    }

    if (isnan(result.value)) {
        if (is_snan(a) || is_snan(b) || is_snan(c)) {
            result.exception = FPSCR_VXSNAN_BIT;
            set_fp_exception(cpu, FPSCR_VXSNAN_BIT);
        }
        clear_fifr(cpu);
        if (isnan(a)) {
            result.value = make_quiet(a);
            return result;
        }
        if (isnan(b)) {
            result.value = make_quiet(b);
            return result;
        }
        if (isnan(c)) {
            result.value = make_quiet(c);
            return result;
        }
        result.exception = isnan(a * c) ? FPSCR_VXIMZ_BIT : FPSCR_VXISI_BIT;
        set_fp_exception(cpu, result.exception);
        result.value = f64_value(PPC_F64_QNAN_BITS);
        return result;
    }

    if (isinf(a) || isinf(b) || isinf(c))
        clear_fifr(cpu);
    return result;
}

/** Frozen copy of ppc_fmadd_op. */
static void ref_fmadd_op(CPUState* cpu, u8 d, u8 a, u8 c, u8 b, bool single, bool subtract, bool negative) {
    FPRes product = ref_madd_msub(cpu, cpu->fpr[a], cpu->fpr[c], cpu->fpr[b], subtract, single);
    if (fp_invalid_gated(cpu, &product))
        return;

    if (single) {
        f32 tmp = force_single(cpu, product.value);
        f32 result = (negative && !isnan(tmp)) ? -tmp : tmp;
        cpu->fpr[d] = (f64)result;
        cpu->ps1[d] = (f64)result;
        if (!subtract && !negative) {
            cpu->fpscr =
                (cpu->fpscr & ~(FPSCR_FI_BIT | FPSCR_FR_BIT)) | ((product.value != (f64)tmp) ? FPSCR_FI_BIT : 0u);
        }
        set_fprf(cpu, classify_f32(result));
    } else {
        f64 tmp = force_double(cpu, product.value);
        f64 result = (negative && !isnan(tmp)) ? -tmp : tmp;
        cpu->fpr[d] = result;
        set_fprf(cpu, classify_f64(result));
    }
}

/** Frozen copy of ppc_ps_madd_op. */
static void ref_ps_madd_op(CPUState* cpu, u8 d, u8 a, u8 c, u8 b, bool subtract, bool negative) {
    f32 tmp0 = force_single(cpu, ref_madd_msub(cpu, cpu->fpr[a], cpu->fpr[c], cpu->fpr[b], subtract, true).value);
    f32 tmp1 = force_single(cpu, ref_madd_msub(cpu, cpu->ps1[a], cpu->ps1[c], cpu->ps1[b], subtract, true).value);
    f32 ps0 = (negative && !isnan(tmp0)) ? -tmp0 : tmp0;
    f32 ps1 = (negative && !isnan(tmp1)) ? -tmp1 : tmp1;
    ps_write_both(cpu, d, ps0, ps1);
    set_fprf(cpu, classify_f32(ps0));
}

/** Frozen copy of ppc_ps_madds0. */
static void ref_ps_madds0(CPUState* cpu, u8 d, u8 a, u8 c, u8 b) {
    f32 ps0 = force_single(cpu, ref_madd_msub(cpu, cpu->fpr[a], cpu->fpr[c], cpu->fpr[b], false, true).value);
    f32 ps1 = force_single(cpu, ref_madd_msub(cpu, cpu->ps1[a], cpu->fpr[c], cpu->ps1[b], false, true).value);
    ps_write_both(cpu, d, ps0, ps1);
    set_fprf(cpu, classify_f32(ps0));
}

/** Frozen copy of ppc_ps_madds1. */
static void ref_ps_madds1(CPUState* cpu, u8 d, u8 a, u8 c, u8 b) {
    f32 ps0 = force_single(cpu, ref_madd_msub(cpu, cpu->fpr[a], cpu->ps1[c], cpu->fpr[b], false, true).value);
    f32 ps1 = force_single(cpu, ref_madd_msub(cpu, cpu->ps1[a], cpu->ps1[c], cpu->ps1[b], false, true).value);
    ps_write_both(cpu, d, ps0, ps1);
    set_fprf(cpu, classify_f32(ps0));
}

enum { REG_A = 1, REG_C = 2, REG_B = 3, REG_D = 4 };

static CPUState g_live;
static CPUState g_ref;
static u64 g_cases;
static u64 g_tie_adjusted;
static u64 g_tie_kept;
static u64 g_mismatches;
static u32 g_fpscr_start;

/** Returns a value from its IEEE-754 double bits. */
static f64 dbl(u64 bits) {
    return f64_value(bits);
}

/** Returns the next value of a xorshift64* generator. */
static u64 next_random(u64* state) {
    *state ^= *state >> 12;
    *state ^= *state << 25;
    *state ^= *state >> 27;
    return *state * 0x2545F4914F6CDD1Dull;
}

/** Prints the first few mismatches with their inputs and counts every one. */
static void mismatch(const char* what, f64 a, f64 c, f64 b, u32 mode) {
    if (g_mismatches < 20)
        fprintf(stderr, "mismatch %s: a %016llx c %016llx b %016llx fpscr %08x mode %u\n", what,
                (unsigned long long)f64_bits(a), (unsigned long long)f64_bits(c), (unsigned long long)f64_bits(b),
                g_fpscr_start, mode);
    g_mismatches++;
}

/** Puts both CPU states in the same starting state with the given operands and arms the host FP mode. */
static void load_state(f64 a, f64 c, f64 b, f64 a1, f64 c1, f64 b1) {
    memset(&g_live, 0, sizeof g_live);
    g_live.fpscr = g_fpscr_start;
    g_live.fpr[REG_A] = a;
    g_live.fpr[REG_C] = c;
    g_live.fpr[REG_B] = b;
    g_live.ps1[REG_A] = a1;
    g_live.ps1[REG_C] = c1;
    g_live.ps1[REG_B] = b1;
    g_live.fpr[REG_D] = dbl(0x123456789ABCDEFull);
    g_live.ps1[REG_D] = dbl(0xFEDCBA987654321ull);
    g_ref = g_live;
    ppc_fpscr_control_updated(&g_live);
    g_ref.fpscr = g_live.fpscr;
}

/** Whether the live and reference destination registers and FPSCR are identical to the bit. */
static bool states_equal(void) {
    return f64_bits(g_live.fpr[REG_D]) == f64_bits(g_ref.fpr[REG_D]) &&
           f64_bits(g_live.ps1[REG_D]) == f64_bits(g_ref.ps1[REG_D]) && g_live.fpscr == g_ref.fpscr;
}

/** Compares ni_madd_msub and every caller with the frozen copies for one operand triple (ps1 gets a second one). */
static void compare(f64 a, f64 c, f64 b, f64 a1, f64 c1, f64 b1, u32 mode) {
    for (int single = 0; single < 2; single++) {
        for (int sub = 0; sub < 2; sub++) {
            load_state(a, c, b, a1, c1, b1);
            FPRes live = ni_madd_msub(&g_live, a, c, b, sub, single);
            FPRes ref = ref_madd_msub(&g_ref, a, c, b, sub, single);
            g_cases++;
            if (f64_bits(live.value) != f64_bits(ref.value) || live.exception != ref.exception ||
                g_live.fpscr != g_ref.fpscr)
                mismatch(single ? (sub ? "msub single" : "madd single") : (sub ? "msub double" : "madd double"), a, c,
                         b, mode);
            if (single && !isnan(ref.value)) {
                const u64 raw = f64_bits(fma(a, force_25bit_c(c), sub ? -b : b));
                if (f64_bits(ref.value) != raw)
                    g_tie_adjusted++;
                else if ((raw & 0x000000001FFFFFFFull) == 0x0000000010000000ull)
                    g_tie_kept++;
            }
            for (int negative = 0; negative < 2; negative++) {
                load_state(a, c, b, a1, c1, b1);
                ppc_fmadd_op(&g_live, REG_D, REG_A, REG_C, REG_B, single, sub, negative);
                ref_fmadd_op(&g_ref, REG_D, REG_A, REG_C, REG_B, single, sub, negative);
                if (!states_equal())
                    mismatch("fmadd_op", a, c, b, mode);
                if (single) {
                    load_state(a, c, b, a1, c1, b1);
                    ppc_ps_madd_op(&g_live, REG_D, REG_A, REG_C, REG_B, sub, negative);
                    ref_ps_madd_op(&g_ref, REG_D, REG_A, REG_C, REG_B, sub, negative);
                    if (!states_equal())
                        mismatch("ps_madd_op", a, c, b, mode);
                }
            }
        }
    }
    load_state(a, c, b, a1, c1, b1);
    ppc_ps_madds0(&g_live, REG_D, REG_A, REG_C, REG_B);
    ref_ps_madds0(&g_ref, REG_D, REG_A, REG_C, REG_B);
    if (!states_equal())
        mismatch("ps_madds0", a, c, b, mode);
    load_state(a, c, b, a1, c1, b1);
    ppc_ps_madds1(&g_live, REG_D, REG_A, REG_C, REG_B);
    ref_ps_madds1(&g_ref, REG_D, REG_A, REG_C, REG_B);
    if (!states_equal())
        mismatch("ps_madds1", a, c, b, mode);
}

static const u64 kSpecials[] = {
    0x0000000000000000ull, 0x8000000000000000ull, 0x0000000000000001ull, 0x800FFFFFFFFFFFFFull, 0x000FFFFFFFFFFFFFull,
    0x0010000000000000ull, 0x3FF0000000000000ull, 0xBFF8000000000000ull, 0x3FF0000010000000ull, 0x3FF00000F0000001ull,
    0x7FEFFFFFFFFFFFFFull, 0xFFEFFFFFFFFFFFFFull, 0x47EFFFFFE0000000ull, 0x47EFFFFFF0000000ull, 0x380FFFFFFFFFFFFFull,
    0x3810000000000000ull, 0x3690000000000000ull, 0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FF8000000000001ull,
    0xFFF8000000000000ull, 0x7FF0000000000001ull, 0xFFF4000000000000ull, 0x4010000000000003ull, 0xC00921FB54442D18ull,
    0x3E70000000000000ull, 0x7FFFFFFFF8000000ull, 0xFFFFFFFFFFFFFFFFull,
};

/** Runs every triple of special values. */
static void run_specials(u32 mode) {
    const size_t n = sizeof kSpecials / sizeof kSpecials[0];
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < n; j++)
            for (size_t k = 0; k < n; k++)
                compare(dbl(kSpecials[i]), dbl(kSpecials[j]), dbl(kSpecials[k]), dbl(kSpecials[k]), dbl(kSpecials[i]),
                        dbl(kSpecials[j]), mode);
}

/** Returns a random single-precision value widened to double, in the range games use. */
static f64 game_value(u64* state) {
    const u64 r = next_random(state);
    const u32 exponent = 127u - 20u + (u32)(r % 41u);
    const u32 bits = ((u32)(r >> 8) & 0x80000000u) | (exponent << 23) | ((u32)(r >> 20) & 0x7FFFFFu);
    f32 value;
    memcpy(&value, &bits, sizeof value);
    return (f64)value;
}

/** Runs random bit patterns and random game-range single values. */
static void run_random(u32 mode, u64 seed, int count) {
    u64 state = seed;
    for (int i = 0; i < count; i++) {
        compare(dbl(next_random(&state)), dbl(next_random(&state)), dbl(next_random(&state)), dbl(next_random(&state)),
                dbl(next_random(&state)), dbl(next_random(&state)), mode);
        compare(game_value(&state), game_value(&state), game_value(&state), game_value(&state), game_value(&state),
                game_value(&state), mode);
    }
}

/**
 * Runs inputs whose rounded result has the single even-tie pattern in its low bits: target t has the pattern,
 * a*c is near t, and b = t - round(a*c) puts the exact sum within half an ulp of t, usually with a nonzero error.
 */
static void run_ties(u32 mode, u64 seed, int count) {
    u64 state = seed;
    for (int i = 0; i < count; i++) {
        const u64 r = next_random(&state);
        const u64 exponent = (u64)(1023 - 30 + (int)(r % 61u)) << 52;
        const u64 sign = r & 0x8000000000000000ull;
        const u64 high = (next_random(&state) & 0x000FFFFFE0000000ull);
        const f64 t = dbl(sign | exponent | high | 0x0000000010000000ull);
        const f64 c = force_25bit_c(1.0 + (f64)(next_random(&state) & 0xFFFFFu) * 0x1p-23);
        const f64 a = t / c;
        const f64 b = t - fma(a, c, 0.0);
        compare(a, c, b, a, c, -b, mode);
    }
}

/** Runs every input set in one FPSCR starting state. */
static void run_mode(u32 fpscr, u32 mode) {
    g_fpscr_start = fpscr;
    run_specials(mode);
    run_random(mode, 0x9E3779B97F4A7C15ull + mode, 20000);
    run_ties(mode, 0xD1B54A32D192ED03ull + mode, 20000);
}

int main(void) {
    const u32 sticky = FPSCR_VXSNAN_BIT | FPSCR_FI_BIT | FPSCR_FR_BIT;
    u32 mode = 0;
    for (u32 rn = 0; rn < 4; rn++)
        for (u32 ni = 0; ni < 2; ni++)
            for (u32 ve = 0; ve < 2; ve++)
                for (u32 pre = 0; pre < 2; pre++)
                    run_mode(rn | (ni ? FPSCR_NI_BIT : 0u) | (ve ? FPSCR_VE_BIT : 0u) | (pre ? sticky : 0u), mode++);
    memset(&g_live, 0, sizeof g_live);
    ppc_fpscr_control_updated(&g_live);
    printf("madd: %llu cases, %llu single results moved by the even-tie correction, %llu on the even-tie pattern kept, "
           "%llu mismatches\n",
           (unsigned long long)g_cases, (unsigned long long)g_tie_adjusted, (unsigned long long)g_tie_kept,
           (unsigned long long)g_mismatches);
    check(g_mismatches == 0, "live fused multiply-add equals the frozen copy");
    check(g_tie_adjusted > 0, "the even-tie correction was exercised");
    check(g_tie_kept > 0, "even-tie results with no error were exercised");
    return test_finish("madd test passed");
}
