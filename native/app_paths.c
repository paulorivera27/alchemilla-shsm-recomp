// SPDX-License-Identifier: GPL-3.0-or-later
#define _DEFAULT_SOURCE
#include "app_paths.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FOLDER_SIZE sizeof(((AppPaths*)0)->data)

/** Writes the formatted path to out; false when it does not fit. */
__attribute__((format(printf, 2, 3))) static bool put(char* out, const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    const int length = vsnprintf(out, FOLDER_SIZE, format, arguments);
    va_end(arguments);
    return length >= 0 && (size_t)length < FOLDER_SIZE;
}

/** Writes the user's folder for the game's files to out; false when there is none. */
static bool put_user_data(char* out) {
    const char* data = getenv("XDG_DATA_HOME");
    if (data && data[0] == '/')
        return put(out, "%s/Alchemilla/game", data);
    const char* home = getenv("HOME");
    return home && home[0] == '/' && put(out, "%s/.local/share/Alchemilla/game", home);
}

bool app_paths_find(AppPaths* paths, const char* program, const char* source_dir, const char* build_dir) {
    char marker[FOLDER_SIZE];
    memset(paths, 0, sizeof(*paths));
    if (!put(paths->programs, "%s", program))
        return false;
    char* slash = strrchr(paths->programs, '/');
    if (!slash)
        return false;
    *slash = 0;
    slash = strrchr(paths->programs, '/');
    if (slash && put(paths->resources, "%.*s/share/alchemilla", (int)(slash - paths->programs), paths->programs) &&
        put(marker, "%s/packaged", paths->resources) && access(marker, F_OK) == 0) {
        paths->packaged = true;
        return put_user_data(paths->data) && put(paths->build, "%s/build", paths->data);
    }
    return put(paths->resources, "%s", source_dir) && put(paths->data, "%s/private", source_dir) &&
           put(paths->build, "%s", build_dir);
}

static AppPaths g_paths;

/** Fills g_paths, or ends the program. */
static void find_own(void) {
    char program[FOLDER_SIZE];
    const ssize_t length = readlink("/proc/self/exe", program, sizeof(program) - 1);
    if (length > 0)
        program[length] = 0;
    if (length <= 0 || !app_paths_find(&g_paths, program, ALCHEMILLA_SOURCE_DIR, ALCHEMILLA_BUILD_DIR)) {
        fprintf(stderr, "error: the program's folders cannot be found (is HOME set?)\n");
        exit(1);
    }
}

const AppPaths* app_paths(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, find_own);
    return &g_paths;
}
