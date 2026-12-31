// SPDX-License-Identifier: GPL-3.0-or-later
#define _DEFAULT_SOURCE
#include "app_paths.h"
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_root[256];

/** Returns the path of name below the test's folder. */
static const char* at(const char* name) {
    static char path[2][512];
    static int next;
    next = !next;
    snprintf(path[next], sizeof(path[next]), "%s/%s", g_root, name);
    return path[next];
}

int main(void) {
    snprintf(g_root, sizeof(g_root), "/tmp/alchemilla-app-paths-XXXXXX");
    if (!mkdtemp(g_root))
        return 1;
    const char* folders[] = {"bin", "share", "share/alchemilla"};
    for (size_t i = 0; i < 3; i++)
        mkdir(at(folders[i]), 0700);
    AppPaths paths;
    setenv("XDG_DATA_HOME", "/data", 1);
    check(app_paths_find(&paths, at("bin/program"), "/source", "/build") && !paths.packaged, "a source tree");
    check(strcmp(paths.resources, "/source") == 0 && strcmp(paths.data, "/source/private") == 0 &&
              strcmp(paths.build, "/build") == 0,
          "with its own folders");
    FILE* marker = fopen(at("share/alchemilla/packaged"), "w");
    if (marker)
        fclose(marker);
    check(app_paths_find(&paths, at("bin/program"), "/source", "/build") && paths.packaged, "a package");
    check(strcmp(paths.resources, at("share/alchemilla")) == 0 && strcmp(paths.programs, at("bin")) == 0, "beside it");
    check(strcmp(paths.data, "/data/Alchemilla/game") == 0 && strcmp(paths.build, "/data/Alchemilla/game/build") == 0,
          "the user's folder");
    unsetenv("XDG_DATA_HOME");
    setenv("HOME", "/home/player", 1);
    check(app_paths_find(&paths, at("bin/program"), "", "") &&
              strcmp(paths.data, "/home/player/.local/share/Alchemilla/game") == 0,
          "below the home folder");
    setenv("HOME", "relative", 1);
    check(!app_paths_find(&paths, at("bin/program"), "", ""), "no folder for the user");
    unlink(at("share/alchemilla/packaged"));
    for (size_t i = 3; i > 0; i--)
        rmdir(at(folders[i - 1]));
    rmdir(g_root);
    return test_finish("app paths: all checks passed");
}
