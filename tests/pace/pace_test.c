// SPDX-License-Identifier: GPL-3.0-or-later
#include "pace.h"
#include "test_util.h"

#include <stdio.h>

#define MS 1000000ull
#define START 5000000000ull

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
    check(pace.last_late_ns == PACE_LATE_NS + 1, "P8b the restart keeps how far behind the retrace was");
    check(pace_retrace(&pace, 16, late) == 16683333ull, "P9 after a restart the next retrace waits a full period");
    check(pace_retrace(&pace, 3, late + MS) == 0 && pace.base_retrace == 3, "P10 a retrace count going back restarts");

    check(pace_queue_action(true, 0, 0) == PACE_QUEUE_PUT, "Q1 paced, empty queue puts");
    check(pace_queue_action(true, PACE_QUEUE_HIGH_NS, 0) == PACE_QUEUE_PUT, "Q2 paced, at the high mark puts");
    check(pace_queue_action(true, PACE_QUEUE_HIGH_NS + 1, 0) == PACE_QUEUE_WAIT, "Q3 paced, above the high mark waits");
    check(pace_queue_action(true, PACE_QUEUE_CAP_NS * 10, 0) == PACE_QUEUE_WAIT, "Q4 paced output never drops");
    check(pace_queue_action(false, PACE_QUEUE_CAP_NS, 0) == PACE_QUEUE_PUT, "Q5 unpaced, at the cap puts");
    check(pace_queue_action(false, PACE_QUEUE_CAP_NS + 1, 0) == PACE_QUEUE_DROP, "Q6 unpaced, above the cap drops");
    check(pace_queue_action(false, PACE_QUEUE_HIGH_NS + 1, 0) == PACE_QUEUE_PUT, "Q7 unpaced never waits");

    check(pace_queue_extra_ns(0) == 0 && pace_queue_extra_ns(PACE_PERIOD_NS) == 0,
          "X1 short periods need nothing more");
    check(pace_queue_extra_ns(PACE_PERIOD_NS + 20 * MS) == 40 * MS, "X2 a longer one needs twice its excess");
    check(pace_queue_action(true, PACE_QUEUE_HIGH_NS + 40 * MS, 40 * MS) == PACE_QUEUE_PUT &&
              pace_queue_action(true, PACE_QUEUE_HIGH_NS + 40 * MS + 1, 40 * MS) == PACE_QUEUE_WAIT,
          "X3 the high mark moves with it");

    check(pace_cushion_ns(20 * MS, 20 * MS) == 0, "C1 a queue that covers a device period gets no silence");
    check(pace_cushion_ns(20 * MS - 1, 20 * MS) == PACE_CUSHION_NS - 20 * MS + 1, "C2 a shorter one is filled up");
    check(pace_cushion_ns(0, 20 * MS) == PACE_CUSHION_NS, "C3 an empty queue gets the whole cushion");
    const uint64_t periods[] = {5 * MS, 23 * MS, 46 * MS, 93 * MS, 186 * MS};
    for (unsigned i = 0; i < sizeof(periods) / sizeof(periods[0]); i++) {
        const uint64_t extra = pace_queue_extra_ns(periods[i]);
        const uint64_t filled = pace_cushion_ns(0, periods[i]);
        check(filled >= 2 * periods[i] + 50 * MS, "C4 the cushion covers two device periods and a margin");
        check(pace_cushion_ns(filled - periods[i], periods[i]) == 0, "C5 one device period later no silence is due");
        check(pace_queue_action(true, filled, extra) == PACE_QUEUE_PUT,
              "C6 a filled queue does not hold the game back");
        check(pace_playback_ratio(filled, extra) == 1.0f, "C7 and plays at normal speed");
        check(pace_playback_ratio(periods[i], extra) < 1.0f, "C8 a queue of one period plays slower");
    }

    check(pace_queue_level(64 * MS, 64 * MS) == 64 * MS, "L1 the mean stays at a constant queue");
    check(pace_queue_level(64 * MS, 32 * MS) == 63 * MS, "L2 the mean moves by a 32nd of the difference");

    check(pace_playback_ratio(PACE_SLOW_FROM_NS, 0) == 1.0f && pace_playback_ratio(PACE_FAST_FROM_NS, 0) == 1.0f,
          "R1 both ends of the normal range play at normal speed");
    check(pace_playback_ratio(PACE_SLOW_FULL_NS, 0) == PACE_SLOW_RATIO && pace_playback_ratio(0, 0) == PACE_SLOW_RATIO,
          "R2 a short queue plays at the slowest speed, no slower");
    const float half = pace_playback_ratio((PACE_SLOW_FROM_NS + PACE_SLOW_FULL_NS) / 2, 0);
    check(half > PACE_SLOW_RATIO && half < 1.0f, "R3 between them the speed falls gradually");
    const float full = pace_playback_ratio(PACE_QUEUE_HIGH_NS, 0);
    check(full > 1.0f && full <= PACE_FAST_RATIO + 1e-6f && pace_playback_ratio(PACE_QUEUE_HIGH_NS * 9, 0) == full,
          "R4 a long queue plays faster, up to its limit");

    const uint64_t before = pace_now_ns();
    pace_sleep_ns(2 * MS);
    const uint64_t after = pace_now_ns();
    check(after - before >= 2 * MS, "S1 sleeping lasts at least the time asked");
    pace_sleep_ns(0);

    return test_finish("pace test: all checks passed");
}
