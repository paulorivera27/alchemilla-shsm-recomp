// SPDX-License-Identifier: GPL-3.0-or-later
#include "module_path.h"

#include <stdio.h>
#include <string.h>

bool module_needs_unoptimised(const char* gx_mode) {
    return gx_mode && strcmp(gx_mode, "shadow") == 0;
}

/** Reads the first line of path into line without its line end and trailing blanks; false when absent or too long. */
static bool read_first_line(const char* path, char* line, size_t size) {
    FILE* file = fopen(path, "r");
    if (!file)
        return false;
    bool ok = fgets(line, (int)size, file) != NULL;
    if (ok && !strchr(line, '\n') && fgetc(file) != EOF)
        ok = false;
    fclose(file);
    if (!ok)
        return false;
    size_t length = strcspn(line, "\r\n");
    while (length && (line[length - 1] == ' ' || line[length - 1] == '\t'))
        length--;
    line[length] = 0;
    return length > 0;
}

/** Reads the module path recorded in build_dir/directory/disc_id/active-module.txt into out. */
static bool read_recorded(const char* build_dir, const char* source_dir, const char* directory, const char* disc_id,
                          char* out, size_t size) {
    char path[4096];
    char line[4096];
    const int path_length = snprintf(path, sizeof(path), "%s/%s/%s/active-module.txt", build_dir, directory, disc_id);
    if (path_length < 0 || (size_t)path_length >= sizeof(path) || !read_first_line(path, line, sizeof(line)))
        return false;
    const bool absolute = line[0] == '/';
    const int length = snprintf(out, size, "%s%s%s", absolute ? "" : source_dir, absolute ? "" : "/", line);
    return length >= 0 && (size_t)length < size;
}

ModuleChoice module_default_path(const char* build_dir, const char* source_dir, const char* disc_id,
                                 bool needs_unoptimised, char* out, size_t size) {
    if (needs_unoptimised)
        return read_recorded(build_dir, source_dir, "modules", disc_id, out, size) ? MODULE_UNOPTIMISED_REQUIRED
                                                                                   : MODULE_NONE;
    if (read_recorded(build_dir, source_dir, "modules-o3", disc_id, out, size))
        return MODULE_OPTIMISED;
    return read_recorded(build_dir, source_dir, "modules", disc_id, out, size) ? MODULE_UNOPTIMISED_FALLBACK
                                                                               : MODULE_NONE;
}

int module_manifest_level(const char* module_path) {
    char path[4096];
    char line[4096];
    const char* slash = strrchr(module_path, '/');
    const int directory_length = slash ? (int)(slash - module_path) : 1;
    const int length = snprintf(path, sizeof(path), "%.*s/manifest.txt", directory_length, slash ? module_path : ".");
    if (length < 0 || (size_t)length >= sizeof(path))
        return -1;
    FILE* file = fopen(path, "r");
    if (!file)
        return -1;
    int level = -1;
    while (level < 0 && fgets(line, sizeof(line), file)) {
        if (strncmp(line, "flags=compile:", 14) != 0)
            continue;
        const char* flag = strstr(line, "-O");
        if (flag && flag[2] >= '0' && flag[2] <= '3' && (flag[3] == ' ' || flag[3] == '\n' || flag[3] == 0))
            level = flag[2] - '0';
    }
    fclose(file);
    return level;
}
