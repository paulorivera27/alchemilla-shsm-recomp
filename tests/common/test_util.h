// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_TEST_UTIL_H
#define THAWMERE_TEST_UTIL_H

#include <stdbool.h>
#include <stdio.h>

static int g_test_failures;
static FILE* g_test_stream;

/** Sends the lines of failed checks to stream instead of stderr, for a test that redirects stderr itself. */
static inline void test_fail_stream(FILE* stream) {
    g_test_stream = stream;
}

/** Records a failed check by name. */
static inline void test_fail(const char* what) {
    fprintf(g_test_stream ? g_test_stream : stderr, "FAIL: %s\n", what);
    g_test_failures++;
}

/** Records a failed check when condition is false. */
static inline void check(bool condition, const char* what) {
    if (!condition)
        test_fail(what);
}

/** Returns the number of failed checks so far. */
static inline int test_failures(void) {
    return g_test_failures;
}

/** Reports the result and returns the process exit code: 0 and pass_line when every check held, else 1. */
static inline int test_finish(const char* pass_line) {
    if (g_test_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_test_failures);
        return 1;
    }
    puts(pass_line);
    return 0;
}

#endif
