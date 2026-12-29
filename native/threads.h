// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_THREADS_H
#define ALCHEMILLA_THREADS_H

#include "core/cpu.h"
#include "sym_map.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Prints every thread on the OS active thread list with its state, priority and saved call stack. */
void threads_report(CPUState* cpu, const SymMap* map);

#ifdef __cplusplus
}
#endif

#endif
