// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_STM_H
#define ALCHEMILLA_STM_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Asks the runner to end the run; the guest code does not continue after the call that made the request. */
typedef void (*StmStopFn)(void);

/**
 * Replaces the power and reset event functions by name: __OSInitSTM, OSSetResetCallback, OSSetPowerCallback,
 * __OSSetVIForceDimming, __OSUnRegisterStateEvent, __OSShutdownToSBY and __OSHotReset. There are no buttons, so the
 * callbacks are kept on the host and never run; nothing is written to guest memory. The last two print one line and
 * call stop. Returns false, with one line on stderr naming the problem and nothing registered, when a name is missing
 * from the map or already has a handler.
 */
bool stm_hooks_init(const SymMap* map, StmStopFn stop);

/** Prints the callbacks set and the stop requests; prints nothing when there were none. */
void stm_report(void);

#ifdef __cplusplus
}
#endif

#endif
