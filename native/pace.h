// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_PACE_H
#define ALCHEMILLA_PACE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PACE_LATE_NS 250000000ull
#define PACE_QUEUE_HIGH_NS 200000000ull
#define PACE_QUEUE_CAP_NS 500000000ull
#define PACE_PERIOD_NS 25000000ull
#define PACE_CUSHION_NS 100000000ull
#define PACE_SLOW_FROM_NS 80000000ull
#define PACE_SLOW_FULL_NS 40000000ull
#define PACE_SLOW_RATIO 0.92f
#define PACE_FAST_FROM_NS 150000000ull
#define PACE_FAST_RATIO 1.03f

/** Keeps retraces in step with a wall clock; all times in nanoseconds of a monotonic clock. */
typedef struct Pace {
    bool started;
    uint64_t base_retrace;
    uint64_t base_ns;
    uint64_t waits;
    uint64_t rebases;
    uint64_t last_late_ns;
} Pace;

/** What live output does with a block of samples, given how much is already queued. */
typedef enum PaceQueueAction {
    PACE_QUEUE_PUT,
    PACE_QUEUE_WAIT,
    PACE_QUEUE_DROP,
} PaceQueueAction;

/** Prepares a pace that starts at its first retrace. */
void pace_init(Pace* pace);

/** Returns the time that retraces periods of the 60000/1001 Hz retrace grid span. */
uint64_t pace_retrace_offset_ns(uint64_t retraces);

/**
 * Returns how long to wait so that retrace is shown no earlier than its place on the wall clock now_ns. The first
 * call fixes the start. A retrace more than PACE_LATE_NS behind its place moves the start to it (counted as a
 * rebase, with how far behind it was kept in last_late_ns), so the run never hurries to catch up after a stall.
 */
uint64_t pace_retrace(Pace* pace, uint64_t retrace, uint64_t now_ns);

/**
 * Returns what a device that takes period_ns of sound at once needs on top of the queue marks below: twice its time
 * past PACE_PERIOD_NS, or 0 for a shorter period. The marks are PACE_QUEUE_HIGH_NS, PACE_CUSHION_NS,
 * PACE_SLOW_FROM_NS, PACE_SLOW_FULL_NS and PACE_FAST_FROM_NS.
 */
uint64_t pace_queue_extra_ns(uint64_t period_ns);

/**
 * Decides on a block of samples when queued_ns of output is already queued: paced output waits above
 * PACE_QUEUE_HIGH_NS plus extra_ns, unpaced output drops the block above PACE_QUEUE_CAP_NS, anything else is put.
 */
PaceQueueAction pace_queue_action(bool paced, uint64_t queued_ns, uint64_t extra_ns);

/**
 * Returns the silence to queue before the next block of paced output: enough to bring the queue to PACE_CUSHION_NS
 * plus the period's extra when queued_ns does not cover period_ns, else 0.
 */
uint64_t pace_cushion_ns(uint64_t queued_ns, uint64_t period_ns);

/** Returns level_ns, a running mean of the queued time, moved towards queued_ns by one block. */
uint64_t pace_queue_level(uint64_t level_ns, uint64_t queued_ns);

/**
 * Returns the playback speed for paced output whose mean queue is level_ns, all marks raised by extra_ns: 1 from
 * PACE_SLOW_FROM_NS to PACE_FAST_FROM_NS, falling to PACE_SLOW_RATIO at PACE_SLOW_FULL_NS and rising to
 * PACE_FAST_RATIO at PACE_QUEUE_HIGH_NS.
 */
float pace_playback_ratio(uint64_t level_ns, uint64_t extra_ns);

/** Reads the monotonic clock. */
uint64_t pace_now_ns(void);

/** Sleeps for ns nanoseconds; returns at once for 0. */
void pace_sleep_ns(uint64_t ns);

/** Returns the nanoseconds pace_sleep_ns has spent sleeping so far, measured on the monotonic clock. */
uint64_t pace_slept_ns(void);

#ifdef __cplusplus
}
#endif

#endif
