// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_HOOKS_H
#define ALCHEMILLA_HOOKS_H

#include "core/cpu.h"
#include "sym_map.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HOOKS_RETURN_TRAP 0xFFFFFFD0u

typedef void (*HookFn)(CPUState* cpu);
typedef bool (*HookFilterFn)(CPUState* cpu);

/** Registers the native handlers for this run, resolving names through the map. */
void hooks_init(const SymMap* map);

/** Replaces the named function with fn. Returns false when the name is not in the map. */
bool hooks_register(const SymMap* map, const char* name, HookFn fn);

/** Runs fn on entry to the named function, then runs the function itself. */
bool hooks_observe(const SymMap* map, const char* name, HookFn fn);

/** Runs fn on entry to the named function; the function itself runs only when fn returns false. */
bool hooks_filter(const SymMap* map, const char* name, HookFilterFn fn);

/** hooks_filter for a function known by address rather than by a map name. */
bool hooks_filter_at(u32 address, const char* name, HookFilterFn fn);

/**
 * Observes every address in a comma-separated hex list, printing arguments and the call stack on
 * entry. Call after every replacement is registered; an address that already has one is skipped.
 */
void hooks_add_watches(const char* list);

/**
 * Makes every address in a comma-separated hex list return 0 at once instead of running. Call after every
 * replacement is registered; an address that already has one is skipped.
 */
void hooks_add_skips(const char* list);

/** Called for a dispatched address inside a watched range that has no handler; boundary is true for a resumption. */
typedef void (*HookRangeFn)(CPUState* cpu, u32 address, bool boundary);

/**
 * Calls fn for every dispatched address in [lo, hi) that no handler is registered at. Replaces the previous watch;
 * a null fn or an empty range clears it.
 */
void hooks_set_range_watch(u32 lo, u32 hi, HookRangeFn fn);

/** Returns true when a handler (replacement, observer or filter) is registered at address. */
bool hooks_has_handler(u32 address);

/** Returns true when address has a replacement, so the original does not run (an observer or filter is not one). */
bool hooks_replaced(u32 address);

/**
 * Native work run when a hooked function returns. It can run inside the module, whose call site then resumes at once,
 * so one that gives the run loop work (a due timer) must end the cycle budget; posting an event does that by itself.
 */
typedef void (*HookReturnFn)(CPUState* cpu, void* context);

/**
 * From a filter handler that lets the original run, or from a replacement that continues at another function by
 * setting the program counter itself (a tail call): runs fn when that call returns, by pointing the return address at
 * a trap. Returns false when too many returns are pending or when the return address already is the trap.
 */
bool hooks_after(CPUState* cpu, HookReturnFn fn, void* context);

/** Runs the module's code at address, as its dispatch entry does. Returns 0 when the module has no code there. */
typedef int (*HookModuleFn)(CPUState* cpu, u32 address);

/**
 * Sets how the hooks run the module, so that a function whose return is trapped at a call site runs from there and the
 * trap is taken before the call site resumes, as after an untrapped call. Without it (NULL, the default) the module is
 * left at every trap, which gives the run loop an extra stop. The stops still differ from an untrapped call's in three
 * cases: the cycle budget is used up at the call (the module is left at the trap), the function is in the call site's
 * own chunk and ran past the module's loop budget (an untrapped return would leave the module), and the module is at
 * its call depth limit (an untrapped call would leave it).
 */
void hooks_set_module(HookModuleFn fn);

/** Handles a return into the trap: runs the pending function and resumes at the real return address. */
bool hooks_return(CPUState* cpu);

/** Returns true while a return registered with context is pending. */
bool hooks_return_pending(const void* context);

/** Returns the number of pending returns, to pass to hooks_drop_returns later. */
u32 hooks_returns_mark(void);

/** Forgets the returns registered after mark, for a guest call abandoned before it returned. */
void hooks_drop_returns(u32 mark);

/** Marks the next dispatched address as a dispatch boundary rather than a call site. */
void hooks_mark_boundary(void);

/**
 * Tells the hooks that the module has returned to the runner. When it stopped at a call its call site let through but
 * before making it, the dispatch of that call at the next boundary does not run the handler again.
 */
void hooks_module_left(const CPUState* cpu);

/** Runs the handler for address if one is registered, returning true when handled. */
bool hooks_dispatch(CPUState* cpu, u32 address);

/** Returns the number of calls a replacement has handled so far. */
u64 hooks_handled(void);

/** Enables recording of every dispatched call target for the end-of-run summary. */
void hooks_enable_log(bool enable);

/** Keeps the last size dispatched call targets and their return addresses; 0 disables. */
void hooks_enable_tail(u32 size);

/** Prints the kept call targets, oldest first. */
void hooks_report_tail(const SymMap* map);

/** Prints the recorded call targets, marking which were handled. */
void hooks_report(const SymMap* map);

/** Reads integer argument n (0-based) from the ABI argument registers. */
u32 hook_arg(CPUState* cpu, u32 n);

/** Sets the integer return value and returns to the caller. */
void hook_return(CPUState* cpu, u32 value);

/**
 * Returns host memory for size bytes at a guest address (MEM1 or MEM2, cached or uncached), or NULL unless the
 * whole range lies in one region. Unlike get_ram_ptr, a size larger than the region is refused instead of wrapping
 * the bound check. A size of 0 needs only the address to be mapped.
 */
u8* guest_range(CPUState* cpu, u32 addr, u32 size);

/** Saves or loads the calls let through whose dispatch is still to come. */
void hooks_state(StateIo* io);

/** Returns whether a watched return is pending, which no state can hold. */
bool hooks_busy(void);

#ifdef __cplusplus
}
#endif

#endif
