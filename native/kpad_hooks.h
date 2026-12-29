// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_KPAD_HOOKS_H
#define ALCHEMILLA_KPAD_HOOKS_H

#include "core/cpu.h"
#include "kpad.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Replaces KPADInit, KPADRead, KPADSetConnectCallback, KPADSetPosParam, KPADEnableAimingMode and KPADSetReviseMode by
 * name with native KPAD on top of native WPAD (which wpad_hooks_init must have started with WPAD_MODE_NATIVE_KPAD).
 * Each name must be a row of the verified map file at verified_path with the same address as in map, and have no
 * handler yet; otherwise nothing is hooked and false is returned. At the first KPADInit the tuning numbers are read by
 * name through the layout file at layout_path (the loader's report on stderr). ALCHEMILLA_KPAD_LOG=1 logs the set-up
 * calls on stderr.
 */
bool kpad_hooks_init(CPUState* cpu, const SymMap* map, const char* verified_path, const char* layout_path);

/** Returns true once kpad_hooks_init succeeded. */
bool kpad_hooks_active(void);

/** Returns native KPAD's state. */
const KpadCore* kpad_hooks_core(void);

/** Pointer requests: refused by native WPAD, retried after a refusal, and completions of superseded requests. */
void kpad_hooks_requests(u64* refused, u64* retried, u64* superseded);

/** Saves or loads the connect callbacks, the pointer requests, the counts of the report and kpad_core_state. */
void kpad_hooks_state(StateIo* io);

/** Prints the native KPAD report: tuning numbers (never their values), channels, calls; nothing when it is off. */
void kpad_hooks_report(void);

#ifdef __cplusplus
}
#endif

#endif
