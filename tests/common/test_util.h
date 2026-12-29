// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_TEST_UTIL_H
#define ALCHEMILLA_TEST_UTIL_H

#include <stdbool.h>
#include <stdio.h>

static int g_test_failures;
static FILE* g_test_stream;

/** Sends the lines of failed checks to stream instead of stderr, for a test that redirects stderr itself. */
static inline void test_fail_stream(FILE* stream) {
    g_test_stream = stream;
}

/** Records a failed check with its place in the source. */
static inline void test_fail_at(const char* file, int line, const char* what) {
    fprintf(g_test_stream ? g_test_stream : stderr, "FAIL: %s:%d: %s\n", file, line, what);
    g_test_failures++;
}

/** Records a failed check when condition is false. */
static inline void check_at(const char* file, int line, bool condition, const char* what) {
    if (!condition)
        test_fail_at(file, line, what);
}

/** test_fail_at and check_at for the line they are written on. */
#define test_fail(...) test_fail_at(__FILE__, __LINE__, __VA_ARGS__)
#define check(...) check_at(__FILE__, __LINE__, __VA_ARGS__)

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
