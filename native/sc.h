// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_SC_H
#define THAWMERE_SC_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Starts the native system configuration library for this run and replaces its functions by name; a name missing
 * from the map is reported by the hook registry and skipped. Forgets every earlier state, chooses the aspect ratio
 * and reads /shared2/sys/SYSCONF once through the native NAND library, which must have had its root chosen first. A
 * missing, unreadable or invalid file leaves every answer at its default; the run always starts.
 */
void sc_hooks_init(const SymMap* map);

/**
 * Returns true when the aspect ratio reported to the game is 16:9, false for 4:3. THAWMERE_ASPECT decides when it is
 * set and not empty, else the stored setting when it is valid, else 16:9. Fixed by sc_hooks_init; true before it.
 */
bool sc_aspect_wide(void);

/** Prints the settings file's state, the aspect source, the calls per name and the answers given by default. */
void sc_report(void);

#ifdef __cplusplus
}
#endif

#endif
