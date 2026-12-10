// SPDX-License-Identifier: GPL-3.0-or-later
#include "pace.h"

#include <stdio.h>

#define MS 1000000ull
#define START 5000000000ull

static int g_failures;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

int main(void) {
    check(pace_retrace_offset_ns(0) == 0, "T1 no retraces span nothing");
    check(pace_retrace_offset_ns(1) == 16683333ull, "T2 one retrace spans 1001/60000 s");
    check(pace_retrace_offset_ns(60000) == 1001000000000ull, "T3 60000 retraces span 1001 s");
    check(pace_retrace_offset_ns(60001) == 1001016683333ull, "T4 the grid carries past a whole cycle");
    check(pace_retrace_offset_ns(100000000ull) == 1668333333333333ull, "T5 no overflow at 1e8 retraces");

    Pace pace;
    pace_init(&pace);
    check(pace_retrace(&pace, 10, START) == 0, "P1 the first retrace fixes the start and does not wait");
    check(pace_retrace(&pace, 11, START + 5 * MS) == 16683333ull - 5 * MS, "P2 an early retrace waits for its place");
    check(pace.waits == 1, "P3 the wait is counted");
    check(pace_retrace(&pace, 12, START + 40 * MS) == 0, "P4 a late retrace does not wait");
    check(pace.rebases == 0, "P5 a little late is not a restart");
    check(pace_retrace(&pace, 13, START + 60 * MS) == 0, "P6 still within the late bound, no wait");
    const uint64_t place_14 = START + pace_retrace_offset_ns(4);
    check(pace_retrace(&pace, 14, place_14 + PACE_LATE_NS) == 0 && pace.rebases == 0,
          "P7 exactly the late bound behind is not a restart");
    const uint64_t late = START + pace_retrace_offset_ns(5) + PACE_LATE_NS + 1;
    check(pace_retrace(&pace, 15, late) == 0 && pace.rebases == 1, "P8 past the late bound restarts");
    check(pace_retrace(&pace, 16, late) == 16683333ull, "P9 after a restart the next retrace waits a full period");
    check(pace_retrace(&pace, 3, late + MS) == 0 && pace.base_retrace == 3, "P10 a retrace count going back restarts");

    check(pace_queue_action(true, 0) == PACE_QUEUE_PUT, "Q1 paced, empty queue puts");
    check(pace_queue_action(true, PACE_QUEUE_HIGH_NS) == PACE_QUEUE_PUT, "Q2 paced, at the high mark puts");
    check(pace_queue_action(true, PACE_QUEUE_HIGH_NS + 1) == PACE_QUEUE_WAIT, "Q3 paced, above the high mark waits");
    check(pace_queue_action(true, PACE_QUEUE_CAP_NS * 10) == PACE_QUEUE_WAIT, "Q4 paced output never drops");
    check(pace_queue_action(false, PACE_QUEUE_CAP_NS) == PACE_QUEUE_PUT, "Q5 unpaced, at the cap puts");
    check(pace_queue_action(false, PACE_QUEUE_CAP_NS + 1) == PACE_QUEUE_DROP, "Q6 unpaced, above the cap drops");
    check(pace_queue_action(false, PACE_QUEUE_HIGH_NS + 1) == PACE_QUEUE_PUT, "Q7 unpaced never waits");

    const uint64_t before = pace_now_ns();
    pace_sleep_ns(2 * MS);
    const uint64_t after = pace_now_ns();
    check(after - before >= 2 * MS, "S1 sleeping lasts at least the time asked");
    pace_sleep_ns(0);

    if (g_failures) {
        fprintf(stderr, "pace test: %d failed\n", g_failures);
        return 1;
    }
    puts("pace test: all checks passed");
    return 0;
}
