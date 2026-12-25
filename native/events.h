// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_EVENTS_H
#define THAWMERE_EVENTS_H

#include "core/cpu.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EVENT_ARG_MAX 4u
#define EVENTS_RESCHEDULE_RETURN 0xFFFFFFE0u
#define EVENTS_GUEST_RETURN 0xFFFFFFF0u
#define EVENTS_OWNER_AI 1u
#define EVENTS_OWNER_WPAD(channel) (2u + (channel))

/** Runs guest function fn with args until it returns; returns false if it did not return in time. */
typedef bool (*GuestCallFn)(CPUState* cpu, u32 fn, const u32* args, u32 argc);

/** Reserves the OS context that queued callbacks run under. Call once guest memory is set up. */
bool events_init(CPUState* cpu);

/**
 * Sets the OS functions used to reschedule after callbacks, as the OS interrupt dispatcher does:
 * __OSReschedule and OSLoadContext. Without them, woken threads run at the next reschedule point.
 */
void events_set_scheduler(u32 reschedule, u32 load_context);

/** Resumes the interrupted thread once the reschedule after callbacks returns. Returns false otherwise. */
bool events_resume(CPUState* cpu);

/** Sets the function used to run queued guest callbacks. */
void events_set_runner(GuestCallFn runner);

/** Queues a guest callback to run at the next point where external interrupts are enabled. */
void events_post(u32 fn, const u32* args, u32 argc);

/** Removes every queued callback with function fn, in order of the rest, and returns how many were removed. */
u32 events_cancel(u32 fn);

/** As events_post, for a callback a timer raised; events_timer_delivered counts these separately. */
void events_post_timer(u32 fn, const u32* args, u32 argc);

/**
 * As events_post_timer, marking the callback with owner (not 0) so that events_cancel_owned can remove it without
 * touching callbacks of the same function that others queued. Returns false when nothing was queued (fn 0 or the queue
 * full).
 */
bool events_post_owned(u32 fn, const u32* args, u32 argc, u32 owner);

/** Removes every queued callback marked with owner, in order of the rest, and returns how many were removed. */
u32 events_cancel_owned(u32 owner);

/**
 * Runs guest function fn with args until it returns, keeping the current stack pointer and restoring
 * every register afterwards. Usable from callbacks and from hook handlers.
 */
bool events_call(CPUState* cpu, u32 fn, const u32* args, u32 argc);

/** As events_call, also storing the function's integer return value in value. */
bool events_call_value(CPUState* cpu, u32 fn, const u32* args, u32 argc, u32* value);

/**
 * Runs every queued callback with the interrupted state saved and restored around each one, stopping at the
 * first that does not return; the rest stay queued. The OS current context points at a separate interrupt
 * context meanwhile, so a thread woken by a callback is only made ready, as in the OS interrupt dispatcher.
 */
void events_deliver(CPUState* cpu);

/** Returns true when callbacks are queued. */
bool events_pending(void);

/** Returns the number of callbacks run so far. */
u64 events_delivered(void);

/** Returns the number of callbacks run so far that a timer raised. */
u64 events_timer_delivered(void);

/** Saves or loads the queued callbacks, the counts and the guest contexts the delivery uses. */
void events_state(StateIo* io);

/** Returns whether a callback is running, which no state can hold. */
bool events_busy(void);

#ifdef __cplusplus
}
#endif

#endif
