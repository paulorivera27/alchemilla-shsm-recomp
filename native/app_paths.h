// SPDX-License-Identifier: GPL-3.0-or-later
/** @file The folders the programs work in: those of the source tree they were built in, or those of a package. */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The folders of a run. A program is packaged when ../share/alchemilla/packaged exists beside its own folder; resources
 * is then that share folder, and data and build are in the user's data folder.
 */
typedef struct AppPaths {
    bool packaged;
    /** The folder of the program itself. */
    char programs[2048];
    /** Holds maps/, launcher/ui/ and scripts/. */
    char resources[2048];
    /** Holds extracted/ with the game's files, and disc images the launcher offers. */
    char data[2048];
    /** Holds modules-o3/ and modules/ with the game modules. */
    char build[2048];
} AppPaths;

/**
 * Fills paths for the program file program. source_dir and build_dir are the folders the program was built with.
 * Returns false when a folder does not fit, or when a packaged program finds no folder for the user's data.
 */
bool app_paths_find(AppPaths* paths, const char* program, const char* source_dir, const char* build_dir);

/** app_paths_find() for the running program; ends the program with a message when there are no such folders. */
const AppPaths* app_paths(void);

#ifdef __cplusplus
}
#endif
