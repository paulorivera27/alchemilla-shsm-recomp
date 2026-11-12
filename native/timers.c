// SPDX-License-Identifier: GPL-3.0-or-later
#include "timers.h"

#include <inttypes.h>
#include <stdio.h>

#define DEC_SIGN 0x80000000u
#define DEC_EXCEPTION_FLAG 0x00000040u
#define DEC_VECTOR 0x00900u

static u32 g_dec_value;
static u64 g_dec_loaded_at;
static bool g_dec_armed;
static u64 g_dec_exceptions;

u64 g_timers_due = TIMERS_NO_DEADLINE;

u32 timers_dec_read(CPUState* cpu) {
    return g_dec_value - (u32)(cpu->timebase - g_dec_loaded_at);
}

void timers_dec_write(CPUState* cpu, u32 value) {
    g_dec_value = value;
    g_dec_loaded_at = cpu->timebase;
    g_dec_armed = !(value & DEC_SIGN);
    g_timers_due = g_dec_armed ? g_dec_loaded_at + (u64)g_dec_value + 1u : TIMERS_NO_DEADLINE;
}

void timers_poll(CPUState* cpu) {
    if (cpu->timebase < g_timers_due || !(cpu->msr & PPC_MSR_EE))
        return;
    if (g_dec_armed) {
        g_dec_armed = false;
        g_timers_due = TIMERS_NO_DEADLINE;
        g_dec_exceptions++;
        ppc_take_exception(cpu, DEC_EXCEPTION_FLAG, DEC_VECTOR, cpu->pc, 0);
    }
}

u64 timers_dec_exceptions(void) {
    return g_dec_exceptions;
}

void timers_report(CPUState* cpu) {
    printf("decrementer   : %s, loaded %08x at tb %" PRIu64 ", now tb %" PRIu64 ", %" PRIu64 " exceptions\n",
           g_dec_armed ? "armed" : "idle", g_dec_value, g_dec_loaded_at, cpu->timebase, g_dec_exceptions);
}
