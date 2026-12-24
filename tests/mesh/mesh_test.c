// SPDX-License-Identifier: GPL-3.0-or-later
#include "hooks.h"
#include "mesh.h"
#include "mesh_layout.h"
#include "sym_map.h"
#include "test_sym.h"
#include "test_util.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FN_POINT 0x80001000u
#define FN_MULTIPLY 0x80001100u
#define FN_SKIN_2 0x80001200u
#define FN_SKIN_3 0x80001300u
#define FN_SKIN_4 0x80001400u
#define CALLER 0x80002000u
#define MEM1 0x80000000u
#define MEM2 0x90000000u
#define UNMAPPED 0x70000000u
#define MEM2_SIZE 0x100000u
#define SKIN 0x1000u
#define STREAMS 0x1100u
#define WEIGHTS 0x2000u
#define INDICES 0x6000u
#define PALETTE 0x10000u
#define IN_POSITIONS 0x20000u
#define IN_NORMALS 0x30000u
#define OUT_POSITIONS 0x40000u
#define OUT_NORMALS 0x50000u
#define ARENA_END 0x60000u
#define PALETTE_COUNT 256u
#define VERTICES 1501u
#define GUARD 16u
#define ROUNDS 20000u
#define SKIN_ROUNDS 40u
#define DOUBLE_ERROR 1e-6
#define SKIN_WEIGHTS_AT 0x14u
#define SKIN_INDICES_AT 0x50u
#define SKIN_END 0x54u
#define STREAMS_FIRST 0x08u
#define STREAMS_END 0x34u
#define FORMAT_WEIGHTS 0x1234u
#define FORMAT_POSITIONS 0x5678u
#define FORMAT_NORMALS 0x9ABCu

typedef enum { PATH_SIMD, PATH_PORTABLE, PATH_COUNT } Path;

/** One float result in double precision with the largest term of its sum. */
typedef struct {
    double value;
    double largest;
} Reference;

static u32 g_seed = 1u;
static double g_worst[PATH_COUNT];
static char g_layout_path[256];

static const char g_layout[] = "# made-up mesh layout\n"
                               "streams_count = 8\n"
                               "streams_normal_gap = 0x0C  # hexadecimal\n"
                               "streams_normal_size = 0x10\n"
                               "streams_position_size = 0x18\n"
                               "\n"
                               "streams_in_normals = 0x1C\n"
                               "streams_in_positions = 0x20\n"
                               "streams_out_normals = 0x2C\n"
                               "streams_out_positions = 0x30\n"
                               "  skin_weights\t=20 \r\n"
                               "skin_indices = 0X50\n"
                               "gqr_weights = 0x1234\n"
                               "gqr_positions = 0x5678\n"
                               "gqr_normals = 0x9abc";

/** The offsets g_layout gives the words of the streams structure. */
static const u32 g_stream_at[MESH_LAYOUT_LABELS] = {
    [MESH_STREAMS_OUT_POSITIONS] = 0x30u, [MESH_STREAMS_OUT_NORMALS] = 0x2Cu,   [MESH_STREAMS_IN_POSITIONS] = 0x20u,
    [MESH_STREAMS_IN_NORMALS] = 0x1Cu,    [MESH_STREAMS_POSITION_SIZE] = 0x18u, [MESH_STREAMS_NORMAL_SIZE] = 0x10u,
    [MESH_STREAMS_NORMAL_GAP] = 0x0Cu,    [MESH_STREAMS_COUNT] = 0x08u,
};

/** Returns the next pseudo-random number, 0 to 2^31 - 1. */
static u32 next_random(void) {
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed >> 1;
}

/** Returns a random float between -limit and limit. */
static float random_float(float limit) {
    return ((float)next_random() / 1073741824.0f - 1.0f) * limit;
}

/** Reads a big-endian float. */
static float get_float(const u8* p) {
    const u32 bits = read_be32(p);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

/** Writes a big-endian float. */
static void put_float(u8* p, float value) {
    u32 bits;
    memcpy(&bits, &value, sizeof(bits));
    write_be32(p, bits);
}

/** Writes count random floats up to limit at p. */
static void put_random(u8* p, u32 count, float limit) {
    for (u32 i = 0; i < count; i++)
        put_float(p + i * 4u, random_float(limit));
}

/** Writes a random matrix: axes up to limit, translation up to shift, and random words after the rows. */
static void put_matrix(u8* p, float limit, float shift) {
    for (u32 r = 0; r < 4u; r++) {
        put_random(p + r * 16u, 3u, r < 3u ? limit : shift);
        write_be32(p + r * 16u + 12u, next_random());
    }
}

/** Adds weight * (v by the matrix at m), a point or a direction, to component c of the reference. */
static void add_terms(Reference* ref, const u8* v, const u8* m, u32 c, double weight, bool is_point) {
    for (u32 r = 0; r < (is_point ? 4u : 3u); r++) {
        const double factor = r < 3u ? (double)get_float(v + r * 4u) : 1.0;
        const double term = weight * factor * (double)get_float(m + r * 16u + c * 4u);
        ref->value += term;
        ref->largest = fmax(ref->largest, fabs(term));
    }
}

/** Returns the distance between neighbouring floats of the given exponent range that holds value. */
static double float_ulp(double value) {
    int exponent = 0;
    frexp(value, &exponent);
    return ldexp(1.0, exponent - 24 > -149 ? exponent - 24 : -149);
}

/**
 * Returns true when the float at p is within what the maths guarantees, for any input: half a float ulp of the result,
 * from the one rounding to single precision, plus DOUBLE_ERROR float ulps of the largest term. The latter covers the
 * kernel and this reference, whose additions in double precision are off by at most 235 * 2^-53 times the largest of
 * at most 16 terms together, under 4.5e-7 float ulps of it. Keeps the worst share of the bound.
 */
static bool close_to(const u8* p, const Reference* ref, Path path) {
    const double bound = 0.5 * float_ulp(ref->value) + DOUBLE_ERROR * float_ulp(ref->largest);
    const double share = fabs((double)get_float(p) - ref->value) / bound;
    if (share > g_worst[path])
        g_worst[path] = share;
    return share <= 1.0;
}

/** Returns true when out holds v by the matrix at m. */
static bool vector_matches(const u8* out, const u8* v, const u8* m, bool is_point, Path path) {
    bool ok = true;
    for (u32 c = 0; c < 3u; c++) {
        Reference ref = {0};
        add_terms(&ref, v, m, c, 1.0, is_point);
        ok &= close_to(out + c * 4u, &ref, path);
    }
    return ok;
}

/** Runs the skin kernel of a path. */
static void run_skin(const MeshSkin* s, Path path) {
    if (path == PATH_SIMD)
        mesh_skin(s);
    else
        mesh_skin_portable(s);
}

/** Point kernels against the reference, out of place and in place. */
static void test_point(Path path) {
    void (*const fn)(u8*, const u8*, const u8*) = path == PATH_SIMD ? mesh_point : mesh_point_portable;
    bool ok = true;
    bool in_place = true;
    bool bounded = true;
    for (u32 i = 0; i < ROUNDS; i++) {
        u8 m[MESH_MATRIX_SIZE];
        u8 in[MESH_VECTOR_SIZE];
        u8 out[MESH_VECTOR_SIZE + 1u];
        put_matrix(m, i & 1u ? 1.0f : 1e5f, 1e5f);
        put_random(in, 3u, i & 2u ? 1e5f : 10.0f);
        out[MESH_VECTOR_SIZE] = 0xA5u;
        fn(out, in, m);
        ok &= vector_matches(out, in, m, true, path);
        bounded &= out[MESH_VECTOR_SIZE] == 0xA5u;
        fn(in, in, m);
        in_place &= memcmp(in, out, MESH_VECTOR_SIZE) == 0;
    }
    check(ok, "P1 a point matches the reference");
    check(in_place, "P2 an in-place point gives the same result");
    check(bounded, "P3 a point writes 12 bytes");
}

/** Product kernels against the reference: rows, flags, untouched words and overlapping arguments. */
static void test_multiply(Path path) {
    void (*const fn)(u8*, const u8*, const u8*) = path == PATH_SIMD ? mesh_multiply : mesh_multiply_portable;
    bool ok = true;
    bool flags = true;
    bool untouched = true;
    bool overlap = true;
    for (u32 i = 0; i < ROUNDS; i++) {
        u8 a[MESH_MATRIX_SIZE];
        u8 b[MESH_MATRIX_SIZE];
        u8 out[MESH_MATRIX_SIZE];
        put_matrix(a, i & 1u ? 1.0f : 1e5f, 1e5f);
        put_matrix(b, i & 2u ? 1.0f : 1e5f, 1e5f);
        memset(out, 0xA5, sizeof(out));
        fn(out, a, b);
        for (u32 r = 0; r < 4u; r++)
            ok &= vector_matches(out + r * 16u, a + r * 16u, b, r == 3u, path);
        flags &= read_be32(out + 12) == (read_be32(a + 12) & read_be32(b + 12));
        for (u32 r = 1; r < 4u; r++)
            untouched &= read_be32(out + r * 16u + 12u) == 0xA5A5A5A5u;
        u8 same[MESH_MATRIX_SIZE];
        memcpy(same, i & 1u ? a : b, sizeof(same));
        fn(same, i & 1u ? same : a, i & 1u ? b : same);
        for (u32 r = 0; r < 4u; r++)
            overlap &= memcmp(same + r * 16u, out + r * 16u, r ? 12u : 16u) == 0;
    }
    check(ok, "M1 a product matches the reference");
    check(flags, "M2 the flags word is the AND of both");
    check(untouched, "M3 the words after rows 1 to 3 are left alone");
    check(overlap, "M4 a product into A or B gives the same result");
}

/** Fills the weights and indices of count vertices: every zero pattern, sums of 128 and random bytes; indices 0, 255.
 */
static void put_influences(u8* weights, u8* indices, u32 count, u32 n) {
    for (u32 i = 0; i < count; i++) {
        u8* w = weights + i * n;
        u32 left = 128u;
        for (u32 k = 0; k < n; k++) {
            if (i & 1u) {
                w[k] = (u8)(next_random() >> 8);
            } else {
                w[k] = (u8)(k + 1u < n ? next_random() % (left + 1u) : left);
                left -= w[k];
            }
            if ((i >> 1) & (1u << k))
                w[k] = 0;
            indices[i * n + k] = (u8)(next_random() >> 8);
        }
        indices[i * n + i % n] = i % 3u ? (i % 3u == 1u ? 0u : 255u) : indices[i * n + i % n];
    }
}

/** Returns true when the outputs of a skin call match the reference computed from the given input copies. */
static bool skin_matches(const MeshSkin* s, const u8* positions, const u8* normals, Path path) {
    bool ok = true;
    for (u32 i = 0; i < s->count; i++) {
        for (u32 c = 0; c < 3u; c++) {
            Reference position = {0};
            Reference normal = {0};
            for (u32 k = 0; k < s->influences; k++) {
                const u8 weight = s->weights[i * s->influences + k];
                if (k && !weight)
                    break;
                const u8* m = s->palette + s->indices[i * s->influences + k] * MESH_MATRIX_SIZE;
                add_terms(&position, positions + i * 12u, m, c, weight / 128.0, true);
                add_terms(&normal, normals + i * 12u, m, c, weight / 128.0, false);
            }
            ok &= close_to(s->out_positions + i * 12u + c * 4u, &position, path);
            ok &= close_to(s->out_normals + i * 12u + c * 4u, &normal, path);
        }
    }
    return ok;
}

/** Skin kernels against the reference for 2, 3 and 4 influences, out of place and in place, with guard bytes. */
static void test_skin(Path path) {
    static u8 palette[PALETTE_COUNT * MESH_MATRIX_SIZE];
    static u8 weights[VERTICES * 4u];
    static u8 indices[VERTICES * 4u];
    static u8 positions[VERTICES * MESH_VECTOR_SIZE];
    static u8 normals[VERTICES * MESH_VECTOR_SIZE];
    static u8 out_positions[VERTICES * MESH_VECTOR_SIZE + GUARD];
    static u8 out_normals[VERTICES * MESH_VECTOR_SIZE + GUARD];
    static u8 copy[VERTICES * MESH_VECTOR_SIZE];
    bool ok = true;
    bool bounded = true;
    bool in_place = true;
    for (u32 i = 0; i < SKIN_ROUNDS; i++) {
        for (u32 n = 2; n <= 4u; n++) {
            for (u32 m = 0; m < PALETTE_COUNT; m++)
                put_matrix(palette + m * MESH_MATRIX_SIZE, i & 1u ? 1.0f : 1e5f, i & 2u ? 1e5f : 100.0f);
            put_influences(weights, indices, VERTICES, n);
            put_random(positions, VERTICES * 3u, i & 4u ? 1e5f : 100.0f);
            put_random(normals, VERTICES * 3u, 1.0f);
            const u32 count = i == 0 ? 1u : VERTICES - i % 4u;
            const u32 size = count * MESH_VECTOR_SIZE;
            memset(out_positions, 0xA5, sizeof(out_positions));
            memset(out_normals, 0xA5, sizeof(out_normals));
            MeshSkin s = {out_positions, out_normals, positions, normals, palette, weights, indices, n, count};
            run_skin(&s, path);
            ok &= skin_matches(&s, positions, normals, path);
            for (u32 g = 0; g < GUARD; g++)
                bounded &= out_positions[size + g] == 0xA5u && out_normals[size + g] == 0xA5u;
            memcpy(copy, positions, size);
            s.out_positions = positions;
            run_skin(&s, path);
            in_place &= memcmp(positions, out_positions, size) == 0;
            memcpy(positions, copy, size);
            s.out_positions = out_positions;
            s.out_normals = normals;
            run_skin(&s, path);
            in_place &= memcmp(normals, out_normals, size) == 0;
        }
    }
    check(ok, "S1 skinned vertices match the reference");
    check(bounded, "S2 a skin call writes nothing past its outputs");
    check(in_place, "S3 in-place skinning gives the same result");
}

/** Returns the first output float of one vertex at (1, 1, 1) whose matrix k has only the translation x = 2^k. */
static float weigh(Path path, u32 n, u32 w0, u32 w1, u32 w2, u32 w3) {
    u8 palette[4][MESH_MATRIX_SIZE] = {0};
    const u8 weights[4] = {(u8)w0, (u8)w1, (u8)w2, (u8)w3};
    const u8 indices[4] = {0, 1, 2, 3};
    u8 in[MESH_VECTOR_SIZE];
    u8 out[2][MESH_VECTOR_SIZE];
    for (u32 k = 0; k < 4u; k++)
        put_float(palette[k] + 48, (float)(1u << k));
    for (u32 c = 0; c < 3u; c++)
        put_float(in + c * 4u, 1.0f);
    const MeshSkin s = {out[0], out[1], in, in, palette[0], weights, indices, n, 1u};
    run_skin(&s, path);
    return get_float(out[0]);
}

/** The weight rule with exact values, and non-finite inputs. */
static void test_weights(Path path) {
    check(weigh(path, 2, 128, 128, 0, 0) == 3.0f, "W1 two influences count");
    check(weigh(path, 3, 128, 128, 128, 0) == 7.0f, "W2 three influences count");
    check(weigh(path, 4, 128, 128, 128, 128) == 15.0f, "W3 four influences count");
    check(weigh(path, 4, 0, 128, 128, 128) == 14.0f, "W4 a zero first weight does not end the list");
    check(weigh(path, 4, 128, 0, 128, 128) == 1.0f, "W5 a zero second weight ends the list");
    check(weigh(path, 4, 128, 128, 0, 128) == 3.0f, "W6 a zero third weight ends the list");
    check(weigh(path, 4, 128, 128, 128, 0) == 7.0f, "W7 a zero fourth weight adds nothing");
    check(weigh(path, 4, 0, 0, 128, 128) == 0.0f, "W8 zero first and second weights give 0");
    check(weigh(path, 2, 255, 1, 0, 0) == 257.0f / 128.0f, "W9 a weight is its byte over 128");

    u8 m[MESH_MATRIX_SIZE] = {0};
    u8 v[MESH_VECTOR_SIZE] = {0};
    u8 out[2][MESH_VECTOR_SIZE];
    put_float(m + 48, INFINITY);
    put_float(v, NAN);
    const u8 weights[4] = {64, 64, 0, 64};
    const u8 indices[4] = {0, 0, 200, 200};
    MeshSkin s = {out[0], out[1], v, v, m, weights, indices, 4u, 1u};
    run_skin(&s, path);
    check(isnan(get_float(out[0])) && isnan(get_float(out[1])), "W10 a NaN input gives NaN");
    put_float(v, 0.0f);
    run_skin(&s, path);
    check(isinf(get_float(out[0])) && get_float(out[1]) == 0.0f, "W11 an infinite translation leaves normals alone");
}

/** Calls the hooked function at fn. Returns true when a hook handled it. */
static bool call(CPUState* cpu, u32 fn, u32 a0, u32 a1, u32 a2) {
    cpu->gpr[3] = a0;
    cpu->gpr[4] = a1;
    cpu->gpr[5] = a2;
    cpu->lr = CALLER;
    cpu->pc = fn;
    return hooks_dispatch(cpu, fn);
}

/** Writes the streams word of a label for the skin call laid out in the memory area at base. */
static void set_stream(CPUState* cpu, u32 base, u32 label, u32 value) {
    mem_write32(cpu, base + STREAMS + g_stream_at[label], value);
}

/** Lays out a valid skin call of count vertices with 4 influences in the area at base and sets the number formats. */
static void set_up_skin(CPUState* cpu, u32 base, u32 count) {
    memset(guest_range(cpu, base, ARENA_END), 0xA5, ARENA_END);
    u8* palette = guest_range(cpu, base + PALETTE, PALETTE_COUNT * MESH_MATRIX_SIZE);
    for (u32 m = 0; m < PALETTE_COUNT; m++)
        put_matrix(palette + m * MESH_MATRIX_SIZE, 1.0f, 100.0f);
    put_influences(guest_range(cpu, base + WEIGHTS, VERTICES * 4u), guest_range(cpu, base + INDICES, VERTICES * 4u),
                   VERTICES, 4u);
    put_random(guest_range(cpu, base + IN_POSITIONS, VERTICES * MESH_VECTOR_SIZE), VERTICES * 3u, 100.0f);
    put_random(guest_range(cpu, base + IN_NORMALS, VERTICES * MESH_VECTOR_SIZE), VERTICES * 3u, 1.0f);
    mem_write32(cpu, base + SKIN + SKIN_WEIGHTS_AT, base + WEIGHTS);
    mem_write32(cpu, base + SKIN + SKIN_INDICES_AT, base + INDICES);
    set_stream(cpu, base, MESH_STREAMS_OUT_POSITIONS, base + OUT_POSITIONS);
    set_stream(cpu, base, MESH_STREAMS_OUT_NORMALS, base + OUT_NORMALS);
    set_stream(cpu, base, MESH_STREAMS_IN_POSITIONS, base + IN_POSITIONS);
    set_stream(cpu, base, MESH_STREAMS_IN_NORMALS, base + IN_NORMALS);
    set_stream(cpu, base, MESH_STREAMS_POSITION_SIZE, 4u);
    set_stream(cpu, base, MESH_STREAMS_NORMAL_SIZE, 4u);
    set_stream(cpu, base, MESH_STREAMS_NORMAL_GAP, 0);
    set_stream(cpu, base, MESH_STREAMS_COUNT, count);
    cpu->gqr[5] = FORMAT_WEIGHTS;
    cpu->gqr[6] = FORMAT_POSITIONS;
    cpu->gqr[7] = FORMAT_NORMALS;
}

/** Calls the hook for n influences on the skin call in the area at base. */
static bool call_skin(CPUState* cpu, u32 base, u32 n) {
    const u32 fns[] = {FN_SKIN_2, FN_SKIN_3, FN_SKIN_4};
    return call(cpu, fns[n - 2u], base + PALETTE, base + SKIN, base + STREAMS);
}

/** Returns true when fn on the skin call in MEM1 with palette is declined with memory and registers unchanged. */
static bool declined_by(CPUState* cpu, u32 fn, u32 palette) {
    static u8 before[ARENA_END];
    const u8* memory = guest_range(cpu, MEM1, ARENA_END);
    memcpy(before, memory, ARENA_END);
    const u64 count = mesh_hooks_stats().declined;
    const bool handled = call(cpu, fn, palette, MEM1 + SKIN, MEM1 + STREAMS);
    return !handled && memcmp(before, memory, ARENA_END) == 0 && cpu->pc == fn && cpu->gpr[3] == palette &&
           mesh_hooks_stats().declined == count + 1u;
}

/** declined_by for the skin function with 4 influences. */
static bool declined_with(CPUState* cpu, u32 palette) {
    return declined_by(cpu, FN_SKIN_4, palette);
}

/** declined_with for the usual palette. */
static bool declined(CPUState* cpu) {
    return declined_with(cpu, MEM1 + PALETTE);
}

/** The point and product hooks in one memory area. */
static void test_small_hooks(CPUState* cpu, u32 base) {
    u8* m = guest_range(cpu, base + PALETTE, 3u * MESH_MATRIX_SIZE);
    u8* v = guest_range(cpu, base + IN_POSITIONS, 2u * MESH_VECTOR_SIZE);
    put_matrix(m, 1.0f, 100.0f);
    put_matrix(m + 64, 1.0f, 100.0f);
    put_random(v, 3u, 100.0f);
    const u32 out = base + IN_POSITIONS + MESH_VECTOR_SIZE;
    check(call(cpu, FN_POINT, out, base + IN_POSITIONS, base + PALETTE) && cpu->pc == CALLER && cpu->gpr[3] == out,
          "H1 a point call is handled, returns to the caller and keeps r3");
    check(vector_matches(v + MESH_VECTOR_SIZE, v, m, true, PATH_SIMD), "H2 the point hook writes the point");
    u8 expected[MESH_VECTOR_SIZE];
    memcpy(expected, v + MESH_VECTOR_SIZE, sizeof(expected));
    check(call(cpu, FN_POINT, base + IN_POSITIONS, base + IN_POSITIONS, base + PALETTE) &&
              memcmp(v, expected, sizeof(expected)) == 0,
          "H3 an in-place point call gives the same point");
    const u32 product = base + PALETTE + 128u;
    write_be32(m + 128 + 28, 0x12345678u);
    check(call(cpu, FN_MULTIPLY, product, base + PALETTE, base + PALETTE + 64u) && cpu->pc == CALLER &&
              cpu->gpr[3] == product,
          "H4 a product call is handled, returns to the caller and keeps r3");
    bool ok = read_be32(m + 128 + 12) == (read_be32(m + 12) & read_be32(m + 64 + 12)) &&
              read_be32(m + 128 + 28) == 0x12345678u;
    for (u32 r = 0; r < 4u; r++)
        ok &= vector_matches(m + 128 + r * 16u, m + r * 16u, m + 64, r == 3u, PATH_SIMD);
    check(ok, "H5 the product hook writes the product and the flags");
}

/** Point and product calls with one argument outside memory are declined with nothing written. */
static void test_small_declines(CPUState* cpu) {
    static u8 before[ARENA_END];
    const u32 good[3] = {MEM1 + PALETTE, MEM1 + PALETTE + 64u, MEM1 + PALETTE + 128u};
    const u32 bad[] = {0, UNMAPPED, MEM1 + cpu->ram_size - 8u, MEM2 + cpu->exram_size - 8u, 0xFFFFFFF8u};
    const u8* memory = guest_range(cpu, MEM1, ARENA_END);
    memcpy(before, memory, ARENA_END);
    bool ok = true;
    for (u32 arg = 0; arg < 3u; arg++) {
        for (u32 i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            u32 a[3] = {good[0], good[1], good[2]};
            a[arg] = bad[i];
            ok &= !call(cpu, FN_POINT, a[0], a[1], a[2]) && cpu->pc == FN_POINT;
            ok &= !call(cpu, FN_MULTIPLY, a[0], a[1], a[2]) && cpu->pc == FN_MULTIPLY;
        }
    }
    check(ok && memcmp(before, memory, ARENA_END) == 0, "D1 arguments outside memory are declined, nothing written");
    check(mesh_hooks_stats().declined == 30u, "D2 the declined calls are counted");
    cpu->gqr[0] = 4u;
    ok = !call(cpu, FN_POINT, good[0], good[1], good[2]) && cpu->pc == FN_POINT &&
         !call(cpu, FN_MULTIPLY, good[0], good[1], good[2]) && cpu->pc == FN_MULTIPLY;
    cpu->gqr[0] = 0x00040000u;
    ok &= !call(cpu, FN_POINT, good[0], good[1], good[2]) && !call(cpu, FN_MULTIPLY, good[0], good[1], good[2]);
    cpu->gqr[0] = 0;
    check(ok && memcmp(before, memory, ARENA_END) == 0 && mesh_hooks_stats().declined == 34u,
          "D3 another plain float format is declined and counted, nothing written");
}

/** The skin hooks in one memory area: 2, 3 and 4 influences, counts, in-place streams and the area's last bytes. */
static void test_skin_hooks(CPUState* cpu, u32 base) {
    static u8 positions[VERTICES * MESH_VECTOR_SIZE];
    static u8 normals[VERTICES * MESH_VECTOR_SIZE];
    const u32 size = VERTICES * MESH_VECTOR_SIZE;
    for (u32 n = 2; n <= 4u; n++) {
        for (u32 in_place = 0; in_place < 2u; in_place++) {
            set_up_skin(cpu, base, VERTICES);
            memcpy(positions, guest_range(cpu, base + IN_POSITIONS, size), size);
            memcpy(normals, guest_range(cpu, base + IN_NORMALS, size), size);
            const u32 out_positions = base + (in_place ? IN_POSITIONS : OUT_POSITIONS);
            const u32 out_normals = base + (in_place ? IN_NORMALS : OUT_NORMALS);
            set_stream(cpu, base, MESH_STREAMS_OUT_POSITIONS, out_positions | (in_place ? 0x40000000u : 0));
            set_stream(cpu, base, MESH_STREAMS_OUT_NORMALS, out_normals);
            check(call_skin(cpu, base, n) && cpu->pc == CALLER && cpu->gpr[3] == base + PALETTE,
                  "K1 a skin call is handled, returns to the caller and keeps r3");
            const MeshSkin s = {.out_positions = guest_range(cpu, out_positions, size),
                                .out_normals = guest_range(cpu, out_normals, size),
                                .palette = guest_range(cpu, base + PALETTE, PALETTE_COUNT * MESH_MATRIX_SIZE),
                                .weights = guest_range(cpu, base + WEIGHTS, VERTICES * n),
                                .indices = guest_range(cpu, base + INDICES, VERTICES * n),
                                .influences = n,
                                .count = VERTICES};
            check(skin_matches(&s, positions, normals, PATH_SIMD), "K2 the skin hook writes the skinned vertices");
        }
    }
    const u32 counts[] = {0, 0xFFFFFFFFu, 0x80000000u};
    for (u32 i = 0; i < 3u; i++) {
        set_up_skin(cpu, base, counts[i]);
        check(call_skin(cpu, base, 4u) && cpu->pc == CALLER && mem_read32(cpu, base + OUT_POSITIONS) == 0xA5A5A5A5u &&
                  mem_read32(cpu, base + OUT_NORMALS) == 0xA5A5A5A5u,
              "K3 a count of 0 or less is handled and writes nothing");
    }
    set_up_skin(cpu, base, 1u);
    check(call_skin(cpu, base, 4u) && mem_read32(cpu, base + OUT_POSITIONS + 8u) != 0xA5A5A5A5u &&
              mem_read32(cpu, base + OUT_POSITIONS + 12u) == 0xA5A5A5A5u &&
              mem_read32(cpu, base + OUT_NORMALS + 12u) == 0xA5A5A5A5u,
          "K4 a count of 1 writes one vertex");
}

/** A palette that ends with the area is accepted up to its last matrix; an unused index past it does not matter. */
static void test_palette_end(CPUState* cpu) {
    const u32 palette = MEM1 + cpu->ram_size - 2u * MESH_MATRIX_SIZE;
    set_up_skin(cpu, MEM1, 1u);
    u8* m = guest_range(cpu, palette, 2u * MESH_MATRIX_SIZE);
    put_matrix(m, 1.0f, 100.0f);
    put_matrix(m + MESH_MATRIX_SIZE, 1.0f, 100.0f);
    mem_write32(cpu, MEM1 + WEIGHTS, 0x40400040u);
    mem_write32(cpu, MEM1 + INDICES, 0x0001FFFFu);
    check(call(cpu, FN_SKIN_4, palette, MEM1 + SKIN, MEM1 + STREAMS),
          "E1 indices that no weight uses may lie outside memory");
    const u32 size = MESH_VECTOR_SIZE;
    const MeshSkin s = {.out_positions = guest_range(cpu, MEM1 + OUT_POSITIONS, size),
                        .out_normals = guest_range(cpu, MEM1 + OUT_NORMALS, size),
                        .palette = m,
                        .weights = guest_range(cpu, MEM1 + WEIGHTS, 4u),
                        .indices = guest_range(cpu, MEM1 + INDICES, 4u),
                        .influences = 4u,
                        .count = 1u};
    check(skin_matches(&s, guest_range(cpu, MEM1 + IN_POSITIONS, size), guest_range(cpu, MEM1 + IN_NORMALS, size),
                       PATH_SIMD),
          "E2 the last matrix of the area is used");
    mem_write32(cpu, MEM1 + INDICES, 0x0002FFFFu);
    memset(guest_range(cpu, MEM1 + OUT_POSITIONS, size), 0xA5, size);
    check(declined_with(cpu, palette), "E3 a used index outside memory is declined");
}

/** Every reason to decline a skin call: formats, sizes, memory and overlap, each with nothing written. */
static void test_skin_declines(CPUState* cpu) {
    const u32 formats[][2] = {{5, 0}, {5, FORMAT_WEIGHTS ^ 0x80000000u}, {5, FORMAT_POSITIONS},
                              {6, 0}, {6, FORMAT_POSITIONS ^ 1u},        {7, FORMAT_NORMALS ^ 0x10000u}};
    for (u32 i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
        set_up_skin(cpu, MEM1, 9u);
        cpu->gqr[formats[i][0]] = formats[i][1];
        check(declined(cpu), "F1 another number format is declined");
    }
    const u32 fns[] = {FN_SKIN_2, FN_SKIN_3, FN_SKIN_4};
    for (u32 i = 0; i < 3u; i++) {
        set_up_skin(cpu, MEM1, 9u);
        cpu->gqr[0] = 0x00040004u;
        check(declined_by(cpu, fns[i], MEM1 + PALETTE), "F1b another plain float format is declined");
        cpu->gqr[0] = 0;
        check(call_skin(cpu, MEM1, i + 2u), "F1c the same call with plain floats is handled");
    }
    const u32 words[][2] = {{MESH_STREAMS_POSITION_SIZE, 2},
                            {MESH_STREAMS_NORMAL_SIZE, 1},
                            {MESH_STREAMS_NORMAL_GAP, 4},
                            {MESH_STREAMS_COUNT, 0x7FFFFFFFu},
                            {MESH_STREAMS_COUNT, 0x15555556u},
                            {MESH_STREAMS_COUNT, 0x40000001u},
                            {MESH_STREAMS_OUT_POSITIONS, UNMAPPED},
                            {MESH_STREAMS_OUT_NORMALS, UNMAPPED},
                            {MESH_STREAMS_IN_POSITIONS, UNMAPPED},
                            {MESH_STREAMS_IN_NORMALS, UNMAPPED},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + cpu->ram_size - 107u},
                            {MESH_STREAMS_OUT_NORMALS, MEM1 + cpu->ram_size - 107u},
                            {MESH_STREAMS_IN_POSITIONS, MEM1 + cpu->ram_size - 107u},
                            {MESH_STREAMS_IN_NORMALS, MEM2 + cpu->exram_size - 107u},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + IN_POSITIONS + 12u},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + IN_POSITIONS - 107u},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + IN_NORMALS},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + OUT_NORMALS + 107u},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + WEIGHTS + 35u},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + INDICES - 107u},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + PALETTE - 107u},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + PALETTE + 255u * 64u + 63u},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + SKIN + SKIN_END - 1u},
                            {MESH_STREAMS_OUT_NORMALS, MEM1 + SKIN + SKIN_WEIGHTS_AT - 107u},
                            {MESH_STREAMS_OUT_POSITIONS, MEM1 + STREAMS + STREAMS_END - 1u},
                            {MESH_STREAMS_OUT_NORMALS, MEM1 + STREAMS + STREAMS_FIRST - 107u},
                            {MESH_STREAMS_OUT_POSITIONS, (MEM1 + IN_POSITIONS + 12u) | 0x40000000u},
                            {MESH_STREAMS_OUT_NORMALS, MEM1 + IN_NORMALS + 12u},
                            {MESH_STREAMS_OUT_NORMALS, MEM1 + IN_POSITIONS},
                            {MESH_STREAMS_OUT_NORMALS, MEM1 + WEIGHTS},
                            {MESH_STREAMS_OUT_NORMALS, MEM1 + INDICES},
                            {MESH_STREAMS_OUT_NORMALS, MEM1 + PALETTE}};
    for (u32 i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        set_up_skin(cpu, MEM1, 9u);
        mem_write8(cpu, MEM1 + INDICES, 255u);
        set_stream(cpu, MEM1, words[i][0], words[i][1]);
        char what[96];
        snprintf(what, sizeof(what), "F2 %s = %08x is declined", mesh_layout_label_name((MeshLayoutLabel)words[i][0]),
                 words[i][1]);
        check(declined(cpu), what);
    }
    for (u32 i = 0; i < 2u; i++) {
        set_up_skin(cpu, MEM1, 9u);
        mem_write32(cpu, MEM1 + SKIN + (i ? SKIN_INDICES_AT : SKIN_WEIGHTS_AT), MEM1 + cpu->ram_size - 35u);
        check(declined(cpu), "F3 weights or indices past memory are declined");
    }
    set_up_skin(cpu, MEM1, 9u);
    check(declined_with(cpu, UNMAPPED), "F4 a palette outside memory is declined");
    check(!call(cpu, FN_SKIN_4, MEM1 + PALETTE, UNMAPPED, MEM1 + STREAMS) &&
              !call(cpu, FN_SKIN_4, MEM1 + PALETTE, MEM1 + SKIN, MEM1 + cpu->ram_size - STREAMS_END + 4u) &&
              !call(cpu, FN_SKIN_4, MEM1 + PALETTE, MEM1 + cpu->ram_size - SKIN_END + 4u, MEM1 + STREAMS),
          "F5 structures outside memory are declined");
    check(call_skin(cpu, MEM1, 4u), "F6 the unchanged call is handled");
}

/** Structures that end with the area and outputs beside the named words are accepted: the checks follow the layout. */
static void test_layout_spans(CPUState* cpu) {
    set_up_skin(cpu, MEM1, 1u);
    set_stream(cpu, MEM1, MESH_STREAMS_OUT_POSITIONS, MEM1 + SKIN + SKIN_WEIGHTS_AT - MESH_VECTOR_SIZE);
    set_stream(cpu, MEM1, MESH_STREAMS_OUT_NORMALS, MEM1 + SKIN + SKIN_END);
    check(call_skin(cpu, MEM1, 4u), "L1 outputs right before and after the skin's words are accepted");
    set_up_skin(cpu, MEM1, 1u);
    set_stream(cpu, MEM1, MESH_STREAMS_OUT_NORMALS, MEM1 + STREAMS + STREAMS_END);
    check(call_skin(cpu, MEM1, 4u), "L2 an output right after the streams' words is accepted");
    const u32 skin = MEM1 + cpu->ram_size - SKIN_END;
    mem_write32(cpu, skin + SKIN_WEIGHTS_AT, MEM1 + WEIGHTS);
    mem_write32(cpu, skin + SKIN_INDICES_AT, MEM1 + INDICES);
    check(call(cpu, FN_SKIN_4, MEM1 + PALETTE, skin, MEM1 + STREAMS), "L3 a skin that ends with the area is accepted");
    set_up_skin(cpu, MEM1, 1u);
    const u32 streams = MEM1 + cpu->ram_size - STREAMS_END;
    memcpy(guest_range(cpu, streams, STREAMS_END), guest_range(cpu, MEM1 + STREAMS, STREAMS_END), STREAMS_END);
    check(call(cpu, FN_SKIN_4, MEM1 + PALETTE, MEM1 + SKIN, streams), "L4 streams that end with the area are accepted");
}

/** Reads layout text. Returns true when the result is ok and, for a fault, when the reason contains reason. */
static bool layout_gives(const char* text, const char* reason) {
    char error[128] = "";
    MeshLayout layout;
    FILE* file = fmemopen((void*)(uintptr_t)text, strlen(text), "r");
    if (!file)
        return false;
    const bool ok = mesh_layout_read(&layout, file, error, sizeof(error));
    fclose(file);
    return reason ? !ok && strstr(error, reason) != NULL : ok && !error[0];
}

/** layout_gives for the made-up layout with the line of label replaced by line, which may be empty. */
static bool changed_layout_gives(MeshLayoutLabel label, const char* line, const char* reason) {
    char text[sizeof(g_layout) + 256u];
    const char* at = strstr(g_layout, mesh_layout_label_name(label));
    const char* end = at + strcspn(at, "\n");
    snprintf(text, sizeof(text), "%.*s%s%s", (int)(at - g_layout), g_layout, line, end);
    return layout_gives(text, reason);
}

/** The layout reader: values, spans and every fault. */
static void test_layout(void) {
    char error[128] = "";
    MeshLayout layout;
    check(mesh_layout_load(&layout, g_layout_path, error, sizeof(error)), "Y1 a valid layout loads");
    bool same =
        layout.value[MESH_SKIN_WEIGHTS] == SKIN_WEIGHTS_AT && layout.value[MESH_SKIN_INDICES] == SKIN_INDICES_AT &&
        layout.value[MESH_GQR_WEIGHTS] == FORMAT_WEIGHTS && layout.value[MESH_GQR_POSITIONS] == FORMAT_POSITIONS &&
        layout.value[MESH_GQR_NORMALS] == FORMAT_NORMALS;
    for (u32 label = MESH_STREAMS_OUT_POSITIONS; label <= MESH_STREAMS_COUNT; label++)
        same &= layout.value[label] == g_stream_at[label];
    check(same, "Y2 every number is read");
    check(layout.skin.first == SKIN_WEIGHTS_AT && layout.skin.first + layout.skin.size == SKIN_END &&
              layout.streams.first == STREAMS_FIRST && layout.streams.first + layout.streams.size == STREAMS_END,
          "Y3 the spans cover the named words");
    for (u32 label = 0; label < MESH_LAYOUT_LABELS; label++) {
        char reason[64];
        snprintf(reason, sizeof(reason), "%s is missing", mesh_layout_label_name((MeshLayoutLabel)label));
        check(changed_layout_gives((MeshLayoutLabel)label, "", reason), "Y4 a missing label is a fault");
    }
    check(changed_layout_gives(MESH_SKIN_WEIGHTS, "skin_weights = 24\nskin_weights = 24", "repeats skin_weights"),
          "Y5 a duplicate label is a fault");
    static const char* const bad[] = {"skin_weights =",
                                      "skin_weights = x",
                                      "skin_weights = -4",
                                      "skin_weights = 20 4",
                                      "skin_weights = 20,",
                                      "skin_weights = 0x",
                                      "skin_weights = 0xG",
                                      "skin_weights = 4294967296",
                                      "skin_weights = +20",
                                      "skin_weights = = 20",
                                      "skin_weights = 99999999999999999999999"};
    for (u32 i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        check(changed_layout_gives(MESH_SKIN_WEIGHTS, bad[i], "no valid number for skin_weights"), bad[i]);
    check(changed_layout_gives(MESH_SKIN_WEIGHTS, "skin_weights 20", "does not parse"), "Y6 a line without =");
    check(changed_layout_gives(MESH_SKIN_WEIGHTS, "skin_weight = 20", "unknown label"), "Y7 an unknown label");
    check(changed_layout_gives(MESH_SKIN_WEIGHTS, "skin_weights = 22", "multiple of 4"), "Y8 an unaligned offset");
    check(changed_layout_gives(MESH_STREAMS_COUNT, "streams_count = 4096", "multiple of 4"),
          "Y9 an offset past the bound");
    check(changed_layout_gives(MESH_STREAMS_COUNT, "streams_count = 0xFFFFFFFC", "multiple of 4"),
          "Y10 an offset near 2^32");
    check(changed_layout_gives(MESH_STREAMS_COUNT, "streams_count = 4092", NULL), "Y11 the last offset is accepted");
    check(changed_layout_gives(MESH_STREAMS_COUNT, "streams_count = 0x30", "are the same offset"),
          "Y12 two words at one offset");
    check(changed_layout_gives(MESH_GQR_WEIGHTS, "gqr_weights = 0xFFFFFFFF", NULL),
          "Y13 any register value is accepted");
    check(!mesh_layout_load(&layout, "/nonexistent/mesh.layout", error, sizeof(error)) && strstr(error, "missing") &&
              !mesh_layout_load(&layout, NULL, error, sizeof(error)),
          "Y14 a missing file is a fault");
    check(!mesh_layout_load(&layout, "/", error, sizeof(error)), "Y15 a folder is a fault");
}

/** Without a valid layout the skin functions stay with the game; points and products run natively. */
static void test_without_layout(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    check(mesh_hooks_init(map, "/nonexistent/mesh.layout"), "X1 a missing layout is no failure");
    check(!hooks_has_handler(FN_SKIN_2) && !hooks_has_handler(FN_SKIN_3) && !hooks_has_handler(FN_SKIN_4),
          "X2 the skin functions are not hooked");
    set_up_skin(cpu, MEM1, 1u);
    check(!call_skin(cpu, MEM1, 4u) && mem_read32(cpu, MEM1 + OUT_POSITIONS) == 0xA5A5A5A5u,
          "X3 a skin call stays the game's");
    check(call(cpu, FN_POINT, MEM1 + OUT_POSITIONS, MEM1 + IN_POSITIONS, MEM1 + PALETTE) &&
              call(cpu, FN_MULTIPLY, MEM1 + OUT_NORMALS, MEM1 + PALETTE, MEM1 + PALETTE),
          "X4 points and products run natively");
    mesh_hooks_report();
}

/** Writes the made-up layout to a new temporary file named in g_layout_path. Returns false when that fails. */
static bool write_layout(void) {
    const char* folder = getenv("TMPDIR");
    snprintf(g_layout_path, sizeof(g_layout_path), "%s/mesh-layout.XXXXXX", folder && *folder ? folder : "/tmp");
    const int fd = mkstemp(g_layout_path);
    FILE* file = fd >= 0 ? fdopen(fd, "w") : NULL;
    if (!file)
        return false;
    const bool written = fputs(g_layout, file) >= 0;
    return fclose(file) == 0 && written;
}

/** The counts of the report. */
static void test_stats(CPUState* cpu, const SymMap* map) {
    hooks_init(map);
    check(mesh_hooks_init(map, g_layout_path), "R1 the hooks are registered");
    set_up_skin(cpu, MEM1, 7u);
    call(cpu, FN_POINT, MEM1 + OUT_POSITIONS, MEM1 + IN_POSITIONS, MEM1 + PALETTE);
    call(cpu, FN_MULTIPLY, MEM1 + OUT_NORMALS, MEM1 + PALETTE, MEM1 + PALETTE);
    call_skin(cpu, MEM1, 2u);
    call_skin(cpu, MEM1, 3u);
    call_skin(cpu, MEM1, 3u);
    call_skin(cpu, MEM1, 4u);
    const MeshHooksStats stats = mesh_hooks_stats();
    check(stats.points == 1u && stats.multiplies == 1u && stats.skins[0] == 1u && stats.skins[1] == 2u &&
              stats.skins[2] == 1u && stats.vertices == 28u && stats.declined == 0,
          "R2 calls and vertices are counted");
    mesh_hooks_report();
}

/** Returns true when every mesh function is hooked (or none, when hooked is false) with THAWMERE_MESH set to value. */
static bool switch_gives(const SymMap* map, const char* value, bool hooked) {
    if (value)
        setenv("THAWMERE_MESH", value, 1);
    else
        unsetenv("THAWMERE_MESH");
    hooks_init(map);
    bool ok = mesh_hooks_init(map, g_layout_path);
    for (u32 i = 0; i < map->count; i++)
        ok &= hooks_has_handler(map->entries[i].address) == hooked;
    return ok;
}

/** The switch, a missing name and a name that is already hooked. */
static void test_switch(CPUState* cpu, const SymMap* map, const SymMap* partial) {
    check(switch_gives(map, NULL, true), "T1 unset hooks the functions");
    check(switch_gives(map, "", true), "T2 an empty value hooks the functions");
    check(switch_gives(map, "1", true), "T3 1 hooks the functions");
    check(switch_gives(map, "bogus", true), "T4 another value hooks the functions");
    check(switch_gives(map, "0", false), "T5 0 hooks nothing");
    mesh_hooks_report();
    check(switch_gives(partial, NULL, true), "T6 a missing name is no failure");
    check(!hooks_has_handler(FN_SKIN_3) && !call(cpu, FN_SKIN_3, 0, 0, 0), "T7 a missing name stays the game's");
    check(!mesh_hooks_init(partial, g_layout_path), "T8 a name that is already hooked is a failure");
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    cpu.exram = (u8*)calloc(1, MEM2_SIZE);
    cpu.exram_size = MEM2_SIZE;
    SymMap map = {.capacity = 5u, .entries = (SymMapEntry*)calloc(5u, sizeof(SymMapEntry))};
    SymMap partial = {.capacity = 5u, .entries = (SymMapEntry*)calloc(5u, sizeof(SymMapEntry))};
    if (!cpu.exram || !map.entries || !partial.entries || !write_layout())
        return 2;
    test_sym_add(&map, FN_POINT, 0x10, "mesh_transform_point");
    test_sym_add(&map, FN_MULTIPLY, 0x10, "mesh_matrix_multiply");
    test_sym_add(&map, FN_SKIN_2, 0x10, "mesh_skin_2");
    test_sym_add(&map, FN_SKIN_3, 0x10, "mesh_skin_3");
    test_sym_add(&map, FN_SKIN_4, 0x10, "mesh_skin_4");
    test_sym_add(&partial, FN_POINT, 0x10, "mesh_transform_point");
    test_sym_add(&partial, FN_SKIN_4, 0x10, "mesh_skin_4");

    for (Path path = PATH_SIMD; path < PATH_COUNT; path++) {
        test_point(path);
        test_multiply(path);
        test_skin(path);
        test_weights(path);
    }
    unsetenv("THAWMERE_MESH");
    hooks_init(&map);
    mesh_hooks_init(&map, g_layout_path);
    test_small_declines(&cpu);
    test_small_hooks(&cpu, MEM1);
    test_small_hooks(&cpu, MEM2);
    test_skin_hooks(&cpu, MEM1);
    test_skin_hooks(&cpu, MEM2);
    test_palette_end(&cpu);
    test_skin_declines(&cpu);
    test_layout_spans(&cpu);
    test_layout();
    test_without_layout(&cpu, &map);
    test_stats(&cpu, &map);
    test_switch(&cpu, &map, &partial);

    printf("largest share of the error bound: %s %.3f, portable %.3f\n",
           mesh_has_simd() ? "AVX2" : "portable (no AVX2 build)", g_worst[PATH_SIMD], g_worst[PATH_PORTABLE]);
    remove(g_layout_path);
    free(map.entries);
    free(partial.entries);
    free(cpu.exram);
    cpu_free(&cpu);
    return test_finish("mesh: all checks passed");
}
