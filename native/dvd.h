// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_DVD_H
#define THAWMERE_DVD_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Indexes the extracted disc at game_dir by disc offset. Returns false when its system files cannot be read. */
bool dvd_init(const char* game_dir);

/** Registers the native disc replacements. */
void dvd_hooks_init(const SymMap* map);

/** Prints read statistics and any disc commands that reached the SDK's own drive queue. */
void dvd_report(const SymMap* map);

/** Closes the open file and frees the index. */
void dvd_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
