// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_RVLAX_HOOKS_H
#define ALCHEMILLA_RVLAX_HOOKS_H

#include "core/cpu.h"
#include "state_io.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Replaces the audio library's entry points by name with the native library of rvlax.h. Reads the layout descriptor at
 * layout_path (see rvlax_layout.h). Hooks only the names the descriptor lists as verified, reserves guest memory for
 * the output buffers, and watches the library's code range between the two names the descriptor gives: a call into it
 * that is neither replaced nor listed as pure is reported once per target. A function listed as pure runs as game code
 * under a guard: the voice array is copied at entry and compared at return, and a changed byte outside the voice passed
 * as argument 0 is reported. The library does not start unless every function of the table that is in the map is listed
 * as verified, and the four AI DMA functions it calls are in the map. ALCHEMILLA_RVLAX_POISON (links, internal or all)
 * makes init write invalid values into the library-internal words instead of zero. The functions the descriptor's
 * native_setters lists are replaced too, and then need to be listed as verified like the table's; they are not guarded
 * even when listed as pure. One whose entry is bad (see rvlax_layout_setter_problem, or not in the map) is reported and
 * left as game code, as is one whose map address is that of a function already replaced (calls there reach that
 * replacement). A pure entry at the address of a function of the table, or of anything hooked before the library, is
 * reported and not guarded: that hook stays. A repeated pure entry is guarded once. A verified name that is not in the
 * map keeps the library from starting unless native_setters lists it. The replaced setters and AXGetLpfCoefs accept a
 * voice, source or output pointer only when the whole range they need lies in one virtual mapping of MEM1 (cached
 * 0x80000000, uncached 0xC0000000) or MEM2 (cached 0x90000000, uncached 0xD0000000); any other pointer, physical
 * addresses and the locked-cache window included, makes the call store nothing and is counted as refused in the report.
 * Call after boot_setup and before the game runs. Returns false, with one message on stderr giving the reason, when it
 * cannot start for any reason found by the checks, among them output buffers that do not lie in MEM1 (the cached
 * 0x80000000 and uncached 0xC0000000 windows); nothing is hooked then. If the hooks cannot be set up after the checks
 * passed it prints an error and exits, since a half-hooked library is worse than none.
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

/** Returns true while a guarded call, a frame or a guest call of the library is in progress. */
bool rvlax_hooks_busy(void);

/**
 * Saves or loads the library's state (rvlax_state) and the counts of the guard and the tripwire. A state is refused
 * when the output buffers are at another address.
 */
void rvlax_hooks_state(StateIo* io);

/** Returns true when rvlax_hooks_init turned the native library on. */
bool rvlax_active(void);

/**
 * Prints the library's counters, the names left unhooked and the tripwire reports, then, with ALCHEMILLA_RVLAX_DUMP=1,
 * the host-side state (rvlax_dump); does nothing when off.
 */
void rvlax_hooks_report(void);

#ifdef __cplusplus
}
#endif

#endif
