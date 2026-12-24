// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "pace.h"

#include <errno.h>
#include <time.h>

#define RETRACE_HZ_NUM 60000ull
#define RETRACE_NS_PER_NUM 1001000000000ull
#define LEVEL_BLOCKS 32

void pace_init(Pace* pace) {
    *pace = (Pace){0};
}

uint64_t pace_retrace_offset_ns(uint64_t retraces) {
    return (retraces / RETRACE_HZ_NUM) * RETRACE_NS_PER_NUM +
           (retraces % RETRACE_HZ_NUM) * RETRACE_NS_PER_NUM / RETRACE_HZ_NUM;
}

uint64_t pace_retrace(Pace* pace, uint64_t retrace, uint64_t now_ns) {
    if (!pace->started || retrace < pace->base_retrace) {
        pace->started = true;
        pace->base_retrace = retrace;
        pace->base_ns = now_ns;
        return 0;
    }
    const uint64_t target = pace->base_ns + pace_retrace_offset_ns(retrace - pace->base_retrace);
    if (now_ns > target && now_ns - target > PACE_LATE_NS) {
        pace->last_late_ns = now_ns - target;
        pace->base_retrace = retrace;
        pace->base_ns = now_ns;
        pace->rebases++;
        return 0;
    }
    if (now_ns >= target)
        return 0;
    pace->waits++;
    return target - now_ns;
}

uint64_t pace_queue_extra_ns(uint64_t period_ns) {
    return period_ns > PACE_PERIOD_NS ? 2 * (period_ns - PACE_PERIOD_NS) : 0;
}

PaceQueueAction pace_queue_action(bool paced, uint64_t queued_ns, uint64_t extra_ns) {
    if (paced)
        return queued_ns > PACE_QUEUE_HIGH_NS + extra_ns ? PACE_QUEUE_WAIT : PACE_QUEUE_PUT;
    return queued_ns > PACE_QUEUE_CAP_NS ? PACE_QUEUE_DROP : PACE_QUEUE_PUT;
}

uint64_t pace_cushion_ns(uint64_t queued_ns, uint64_t period_ns) {
    if (queued_ns >= period_ns)
        return 0;
    return PACE_CUSHION_NS + pace_queue_extra_ns(period_ns) - queued_ns;
}

uint64_t pace_queue_level(uint64_t level_ns, uint64_t queued_ns) {
    return (level_ns * (LEVEL_BLOCKS - 1) + queued_ns) / LEVEL_BLOCKS;
}

/** Returns where value lies between from (0) and to (1), limited to that range. */
static float share(uint64_t value, uint64_t from, uint64_t to) {
    if (value <= from)
        return 0.0f;
    return value >= to ? 1.0f : (float)(value - from) / (float)(to - from);
}

float pace_playback_ratio(uint64_t level_ns, uint64_t extra_ns) {
    const uint64_t level = level_ns > extra_ns ? level_ns - extra_ns : 0;
    if (level < PACE_SLOW_FROM_NS)
        return PACE_SLOW_RATIO + (1.0f - PACE_SLOW_RATIO) * share(level, PACE_SLOW_FULL_NS, PACE_SLOW_FROM_NS);
    return 1.0f + (PACE_FAST_RATIO - 1.0f) * share(level, PACE_FAST_FROM_NS, PACE_QUEUE_HIGH_NS);
}

uint64_t pace_now_ns(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}

static uint64_t g_slept_ns;

void pace_sleep_ns(uint64_t ns) {
    if (!ns)
        return;
    const uint64_t start = pace_now_ns();
    struct timespec left = {(time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull)};
    while (nanosleep(&left, &left) != 0 && errno == EINTR) {}
    g_slept_ns += pace_now_ns() - start;
}

uint64_t pace_slept_ns(void) {
    return g_slept_ns;
}
