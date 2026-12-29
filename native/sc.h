// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_SC_H
#define ALCHEMILLA_SC_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Starts the native system configuration library for this run and replaces its functions by name; a name missing
 * from the map is reported by the hook registry and skipped. Forgets every earlier state, reads
 * /shared2/sys/SYSCONF once through the native NAND library, which must have had its root chosen first, and reads
 * ALCHEMILLA_ASPECT, ALCHEMILLA_LANGUAGE, ALCHEMILLA_SOUND and ALCHEMILLA_SCREENSAVER, which win over the file. Without
 * a usable file every other answer is its default; the run always starts.
 */
void sc_hooks_init(const SymMap* map);

/**
 * Returns true when the aspect ratio reported to the game is 16:9, false for 4:3. ALCHEMILLA_ASPECT decides when it is
 * set and not empty, else the stored setting when it is valid, else 16:9. Fixed by sc_hooks_init; true before it.
 */
bool sc_aspect_wide(void);

/**
 * Returns what the game's SCGetDisplayOffsetH returns: the stored horizontal display offset, or the default when it
 * is missing or invalid, with the same report lines. Counts as a call of that name.
 */
s8 sc_display_offset_h(void);

/**
 * Returns what the game's SCGetScreenSaverMode returns: the mode ALCHEMILLA_SCREENSAVER names, else the stored one,
 * else the default when that is missing or invalid, with the same report lines. Counts as a call of that name.
 */
u8 sc_screen_saver_mode(void);

/**
 * Prints the settings file's state, the source of each setting a variable can choose, the calls per name and the
 * answers given by default.
 */
void sc_report(void);

#ifdef __cplusplus
}
#endif

#endif
