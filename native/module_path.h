// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef enum ModuleChoice {
    MODULE_NONE,
    MODULE_OPTIMISED,
    MODULE_UNOPTIMISED_REQUIRED,
    MODULE_UNOPTIMISED_FALLBACK,
} ModuleChoice;

/** True when the graphics mode named by THAWMERE_GX takes the module built at level 0 (shadow and check). */
bool module_needs_unoptimised(const char* gx_mode);

/**
 * Finds the default game module for disc_id: the one recorded in build_dir/modules-o3 (level 3), or the one in
 * build_dir/modules (level 0) when needs_unoptimised is set or modules-o3 records none. A relative recorded path is
 * taken from source_dir. A record that is empty, longer than the reader's buffer or does not fit in out counts as
 * none. Writes the path to out and returns which module was chosen, or MODULE_NONE.
 */
ModuleChoice module_default_path(const char* build_dir, const char* source_dir, const char* disc_id,
                                 bool needs_unoptimised, char* out, size_t size);

/**
 * Reads the optimisation level the build wrote for module_path: the -O<n> of the "flags=compile:" line of
 * manifest.txt in the module's directory. Returns 0-3, or -1 when there is no manifest or no such flag.
 */
int module_manifest_level(const char* module_path);
