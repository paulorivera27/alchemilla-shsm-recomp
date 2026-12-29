// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_DVD_H
#define ALCHEMILLA_DVD_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Indexes the extracted disc at game_dir by disc offset. Returns false when its system files cannot be read. */
bool dvd_init(const char* game_dir);

/**
 * Copies length bytes at a disc offset into dst, crossing from one file to the next where the range does; bytes
 * between files are zero. Returns false when a file cannot be read or a non-empty range holds no file data at all.
 */
bool dvd_read(u64 offset, u8* dst, u32 length);

/** Registers the native disc replacements. */
void dvd_hooks_init(const SymMap* map);

/** Stores the number of disc reads served so far in reads and their total size in bytes. */
void dvd_read_totals(u64* reads, u64* bytes);

/** Prints read statistics and any disc commands that reached the SDK's own drive queue. */
void dvd_report(const SymMap* map);

/** Closes the open file and frees the index. */
void dvd_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
