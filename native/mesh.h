// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_MESH_H
#define ALCHEMILLA_MESH_H

#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Bytes of a guest matrix: four rows of three big-endian floats and one word; the word of row 0 holds flags. */
#define MESH_MATRIX_SIZE 64u
/** Bytes of a guest vector of three big-endian floats. */
#define MESH_VECTOR_SIZE 12u

/** Host pointers of one skin call. The caller has checked every range; an output is separate or equal to its input. */
typedef struct {
    u8* out_positions;
    u8* out_normals;
    const u8* in_positions;
    const u8* in_normals;
    const u8* palette;
    const u8* weights;
    const u8* indices;
    u32 influences;
    u32 count;
} MeshSkin;

/** Writes the vector at in, as a point by the matrix at m, to out. The arguments may overlap. */
void mesh_point(u8* out, const u8* in, const u8* m);

/**
 * Writes the matrix that applies a, then b, to out, with the AND of both flags words. The unused words of out are left
 * alone. The arguments may overlap.
 */
void mesh_multiply(u8* out, const u8* a, const u8* b);

/** Skins count vertices with 2, 3 or 4 influences each. */
void mesh_skin(const MeshSkin* s);

/** mesh_point without SIMD instructions written by hand. */
void mesh_point_portable(u8* out, const u8* in, const u8* m);

/** mesh_multiply without SIMD instructions written by hand. */
void mesh_multiply_portable(u8* out, const u8* a, const u8* b);

/** mesh_skin without SIMD instructions written by hand. */
void mesh_skin_portable(const MeshSkin* s);

/** Returns true when the build has the AVX2 path, false when the portable one serves every call. */
bool mesh_has_simd(void);

/** Counts kept by the hooks, for the report and for tests. */
typedef struct {
    u64 points;
    u64 multiplies;
    u64 skins[3];
    u64 vertices;
    u64 declined;
} MeshHooksStats;

/**
 * Hooks the mesh functions by name unless ALCHEMILLA_MESH is 0; a value other than 0, 1 and empty is reported. The skin
 * functions need the layout file at layout_path (see mesh_layout.h), whose register values must stand for the formats
 * mesh_skin reads: weights in 1/128 and float vectors. Without a valid one they stay with the game and the report says
 * why. A name absent from the map leaves that function to the game. Clears the counts first. Returns false when a name
 * in the map could not be hooked.
 */
bool mesh_hooks_init(const SymMap* map, const char* layout_path);

/** Returns the counts since the last mesh_hooks_init. */
MeshHooksStats mesh_hooks_stats(void);

/** Prints the handled calls of each function, the vertices skinned and the calls left to the game. */
void mesh_hooks_report(void);

#ifdef __cplusplus
}
#endif

#endif
