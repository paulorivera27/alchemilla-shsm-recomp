// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_INFLATE_HOOKS_H
#define ALCHEMILLA_INFLATE_HOOKS_H

#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Number of streams that can run on host zlib-ng at once; further streams stay with the game's zlib. */
#define INFLATE_HOOKS_STREAMS 64u

/**
 * Hooks the game's zlib inflate API by name: inflateInit_, inflateInit2_, inflateReset, inflate and inflateEnd. mode is
 * ALCHEMILLA_ZLIB: NULL, empty or "native" runs each stream on host zlib-ng; "digest" does the same and folds the
 * output into a digest; "check" lets the game's zlib run, compares host zlib-ng with every inflate call and folds the
 * game's output; "game" hooks nothing. Any other value is reported and the default used. The stream calls are hooked
 * before the inits, so no stream binds unless all three are hooked. Returns false when a name is missing from the map,
 * already hooked or cannot be hooked; the game's zlib then runs. Ends every host stream and clears the counts first.
 */
bool inflate_hooks_init(const SymMap* map, const char* mode);

/** Counts kept by the hooks, for the report and for tests. The digest changes only in the digest and check modes. */
typedef struct {
    u64 inits;
    u64 resets;
    u64 ends;
    u64 calls;
    u64 bytes_in;
    u64 bytes_out;
    u64 left_to_game;
    u64 refused;
    u64 errors;
    u64 unmapped;
    u64 compared;
    u64 mismatches;
    u64 type_diffs;
    u64 broken;
    u64 not_checked;
    u64 digest;
    u64 digest_gaps;
} InflateHooksStats;

/** Returns the counts since the last inflate_hooks_init. */
InflateHooksStats inflate_hooks_stats(void);

/**
 * Prints the stream, call and byte counts, the streams left to the game's zlib, in digest and check mode the digest and
 * in check mode the differences.
 */
void inflate_hooks_report(void);

/** Returns whether a decompression is under way, which no state can hold. */
bool inflate_hooks_busy(void);

#ifdef __cplusplus
}
#endif

#endif
