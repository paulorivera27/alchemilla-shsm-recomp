// SPDX-License-Identifier: GPL-3.0-or-later
#include "events.h"

#include "boot.h"
#include "state_io.h"

#include <stdio.h>
#include <string.h>

#define EVENT_QUEUE_MAX 1024u
#define CALLBACK_STACK_GAP 0x200u
#define LOMEM_CONTEXT_PHYSICAL 0x800000C0u
#define LOMEM_CONTEXT 0x800000D4u
#define LOMEM_CURRENT_THREAD 0x800000E4u
#define PHYSICAL_MASK 0x3FFFFFFFu

#define CONTEXT_RESERVE 0x2E0u
#define CONTEXT_CR 0x080u
#define CONTEXT_LR 0x084u
#define CONTEXT_CTR 0x088u
#define CONTEXT_XER 0x08Cu
#define CONTEXT_SRR0 0x198u
#define CONTEXT_SRR1 0x19Cu
#define CONTEXT_STATE 0x1A2u
#define CONTEXT_GQR 0x1A4u
#define CONTEXT_STATE_EXC 0x0002u

typedef struct Event {
    u32 fn;
    u32 args[EVENT_ARG_MAX];
    u32 argc;
    bool timer;
    u32 owner;
} Event;

typedef struct SavedState {
    u32 gpr[32];
    f64 fpr[32];
    f64 ps1[32];
    u32 pc, lr, ctr, cr, xer, fpscr, msr, srr0, srr1;
    u32 gqr[8];
} SavedState;

static Event g_queue[EVENT_QUEUE_MAX];
static u32 g_head;
static u32 g_count;
static u64 g_delivered;
static u64 g_timer_delivered;
static GuestCallFn g_runner;
static bool g_delivering;
static u32 g_interrupt_context;
static u32 g_reschedule;
static u32 g_load_context;
static u32 g_resume_context;
static CPUState* g_cpu;

void events_set_scheduler(u32 reschedule, u32 load_context) {
    g_reschedule = reschedule;
    g_load_context = load_context;
}

bool events_resume(CPUState* cpu) {
    if (cpu->pc != EVENTS_RESCHEDULE_RETURN || !g_resume_context)
        return false;
    cpu->gpr[3] = g_resume_context;
    cpu->pc = g_load_context;
    g_resume_context = 0;
    return true;
}

/** Saves the running thread's state to its OS context the way the OS exception entry does. */
static void save_interrupted(CPUState* cpu, u32 context) {
    for (u32 i = 0; i < 32u; i++)
        mem_write32(cpu, context + i * 4u, cpu->gpr[i]);
    mem_write32(cpu, context + CONTEXT_CR, cpu->cr);
    mem_write32(cpu, context + CONTEXT_LR, cpu->lr);
    mem_write32(cpu, context + CONTEXT_CTR, cpu->ctr);
    mem_write32(cpu, context + CONTEXT_XER, cpu->xer);
    mem_write32(cpu, context + CONTEXT_SRR0, cpu->pc);
    mem_write32(cpu, context + CONTEXT_SRR1, cpu->msr);
    for (u32 i = 0; i < 8u; i++)
        mem_write32(cpu, context + CONTEXT_GQR + i * 4u, cpu->gqr[i]);
    mem_write16(cpu, context + CONTEXT_STATE, (u16)(mem_read16(cpu, context + CONTEXT_STATE) | CONTEXT_STATE_EXC));
}

bool events_init(CPUState* cpu) {
    g_cpu = cpu;
    g_interrupt_context = boot_reserve(cpu, CONTEXT_RESERVE);
    if (!g_interrupt_context)
        return false;
    for (u32 i = 0; i < CONTEXT_RESERVE; i += 4u)
        mem_write32(cpu, g_interrupt_context + i, 0);
    return true;
}

void events_set_runner(GuestCallFn runner) {
    g_runner = runner;
}

/**
 * Queues a callback, marking whether a timer raised it and which owner, if any, may cancel it, and ends the module's
 * direct calls so that the runner delivers it. Returns false when fn is 0 or the queue is full.
 */
static bool post(u32 fn, const u32* args, u32 argc, bool timer, u32 owner) {
    if (!fn)
        return false;
    if (g_count >= EVENT_QUEUE_MAX) {
        fprintf(stderr, "[events] queue full, dropping callback %08x\n", fn);
        return false;
    }
    Event* e = &g_queue[(g_head + g_count) % EVENT_QUEUE_MAX];
    e->fn = fn;
    e->argc = argc > EVENT_ARG_MAX ? EVENT_ARG_MAX : argc;
    memset(e->args, 0, sizeof(e->args));
    if (args)
        memcpy(e->args, args, e->argc * sizeof(u32));
    e->timer = timer;
    e->owner = owner;
    g_count++;
    if (g_cpu)
        g_cpu->cycle_budget = 0;
    return true;
}

void events_post(u32 fn, const u32* args, u32 argc) {
    post(fn, args, argc, false, 0);
}

void events_post_timer(u32 fn, const u32* args, u32 argc) {
    post(fn, args, argc, true, 0);
}

bool events_post_owned(u32 fn, const u32* args, u32 argc, u32 owner) {
    return post(fn, args, argc, true, owner);
}

/** Removes every queued callback whose function (by_owner false) or owner (by_owner true) is key. */
static u32 cancel_where(u32 key, bool by_owner) {
    u32 kept = 0;
    for (u32 i = 0; i < g_count; i++) {
        const Event e = g_queue[(g_head + i) % EVENT_QUEUE_MAX];
        if ((by_owner ? e.owner : e.fn) != key)
            g_queue[(g_head + kept++) % EVENT_QUEUE_MAX] = e;
    }
    const u32 removed = g_count - kept;
    g_count = kept;
    return removed;
}

u32 events_cancel(u32 fn) {
    return cancel_where(fn, false);
}

u32 events_cancel_owned(u32 owner) {
    return owner ? cancel_where(owner, true) : 0;
}

bool events_pending(void) {
    return g_count != 0;
}

u64 events_delivered(void) {
    return g_delivered;
}

u64 events_timer_delivered(void) {
    return g_timer_delivered;
}

static void save(const CPUState* cpu, SavedState* s) {
    memcpy(s->gpr, cpu->gpr, sizeof(s->gpr));
    memcpy(s->fpr, cpu->fpr, sizeof(s->fpr));
    memcpy(s->ps1, cpu->ps1, sizeof(s->ps1));
    memcpy(s->gqr, cpu->gqr, sizeof(s->gqr));
    s->pc = cpu->pc;
    s->lr = cpu->lr;
    s->ctr = cpu->ctr;
    s->cr = cpu->cr;
    s->xer = cpu->xer;
    s->fpscr = cpu->fpscr;
    s->msr = cpu->msr;
    s->srr0 = cpu->srr0;
    s->srr1 = cpu->srr1;
}

static void restore(CPUState* cpu, const SavedState* s) {
    memcpy(cpu->gpr, s->gpr, sizeof(s->gpr));
    memcpy(cpu->fpr, s->fpr, sizeof(s->fpr));
    memcpy(cpu->ps1, s->ps1, sizeof(s->ps1));
    memcpy(cpu->gqr, s->gqr, sizeof(s->gqr));
    cpu->pc = s->pc;
    cpu->lr = s->lr;
    cpu->ctr = s->ctr;
    cpu->cr = s->cr;
    cpu->xer = s->xer;
    cpu->fpscr = s->fpscr;
    cpu->msr = s->msr;
    cpu->srr0 = s->srr0;
    cpu->srr1 = s->srr1;
}

void events_deliver(CPUState* cpu) {
    if (!g_count || g_delivering || !g_runner || !(cpu->msr & PPC_MSR_EE))
        return;
    g_delivering = true;
    SavedState saved;
    save(cpu, &saved);
    const u32 context = mem_read32(cpu, LOMEM_CONTEXT);
    const u32 context_physical = mem_read32(cpu, LOMEM_CONTEXT_PHYSICAL);
    const u32 thread = mem_read32(cpu, LOMEM_CURRENT_THREAD);
    const bool preemptible = g_reschedule && g_load_context && thread && context == thread;
    if (preemptible)
        save_interrupted(cpu, context);
    if (g_interrupt_context) {
        mem_write32(cpu, LOMEM_CONTEXT, g_interrupt_context);
        mem_write32(cpu, LOMEM_CONTEXT_PHYSICAL, g_interrupt_context & PHYSICAL_MASK);
    }
    while (g_count) {
        const Event e = g_queue[g_head];
        g_head = (g_head + 1u) % EVENT_QUEUE_MAX;
        g_count--;
        cpu->gpr[1] = (saved.gpr[1] - CALLBACK_STACK_GAP) & ~0xFu;
        mem_write32(cpu, cpu->gpr[1], 0);
        cpu->msr = (saved.msr & ~PPC_MSR_EE) | PPC_MSR_FP;
        const bool returned = g_runner(cpu, e.fn, e.args, e.argc);
        restore(cpu, &saved);
        if (!returned)
            break;
        g_delivered++;
        if (e.timer)
            g_timer_delivered++;
    }
    if (g_interrupt_context) {
        mem_write32(cpu, LOMEM_CONTEXT, context);
        mem_write32(cpu, LOMEM_CONTEXT_PHYSICAL, context_physical);
    }
    g_delivering = false;
    if (preemptible) {
        cpu->gpr[1] = (saved.gpr[1] - CALLBACK_STACK_GAP) & ~0xFu;
        mem_write32(cpu, cpu->gpr[1], 0);
        cpu->msr = saved.msr & ~PPC_MSR_EE;
        cpu->lr = EVENTS_RESCHEDULE_RETURN;
        cpu->pc = g_reschedule;
        g_resume_context = context;
    }
}

bool events_call_value(CPUState* cpu, u32 fn, const u32* args, u32 argc, u32* value) {
    if (!g_runner || !fn)
        return false;
    SavedState saved;
    save(cpu, &saved);
    const bool returned = g_runner(cpu, fn, args, argc);
    if (value)
        *value = cpu->gpr[3];
    restore(cpu, &saved);
    return returned;
}

bool events_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    return events_call_value(cpu, fn, args, argc, NULL);
}

void events_state(StateIo* io) {
    state_begin(io, "events", 1);
    STATE_VALUE(io, g_count);
    if (g_count > EVENT_QUEUE_MAX)
        state_fail(io);
    for (u32 i = 0; i < g_count && state_ok(io); i++) {
        Event* event = &g_queue[state_loading(io) ? i : (g_head + i) % EVENT_QUEUE_MAX];
        STATE_VALUE(io, event->fn);
        STATE_VALUE(io, event->args);
        STATE_VALUE(io, event->argc);
        if (event->argc > EVENT_ARG_MAX)
            state_fail(io);
        STATE_VALUE(io, event->timer);
        STATE_VALUE(io, event->owner);
    }
    if (state_loading(io))
        g_head = 0;
    STATE_VALUE(io, g_delivered);
    STATE_VALUE(io, g_timer_delivered);
    STATE_VALUE(io, g_interrupt_context);
    STATE_VALUE(io, g_resume_context);
    state_end(io);
}

bool events_busy(void) {
    return g_delivering;
}
