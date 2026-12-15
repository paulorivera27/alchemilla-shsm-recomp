// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef THAWMERE_KPAD_HOOKS_H
#define THAWMERE_KPAD_HOOKS_H

#include "core/cpu.h"
#include "kpad.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Returns true when native KPAD is requested: THAWMERE_KPAD_NATIVE=1. Unset, empty or 0 is off; any other value is
 * reported on stderr and off is used. With stage1 (the measuring build requested) it is reported and off is used.
 */
bool kpad_native_requested(bool stage1);

/**
 * Replaces KPADInit, KPADRead, KPADSetConnectCallback, KPADSetPosParam, KPADEnableAimingMode and KPADSetReviseMode by
 * name with native KPAD on top of native WPAD (which wpad_hooks_init must have started with WPAD_MODE_NATIVE_KPAD).
 * Each name must be a row of the verified map file at verified_path with the same address as in map, and have no
 * handler yet; otherwise nothing is hooked and false is returned. At the first KPADInit the tuning numbers are read by
 * name through the layout file at layout_path (the loader's report on stderr). THAWMERE_KPAD_LOG=1 logs the set-up
 * calls on stderr.
 */
bool kpad_hooks_init(CPUState* cpu, const SymMap* map, const char* verified_path, const char* layout_path);

/** Returns true once kpad_hooks_init succeeded. */
bool kpad_hooks_active(void);

/** Returns native KPAD's state. */
const KpadCore* kpad_hooks_core(void);

/** Pointer requests: refused by native WPAD, retried after a refusal, and completions of superseded requests. */
void kpad_hooks_requests(u64* refused, u64* retried, u64* superseded);

/** Sets the number of format records after a data format change (default: the samples of one retrace, rounded up). */
void kpad_hooks_set_stretch(u32 samples);

/** Prints the native KPAD report: tuning numbers (never their values), channels, calls; nothing when it is off. */
void kpad_hooks_report(void);

#ifdef __cplusplus
}
#endif

#endif
