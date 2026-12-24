// SPDX-License-Identifier: GPL-3.0-or-later
#include "mesh.h"

#include "hooks.h"
#include "mesh_layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__AVX2__) && defined(__FMA__)
#define MESH_AVX2 1
#include <immintrin.h>
#else
#define MESH_AVX2 0
#endif

#define ROW_SIZE 16u
#define WEIGHT_SCALE (1.0 / 128.0)
#define INFLUENCES_MIN 2u
#define COMPONENT_SIZE 4u
#define GQR_PLAIN 0u
#define GQR_PLAIN_FLOAT 0u
#define GQR_WEIGHTS 5u
#define GQR_POSITIONS 6u
#define GQR_NORMALS 7u

/** The rows of a guest matrix. Sums are kept in double precision and rounded once, when a result is stored. */
typedef struct {
    double row[4][3];
} Matrix;

typedef struct {
    const u8* start;
    u64 size;
} Range;

static bool g_enabled;
static MeshLayout g_layout;
static char g_layout_error[128];
static MeshHooksStats g_stats;

/** Reads a big-endian float. */
static inline double load_float(const u8* p) {
    const u32 bits = read_be32(p);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return (double)value;
}

/** Rounds value to single precision and writes it as a big-endian float. */
static inline void store_float(u8* p, double value) {
    const float rounded = (float)value;
    u32 bits;
    memcpy(&bits, &rounded, sizeof(bits));
    write_be32(p, bits);
}

/** Reads a guest vector. */
static inline void load_vector(double v[3], const u8* p) {
    for (u32 c = 0; c < 3u; c++)
        v[c] = load_float(p + c * 4u);
}

/** Writes a guest vector. */
static inline void store_vector(u8* p, const double v[3]) {
    for (u32 c = 0; c < 3u; c++)
        store_float(p + c * 4u, v[c]);
}

/** Reads the four rows of a guest matrix without their last words. */
static inline void load_matrix(Matrix* m, const u8* p) {
    for (u32 r = 0; r < 4u; r++)
        load_vector(m->row[r], p + r * ROW_SIZE);
}

/** Sets out to v as a direction by m. */
static inline void direction(double out[3], const double v[3], const Matrix* m) {
    for (u32 c = 0; c < 3u; c++)
        out[c] = v[0] * m->row[0][c] + v[1] * m->row[1][c] + v[2] * m->row[2][c];
}

/** Sets out to v as a point by m. */
static inline void point(double out[3], const double v[3], const Matrix* m) {
    direction(out, v, m);
    for (u32 c = 0; c < 3u; c++)
        out[c] += m->row[3][c];
}

void mesh_point_portable(u8* out, const u8* in, const u8* m) {
    Matrix matrix;
    double v[3];
    double result[3];
    load_matrix(&matrix, m);
    load_vector(v, in);
    point(result, v, &matrix);
    store_vector(out, result);
}

void mesh_multiply_portable(u8* out, const u8* a, const u8* b) {
    Matrix ma;
    Matrix mb;
    double result[4][3];
    const u32 flags = read_be32(a + MESH_VECTOR_SIZE) & read_be32(b + MESH_VECTOR_SIZE);
    load_matrix(&ma, a);
    load_matrix(&mb, b);
    for (u32 r = 0; r < 3u; r++)
        direction(result[r], ma.row[r], &mb);
    point(result[3], ma.row[3], &mb);
    for (u32 r = 0; r < 4u; r++)
        store_vector(out + r * ROW_SIZE, result[r]);
    write_be32(out + MESH_VECTOR_SIZE, flags);
}

void mesh_skin_portable(const MeshSkin* s) {
    const u32 n = s->influences;
    for (u32 i = 0; i < s->count; i++) {
        const u8* weights = s->weights + (size_t)i * n;
        const u8* indices = s->indices + (size_t)i * n;
        const size_t at = (size_t)i * MESH_VECTOR_SIZE;
        Matrix blend = {0};
        for (u32 k = 0; k < n && (k == 0 || weights[k]); k++) {
            const double weight = (double)weights[k] * WEIGHT_SCALE;
            Matrix m;
            load_matrix(&m, s->palette + (size_t)indices[k] * MESH_MATRIX_SIZE);
            for (u32 r = 0; r < 4u; r++) {
                for (u32 c = 0; c < 3u; c++)
                    blend.row[r][c] += weight * m.row[r][c];
            }
        }
        double position[3];
        double normal[3];
        double out_position[3];
        double out_normal[3];
        load_vector(position, s->in_positions + at);
        load_vector(normal, s->in_normals + at);
        point(out_position, position, &blend);
        direction(out_normal, normal, &blend);
        store_vector(s->out_positions + at, out_position);
        store_vector(s->out_normals + at, out_normal);
    }
}

#if MESH_AVX2

/** Returns the byte shuffle that swaps the first three words of a row and clears the fourth. */
static inline __m128i swap_mask(void) {
    return _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, -1, -1, -1, -1);
}

/** Reads a matrix row; the fourth lane is 0. */
static inline __m256d load_row(const u8* p) {
    const __m128i raw = _mm_loadu_si128((const __m128i*)p);
    return _mm256_cvtps_pd(_mm_castsi128_ps(_mm_shuffle_epi8(raw, swap_mask())));
}

/** Reads the 12 bytes of a guest vector; the fourth lane is 0. */
static inline __m256d load_vec3(const u8* p) {
    int z;
    memcpy(&z, p + 8, sizeof(z));
    const __m128i raw = _mm_insert_epi32(_mm_loadl_epi64((const __m128i*)p), z, 2);
    return _mm256_cvtps_pd(_mm_castsi128_ps(_mm_shuffle_epi8(raw, swap_mask())));
}

/** Rounds v to single precision and writes the 12 bytes of a guest vector. */
static inline void store_vec3(u8* p, __m256d v) {
    const __m128i raw = _mm_shuffle_epi8(_mm_castps_si128(_mm256_cvtpd_ps(v)), swap_mask());
    const int z = _mm_extract_epi32(raw, 2);
    _mm_storel_epi64((__m128i*)p, raw);
    memcpy(p + 8, &z, sizeof(z));
}

/** Returns v.x * r0 + v.y * r1 + v.z * r2. */
static inline __m256d direction_simd(__m256d v, __m256d r0, __m256d r1, __m256d r2) {
    const __m256d z = _mm256_mul_pd(_mm256_permute4x64_pd(v, 0xAA), r2);
    const __m256d yz = _mm256_fmadd_pd(_mm256_permute4x64_pd(v, 0x55), r1, z);
    return _mm256_fmadd_pd(_mm256_permute4x64_pd(v, 0x00), r0, yz);
}

/** Returns v.x * r0 + v.y * r1 + v.z * r2 + r3. */
static inline __m256d point_simd(__m256d v, __m256d r0, __m256d r1, __m256d r2, __m256d r3) {
    const __m256d z = _mm256_fmadd_pd(_mm256_permute4x64_pd(v, 0xAA), r2, r3);
    const __m256d yz = _mm256_fmadd_pd(_mm256_permute4x64_pd(v, 0x55), r1, z);
    return _mm256_fmadd_pd(_mm256_permute4x64_pd(v, 0x00), r0, yz);
}

void mesh_point(u8* out, const u8* in, const u8* m) {
    const __m256d v = load_vec3(in);
    store_vec3(out, point_simd(v, load_row(m), load_row(m + 16), load_row(m + 32), load_row(m + 48)));
}

void mesh_multiply(u8* out, const u8* a, const u8* b) {
    const u32 flags = read_be32(a + MESH_VECTOR_SIZE) & read_be32(b + MESH_VECTOR_SIZE);
    const __m256d b0 = load_row(b);
    const __m256d b1 = load_row(b + 16);
    const __m256d b2 = load_row(b + 32);
    const __m256d b3 = load_row(b + 48);
    const __m256d r0 = direction_simd(load_row(a), b0, b1, b2);
    const __m256d r1 = direction_simd(load_row(a + 16), b0, b1, b2);
    const __m256d r2 = direction_simd(load_row(a + 32), b0, b1, b2);
    const __m256d r3 = point_simd(load_row(a + 48), b0, b1, b2, b3);
    store_vec3(out, r0);
    write_be32(out + MESH_VECTOR_SIZE, flags);
    store_vec3(out + 16, r1);
    store_vec3(out + 32, r2);
    store_vec3(out + 48, r3);
}

/** Returns a weight byte as a factor in every lane. */
static inline __m256d load_weight(const u8* p) {
    return _mm256_set1_pd((double)*p * WEIGHT_SCALE);
}

/** mesh_skin for n influences; n is a constant at every call so that each count gets its own loop. */
static inline __attribute__((always_inline)) void skin_simd(const MeshSkin* s, u32 n) {
    const u8* weights = s->weights;
    const u8* indices = s->indices;
    size_t at = 0;
    for (u32 i = 0; i < s->count; i++, weights += n, indices += n, at += MESH_VECTOR_SIZE) {
        const u8* m = s->palette + (size_t)indices[0] * MESH_MATRIX_SIZE;
        __m256d weight = load_weight(weights);
        __m256d r0 = _mm256_mul_pd(weight, load_row(m));
        __m256d r1 = _mm256_mul_pd(weight, load_row(m + 16));
        __m256d r2 = _mm256_mul_pd(weight, load_row(m + 32));
        __m256d r3 = _mm256_mul_pd(weight, load_row(m + 48));
        for (u32 k = 1; k < n && weights[k]; k++) {
            m = s->palette + (size_t)indices[k] * MESH_MATRIX_SIZE;
            weight = load_weight(weights + k);
            r0 = _mm256_fmadd_pd(weight, load_row(m), r0);
            r1 = _mm256_fmadd_pd(weight, load_row(m + 16), r1);
            r2 = _mm256_fmadd_pd(weight, load_row(m + 32), r2);
            r3 = _mm256_fmadd_pd(weight, load_row(m + 48), r3);
        }
        const __m256d position = load_vec3(s->in_positions + at);
        const __m256d normal = load_vec3(s->in_normals + at);
        store_vec3(s->out_positions + at, point_simd(position, r0, r1, r2, r3));
        store_vec3(s->out_normals + at, direction_simd(normal, r0, r1, r2));
    }
}

void mesh_skin(const MeshSkin* s) {
    switch (s->influences) {
    case 2:
        skin_simd(s, 2);
        break;
    case 3:
        skin_simd(s, 3);
        break;
    default:
        skin_simd(s, 4);
        break;
    }
}

#else

void mesh_point(u8* out, const u8* in, const u8* m) {
    mesh_point_portable(out, in, m);
}

void mesh_multiply(u8* out, const u8* a, const u8* b) {
    mesh_multiply_portable(out, a, b);
}

void mesh_skin(const MeshSkin* s) {
    mesh_skin_portable(s);
}

#endif

bool mesh_has_simd(void) {
    return MESH_AVX2;
}

/** Counts a call left to the game. Returns false, the filter result that runs the game's code. */
static bool decline(void) {
    g_stats.declined++;
    return false;
}

/** Returns true when the register for plain float loads and stores holds the float format, as in normal code. */
static inline bool plain_floats(const CPUState* cpu) {
    return cpu->gqr[GQR_PLAIN] == GQR_PLAIN_FLOAT;
}

/** Filter on mesh_transform_point(out, in, matrix). */
static bool hook_point(CPUState* cpu) {
    u8* out = guest_range(cpu, hook_arg(cpu, 0), MESH_VECTOR_SIZE);
    const u8* in = guest_range(cpu, hook_arg(cpu, 1), MESH_VECTOR_SIZE);
    const u8* m = guest_range(cpu, hook_arg(cpu, 2), MESH_MATRIX_SIZE);
    if (!out || !in || !m || !plain_floats(cpu))
        return decline();
    mesh_point(out, in, m);
    g_stats.points++;
    cpu->pc = cpu->lr;
    return true;
}

/** Filter on mesh_matrix_multiply(out, a, b). */
static bool hook_multiply(CPUState* cpu) {
    u8* out = guest_range(cpu, hook_arg(cpu, 0), MESH_MATRIX_SIZE);
    const u8* a = guest_range(cpu, hook_arg(cpu, 1), MESH_MATRIX_SIZE);
    const u8* b = guest_range(cpu, hook_arg(cpu, 2), MESH_MATRIX_SIZE);
    if (!out || !a || !b || !plain_floats(cpu))
        return decline();
    mesh_multiply(out, a, b);
    g_stats.multiplies++;
    cpu->pc = cpu->lr;
    return true;
}

/** guest_range for a size computed in 64 bits; a size past 32 bits is refused. */
static u8* wide_range(CPUState* cpu, u32 addr, u64 size) {
    return size <= UINT32_MAX ? guest_range(cpu, addr, (u32)size) : NULL;
}

/** Returns true when the two ranges share a byte. */
static bool overlaps(Range a, Range b) {
    const uintptr_t a_start = (uintptr_t)a.start;
    const uintptr_t b_start = (uintptr_t)b.start;
    return a_start < b_start + b.size && b_start < a_start + a.size;
}

/** Returns the highest index of the skin's streams, counting those that a zero weight leaves unused. */
static u32 highest_index(const MeshSkin* s) {
    const size_t total = (size_t)s->count * s->influences;
    u8 highest = 0;
    for (size_t i = 0; i < total; i++)
        highest = s->indices[i] > highest ? s->indices[i] : highest;
    return highest;
}

/** Returns the highest index the skin's vertices use. */
static u32 highest_used_index(const MeshSkin* s) {
    const u32 n = s->influences;
    u32 highest = 0;
    for (u32 i = 0; i < s->count; i++) {
        const u8* weights = s->weights + (size_t)i * n;
        const u8* indices = s->indices + (size_t)i * n;
        for (u32 k = 0; k < n && (k == 0 || weights[k]); k++)
            highest = indices[k] > highest ? indices[k] : highest;
    }
    return highest;
}

/** Maps the palette up to matrix highest into s. Returns false when it leaves guest memory or meets an output. */
static bool map_palette(CPUState* cpu, MeshSkin* s, u32 palette, u32 highest, Range positions, Range normals) {
    const u32 size = (highest + 1u) * MESH_MATRIX_SIZE;
    s->palette = guest_range(cpu, palette, size);
    const Range range = {s->palette, size};
    return s->palette && !overlaps(positions, range) && !overlaps(normals, range);
}

/** Reads the word a layout label names in the mapped span of its structure. */
static inline u32 layout_word(const u8* words, const MeshSpan* span, MeshLayoutLabel label) {
    return read_be32(words + (g_layout.value[label] - span->first));
}

/** Returns the word a layout label names in the mapped skin structure. */
static inline u32 skin_word(const u8* skin, MeshLayoutLabel label) {
    return layout_word(skin, &g_layout.skin, label);
}

/** Returns the word a layout label names in the mapped streams structure. */
static inline u32 streams_word(const u8* streams, MeshLayoutLabel label) {
    return layout_word(streams, &g_layout.streams, label);
}

/**
 * Maps every stream of a skin call of count vertices into s; skin and streams are the mapped spans of the two
 * structures. Returns false when the call must go to the game.
 */
static bool map_skin(CPUState* cpu, MeshSkin* s, const u8* skin, const u8* streams) {
    const u64 vectors = (u64)s->count * MESH_VECTOR_SIZE;
    const u64 bytes = (u64)s->count * s->influences;
    s->out_positions = wide_range(cpu, streams_word(streams, MESH_STREAMS_OUT_POSITIONS), vectors);
    s->out_normals = wide_range(cpu, streams_word(streams, MESH_STREAMS_OUT_NORMALS), vectors);
    s->in_positions = wide_range(cpu, streams_word(streams, MESH_STREAMS_IN_POSITIONS), vectors);
    s->in_normals = wide_range(cpu, streams_word(streams, MESH_STREAMS_IN_NORMALS), vectors);
    s->weights = wide_range(cpu, skin_word(skin, MESH_SKIN_WEIGHTS), bytes);
    s->indices = wide_range(cpu, skin_word(skin, MESH_SKIN_INDICES), bytes);
    if (!s->out_positions || !s->out_normals || !s->in_positions || !s->in_normals || !s->weights || !s->indices)
        return false;
    const Range positions = {s->out_positions, vectors};
    const Range normals = {s->out_normals, vectors};
    const Range in_positions = {s->in_positions, vectors};
    const Range in_normals = {s->in_normals, vectors};
    const Range others[] = {
        {s->weights, bytes}, {s->indices, bytes}, {skin, g_layout.skin.size}, {streams, g_layout.streams.size}};
    if (overlaps(positions, normals) || overlaps(positions, in_normals) || overlaps(normals, in_positions) ||
        (s->out_positions != s->in_positions && overlaps(positions, in_positions)) ||
        (s->out_normals != s->in_normals && overlaps(normals, in_normals)))
        return false;
    for (u32 i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
        if (overlaps(positions, others[i]) || overlaps(normals, others[i]))
            return false;
    }
    const u32 palette = hook_arg(cpu, 0);
    return map_palette(cpu, s, palette, highest_index(s), positions, normals) ||
           map_palette(cpu, s, palette, highest_used_index(s), positions, normals);
}

/** Shared body of the skin filters: (palette, skin, streams) with the given influences per vertex. */
static bool hook_skin(CPUState* cpu, u32 influences) {
    const u8* skin = guest_range(cpu, hook_arg(cpu, 1) + g_layout.skin.first, g_layout.skin.size);
    const u8* streams = guest_range(cpu, hook_arg(cpu, 2) + g_layout.streams.first, g_layout.streams.size);
    if (!skin || !streams || !plain_floats(cpu) || cpu->gqr[GQR_WEIGHTS] != g_layout.value[MESH_GQR_WEIGHTS] ||
        cpu->gqr[GQR_POSITIONS] != g_layout.value[MESH_GQR_POSITIONS] ||
        cpu->gqr[GQR_NORMALS] != g_layout.value[MESH_GQR_NORMALS] ||
        streams_word(streams, MESH_STREAMS_POSITION_SIZE) != COMPONENT_SIZE ||
        streams_word(streams, MESH_STREAMS_NORMAL_SIZE) != COMPONENT_SIZE ||
        streams_word(streams, MESH_STREAMS_NORMAL_GAP) != 0)
        return decline();
    const s32 count = (s32)streams_word(streams, MESH_STREAMS_COUNT);
    if (count > 0) {
        MeshSkin s = {.influences = influences, .count = (u32)count};
        if (!map_skin(cpu, &s, skin, streams))
            return decline();
        mesh_skin(&s);
        g_stats.vertices += s.count;
    }
    g_stats.skins[influences - INFLUENCES_MIN]++;
    cpu->pc = cpu->lr;
    return true;
}

/** Filter on mesh_skin_2. */
static bool hook_skin_2(CPUState* cpu) {
    return hook_skin(cpu, 2u);
}

/** Filter on mesh_skin_3. */
static bool hook_skin_3(CPUState* cpu) {
    return hook_skin(cpu, 3u);
}

/** Filter on mesh_skin_4. */
static bool hook_skin_4(CPUState* cpu) {
    return hook_skin(cpu, 4u);
}

/** Parses THAWMERE_MESH; an unknown value is reported and the native functions used. */
static bool native_requested(const char* mode) {
    if (!mode || !*mode || strcmp(mode, "1") == 0)
        return true;
    if (strcmp(mode, "0") == 0)
        return false;
    fprintf(stderr, "[mesh] THAWMERE_MESH=%s is not 0 or 1; using native\n", mode);
    return true;
}

bool mesh_hooks_init(const SymMap* map, const char* layout_path) {
    static const struct {
        const char* name;
        HookFilterFn fn;
        bool needs_layout;
    } hooks[] = {
        {"mesh_transform_point", hook_point, false}, {"mesh_matrix_multiply", hook_multiply, false},
        {"mesh_skin_2", hook_skin_2, true},          {"mesh_skin_3", hook_skin_3, true},
        {"mesh_skin_4", hook_skin_4, true},
    };
    memset(&g_stats, 0, sizeof(g_stats));
    g_enabled = native_requested(getenv("THAWMERE_MESH"));
    g_layout_error[0] = 0;
    if (!g_enabled)
        return true;
    const bool has_layout = mesh_layout_load(&g_layout, layout_path, g_layout_error, sizeof(g_layout_error));
    bool ok = true;
    for (u32 i = 0; i < sizeof(hooks) / sizeof(hooks[0]); i++) {
        if (hooks[i].needs_layout && !has_layout)
            continue;
        if (!hooks_filter(map, hooks[i].name, hooks[i].fn) && sym_map_address_of(map, hooks[i].name))
            ok = false;
    }
    return ok;
}

MeshHooksStats mesh_hooks_stats(void) {
    return g_stats;
}

void mesh_hooks_report(void) {
    if (!g_enabled) {
        printf("[mesh] the game's mesh functions ran\n");
        return;
    }
    printf("[mesh] native: %llu points, %llu matrix products, %llu/%llu/%llu skin calls with 2/3/4 influences, "
           "%llu vertices skinned, %llu calls left to the game\n",
           (unsigned long long)g_stats.points, (unsigned long long)g_stats.multiplies,
           (unsigned long long)g_stats.skins[0], (unsigned long long)g_stats.skins[1],
           (unsigned long long)g_stats.skins[2], (unsigned long long)g_stats.vertices,
           (unsigned long long)g_stats.declined);
    if (g_layout_error[0])
        printf("[mesh] the game skins its meshes: mesh layout: %s\n", g_layout_error);
}
