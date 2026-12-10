// SPDX-License-Identifier: GPL-3.0-or-later
#define _DEFAULT_SOURCE
#include "module_path.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_failures;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

/** Writes text to path; counts a failure when the file cannot be written. */
static void write_file(const char* path, const char* text) {
    FILE* file = fopen(path, "w");
    if (!file) {
        fprintf(stderr, "FAIL: cannot write %s\n", path);
        g_failures++;
        return;
    }
    fputs(text, file);
    fclose(file);
}

/** Writes text as build/directory/ABCD01/active-module.txt, creating the directories. */
static void record(const char* build, const char* directory, const char* text) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", build, directory);
    mkdir(path, 0700);
    snprintf(path, sizeof(path), "%s/%s/ABCD01", build, directory);
    mkdir(path, 0700);
    snprintf(path, sizeof(path), "%s/%s/ABCD01/active-module.txt", build, directory);
    write_file(path, text);
}

/** Removes build/directory/ABCD01/active-module.txt. */
static void forget(const char* build, const char* directory) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s/ABCD01/active-module.txt", build, directory);
    unlink(path);
}

int main(void) {
    const char* tmp = getenv("TMPDIR");
    char build[512];
    snprintf(build, sizeof(build), "%s/thawmere-module-path-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(build)) {
        fprintf(stderr, "FAIL: no temporary directory\n");
        return 1;
    }
    char out[4096];
    char path[2048];

    check(module_needs_unoptimised("shadow"), "N1 shadow (and the check, which is shadow by name) takes level 0");
    check(!module_needs_unoptimised(NULL), "N2 headless does not");
    check(!module_needs_unoptimised("aurora"), "N3 the window does not");
    check(!module_needs_unoptimised("shadowx"), "N4 only the exact mode name counts");

    check(module_default_path(build, "/src", "ABCD01", false, out, sizeof(out)) == MODULE_NONE,
          "M1 nothing recorded: no module");
    check(module_default_path(build, "/src", "ABCD01", true, out, sizeof(out)) == MODULE_NONE,
          "M2 nothing recorded, shadow: no module");

    record(build, "modules", "build/m0/g.so\n");
    check(module_default_path(build, "/src", "ABCD01", false, out, sizeof(out)) == MODULE_UNOPTIMISED_FALLBACK &&
              strcmp(out, "/src/build/m0/g.so") == 0,
          "M3 only level 0 recorded: it is the fallback, relative to the source tree");

    record(build, "modules-o3", "/abs/m3/g.so\n");
    check(module_default_path(build, "/src", "ABCD01", false, out, sizeof(out)) == MODULE_OPTIMISED &&
              strcmp(out, "/abs/m3/g.so") == 0,
          "M4 both recorded: level 3 by default, an absolute path kept");
    check(module_default_path(build, "/src", "ABCD01", true, out, sizeof(out)) == MODULE_UNOPTIMISED_REQUIRED &&
              strcmp(out, "/src/build/m0/g.so") == 0,
          "M5 both recorded, shadow: level 0");

    forget(build, "modules");
    check(module_default_path(build, "/src", "ABCD01", true, out, sizeof(out)) == MODULE_NONE,
          "M6 only level 3 recorded, shadow: no module, never level 3");
    check(module_default_path(build, "/src", "ABCD01", false, out, sizeof(out)) == MODULE_OPTIMISED,
          "M7 only level 3 recorded: level 3");

    record(build, "modules-o3", "\n");
    record(build, "modules", "build/m0/g.so");
    check(module_default_path(build, "/src", "ABCD01", false, out, sizeof(out)) == MODULE_UNOPTIMISED_FALLBACK &&
              strcmp(out, "/src/build/m0/g.so") == 0,
          "M8 an empty level 3 record falls back; a record without a newline is read");
    check(module_default_path(build, "/src", "XYZW01", false, out, sizeof(out)) == MODULE_NONE,
          "M9 another disc ID has no module");

    record(build, "modules-o3", "/abs/m3/g.so \t\r\n");
    check(module_default_path(build, "/src", "ABCD01", false, out, sizeof(out)) == MODULE_OPTIMISED &&
              strcmp(out, "/abs/m3/g.so") == 0,
          "M10 a CRLF line end and trailing blanks are dropped");

    char* long_record = malloc(5001);
    memset(long_record, 'a', 5000);
    long_record[5000] = 0;
    record(build, "modules-o3", long_record);
    free(long_record);
    char wide[8192];
    check(module_default_path(build, "/src", "ABCD01", false, wide, sizeof(wide)) == MODULE_UNOPTIMISED_FALLBACK,
          "M11 a record longer than the reader's buffer counts as none, never a cut path");

    char small[20];
    record(build, "modules-o3", "/abs/very/long/m3/g.so\n");
    check(module_default_path(build, "/src", "ABCD01", false, small, sizeof(small)) == MODULE_UNOPTIMISED_FALLBACK &&
              strcmp(small, "/src/build/m0/g.so") == 0,
          "M12 a level 3 path that does not fit in out counts as none");
    check(module_default_path(build, "/src", "ABCD01", false, small, 2) == MODULE_NONE,
          "M13 neither path fits: no module");

    snprintf(path, sizeof(path), "%s/modules/ABCD01/manifest.txt", build);
    write_file(path, "disc_id=ABCD01\nflags=compile:-O0 -flto=thin -fno-fast-math link:-flto=thin\n");
    snprintf(path, sizeof(path), "%s/modules/ABCD01/g.so", build);
    check(module_manifest_level(path) == 0, "L1 a level 0 manifest");
    snprintf(path, sizeof(path), "%s/modules-o3/ABCD01/manifest.txt", build);
    write_file(path, "flags=compile:-O3\nbackend=c\n");
    snprintf(path, sizeof(path), "%s/modules-o3/ABCD01/g.so", build);
    check(module_manifest_level(path) == 3, "L2 a level 3 manifest, flag at the line end");
    write_file(path, "");
    snprintf(path, sizeof(path), "%s/modules-o3/ABCD01/manifest.txt", build);
    write_file(path, "compiler=x -O3\nflags=compile:-Os link:-O2\n");
    snprintf(path, sizeof(path), "%s/modules-o3/ABCD01/g.so", build);
    check(module_manifest_level(path) == -1, "L3 no -O0..-O3 compile flag: unknown (other lines and -Os ignored)");
    snprintf(path, sizeof(path), "%s/nowhere/g.so", build);
    check(module_manifest_level(path) == -1, "L4 no manifest: unknown");
    check(module_manifest_level("g-not-here.so") == -1, "L5 a bare file name looks in the current directory");

    const char* files[] = {"modules/ABCD01/manifest.txt", "modules-o3/ABCD01/manifest.txt", "modules-o3/ABCD01/g.so"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", build, files[i]);
        unlink(path);
    }
    forget(build, "modules");
    forget(build, "modules-o3");
    const char* dirs[] = {"modules/ABCD01", "modules-o3/ABCD01", "modules", "modules-o3"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", build, dirs[i]);
        rmdir(path);
    }
    if (rmdir(build) != 0)
        check(false, "C1 the temporary directory is left empty");

    if (g_failures) {
        fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    printf("module path: all checks passed\n");
    return 0;
}
