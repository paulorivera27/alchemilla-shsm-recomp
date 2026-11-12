// SPDX-License-Identifier: GPL-3.0-or-later
#include "threads.h"

#include <stdio.h>

#define LOMEM_CURRENT_THREAD 0x800000E4u
#define LOMEM_ACTIVE_HEAD 0x800000DCu

#define CONTEXT_GPR1 0x004u
#define CONTEXT_LR 0x084u
#define CONTEXT_SRR0 0x198u
#define THREAD_STATE 0x2C8u
#define THREAD_SUSPEND 0x2CCu
#define THREAD_PRIORITY 0x2D0u
#define THREAD_QUEUE 0x2DCu
#define THREAD_ACTIVE_NEXT 0x2FCu

#define THREAD_MAX 64u
#define BACKTRACE_MAX 8u

static const char* state_name(u16 state) {
    switch (state) {
    case 0:
        return "exited";
    case 1:
        return "ready";
    case 2:
        return "running";
    case 4:
        return "waiting";
    case 8:
        return "moribund";
    default:
        return "?";
    }
}

static void print_address(const SymMap* map, const char* label, u32 address) {
    u32 offset = 0;
    const char* name = sym_map_lookup(map, address, &offset);
    if (name)
        printf("      %s %08x %s+0x%x\n", label, address, name, offset);
    else
        printf("      %s %08x\n", label, address);
}

void threads_report(CPUState* cpu, const SymMap* map) {
    const u32 current = mem_read32(cpu, LOMEM_CURRENT_THREAD);
    printf("\nthreads (current %08x):\n", current);
    u32 thread = mem_read32(cpu, LOMEM_ACTIVE_HEAD);
    for (u32 n = 0; n < THREAD_MAX && get_ram_ptr(cpu, thread, THREAD_ACTIVE_NEXT + 4u, NULL); n++) {
        const u16 state = mem_read16(cpu, thread + THREAD_STATE);
        printf("  %08x %-8s prio=%d suspend=%d queue=%08x\n", thread, state_name(state),
               (int)mem_read32(cpu, thread + THREAD_PRIORITY), (int)mem_read32(cpu, thread + THREAD_SUSPEND),
               mem_read32(cpu, thread + THREAD_QUEUE));
        const bool live = thread == current;
        print_address(map, "pc", live ? cpu->pc : mem_read32(cpu, thread + CONTEXT_SRR0));
        print_address(map, "lr", live ? cpu->lr : mem_read32(cpu, thread + CONTEXT_LR));
        u32 frame = live ? cpu->gpr[1] : mem_read32(cpu, thread + CONTEXT_GPR1);
        for (u32 i = 0; i < BACKTRACE_MAX && get_ram_ptr(cpu, frame, 8, NULL); i++) {
            frame = mem_read32(cpu, frame);
            if (!get_ram_ptr(cpu, frame, 8, NULL))
                break;
            print_address(map, "<-", mem_read32(cpu, frame + 4u));
        }
        thread = mem_read32(cpu, thread + THREAD_ACTIVE_NEXT);
    }
}
