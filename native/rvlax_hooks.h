// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_RVLAX_HOOKS_H
#define THAWMERE_RVLAX_HOOKS_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Replaces the audio library's entry points by name with the native library of rvlax.h. Off unless the environment
 * variable THAWMERE_RVLAX is 1. Reads the layout descriptor at layout_path (see rvlax_layout.h). Hooks only the names
 * the descriptor lists as verified, reserves guest memory for the output buffers, and watches the library's code
 * range between the two names the descriptor gives: a call into it that is neither replaced nor listed as pure is
 * reported once per target. A function listed as pure runs as game code under a guard: the voice array is copied at
 * entry and compared at return, and a changed byte outside the voice passed as argument 0 is reported. The library
 * stays off unless every function of the table that is in the map is listed as verified, and the AI DMA callback slot
 * is in the map. THAWMERE_RVLAX_POISON (links, internal or all) makes init write invalid values into the
 * library-internal words instead of zero. Call after boot_setup and before the game runs. Returns false, with one
 * message on stderr, when it stays off for any reason found by the checks, among them output buffers that do not lie
 * in MEM1 (the cached 0x80000000 and uncached 0xC0000000 windows): the old stand-in path then applies. If the hooks
 * cannot be set up after the checks passed it prints an error and exits, since a half-hooked library is worse than
 * none.
 */
bool rvlax_hooks_init(CPUState* cpu, const SymMap* map, const char* layout_path);

/**
 * As rvlax_hooks_init with the guest memory at output_base (RVLAX_RESERVE_BYTES: the output buffers, then the aux
 * exchange blocks; 32-byte aligned) instead of a reservation; for tests.
 */
bool rvlax_hooks_init_at(CPUState* cpu, const SymMap* map, const char* layout_path, u32 output_base);

/**
 * Returns the number of calls into the watched library range that nothing replaced and the descriptor does not list as
 * pure.
 */
u64 rvlax_hooks_tripwire_count(void);

/** Returns how many calls of pure functions were dispatched and how many violated the purity guard; for tests. */
void rvlax_hooks_guard_counts(u64* calls, u64* violations);

/**
 * Returns how many calls of pure functions were not checked (guard depth exhausted, the voice array not wholly
 * mapped at entry or at return, or the return hook could not be registered); for tests.
 */
u64 rvlax_hooks_guard_skipped(void);

/** Returns the entry address of the pure function that last violated the guard, 0 if none; for tests. */
u32 rvlax_hooks_guard_last_function(void);

/** Returns true when rvlax_hooks_init turned the native library on. */
bool rvlax_active(void);

/** Prints the library's counters, the names left unhooked and the tripwire reports; does nothing when off. */
void rvlax_hooks_report(void);

#ifdef __cplusplus
}
#endif

#endif
