// SPDX-License-Identifier: GPL-3.0-or-later
#include "skip_intro.h"

#include "test_util.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define RAM_SIZE 0x01800000u

static CPUState g_cpu;
static char g_error[128];

/** Applies a list with this text to memory that holds 1 at 0x100 and 2 at 0x104. */
static bool apply(const char* text) {
    char path[] = "/tmp/thawmere-skip-intro-XXXXXX";
    const int file = mkstemp(path);
    const size_t size = strlen(text);
    check(file >= 0 && write(file, text, size) == (ssize_t)size, "S0 the list is written");
    close(file);
    write_be32(g_cpu.ram + 0x100u, 1u);
    write_be32(g_cpu.ram + 0x104u, 2u);
    g_error[0] = '\0';
    const bool applied = skip_intro_apply(&g_cpu, path, g_error, sizeof(g_error));
    unlink(path);
    return applied;
}

/** Returns whether the two words are these. */
static bool words_are(u32 first, u32 second) {
    return read_be32(g_cpu.ram + 0x100u) == first && read_be32(g_cpu.ram + 0x104u) == second;
}

/** Returns whether the list is refused with this reason and leaves the words alone. */
static bool refused(const char* text, const char* reason) {
    return !apply(text) && words_are(1u, 2u) && strcmp(g_error, reason) == 0;
}

int main(void) {
    g_cpu.ram = calloc(1, RAM_SIZE);
    check(g_cpu.ram != NULL, "S0 there is memory");
    if (!g_cpu.ram)
        return 1;
    check(apply("# a list\n\n80000100 1 a\n80000104 00000002 0000000b # the second\n") && words_are(10u, 11u),
          "S1 every word is changed");
    check(refused("80000100 1 a\n80000104 3 b\n", "line 2 does not fit this game"), "S2 all or nothing");
    check(refused("80000100 1\n", "line 1 does not parse"), "S3 a value is missing");
    check(refused("80000100 1 a b\n", "line 1 does not parse"), "S4 one value too many");
    check(refused("80000102 0 a\n", "line 1 gives no valid address"), "S5 an address between two words");
    check(refused("81800000 0 a\n", "line 1 gives no valid address"), "S6 an address past the memory");
    check(refused("7ffffffc 0 a\n", "line 1 gives no valid address"), "S7 an address before the memory");
    check(refused("# nothing\n", "it lists nothing"), "S8 an empty list");
    char text[400];
    memset(text, ' ', sizeof(text));
    memcpy(text, "80000100 1 a #", 14);
    memcpy(text + sizeof(text) - 2, "\n", 2);
    check(refused(text, "line 1 is too long"), "S10 a line that does not fit");
    check(!skip_intro_apply(&g_cpu, "/nonexistent/list", g_error, sizeof(g_error)) &&
              strcmp(g_error, "it cannot be opened") == 0,
          "S9 no list");
    free(g_cpu.ram);
    return test_finish("skip intro test: all checks passed");
}
