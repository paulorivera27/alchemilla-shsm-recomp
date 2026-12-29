// SPDX-License-Identifier: GPL-3.0-or-later
#include "hooks.h"

#include "state_io.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOOK_MAX 768u
#define HOOK_HASH 1024u
#define LOG_MAX 65536u
#define LOG_HASH 131072u
#define FILTER_BITS 65536u

typedef struct HookEntry {
    u32 address;
    HookFn fn;
    HookFilterFn filter;
    const char* name;
    bool observe;
} HookEntry;

typedef struct CallRecord {
    u32 address;
    u64 count;
    bool handled;
} CallRecord;

static HookEntry g_hooks[HOOK_MAX];
static u32 g_hook_count;
static u64 g_filter[FILTER_BITS / 64u];
static bool g_full_dispatch;
static int g_hook_index[HOOK_HASH];
static u32 g_range_lo;
static u32 g_range_span;
static HookRangeFn g_range_fn;
static HookModuleFn g_module;

static CallRecord g_log[LOG_MAX];
static u32 g_log_count;
static bool g_log_enabled;
static int g_log_index[LOG_HASH];

typedef struct TailRecord {
    u32 address;
    u32 caller;
    bool handled;
} TailRecord;

static TailRecord* g_tail;
static u32 g_tail_size;
static u32 g_tail_next;
static u64 g_tail_total;
static u64 g_handled_total;

u32 hook_arg(CPUState* cpu, u32 n) {
    return cpu->gpr[3u + n];
}

void hook_return(CPUState* cpu, u32 value) {
    cpu->gpr[3] = value;
    cpu->pc = cpu->lr;
}

u8* guest_range(CPUState* cpu, u32 addr, u32 size) {
    const u32 masked = addr & ~0x40000000u;
    if (cpu->exram && masked - 0x90000000u < cpu->exram_size) {
        const u32 offset = masked - 0x90000000u;
        return size <= cpu->exram_size - offset ? cpu->exram + offset : NULL;
    }
    if (masked - 0x80000000u < cpu->ram_size) {
        const u32 offset = masked - 0x80000000u;
        return size <= cpu->ram_size - offset ? cpu->ram + offset : NULL;
    }
    return NULL;
}

/** Returns the filter bit of address; set for every hooked address and a few others. */
static u32 filter_bit(u32 address) {
    return (address >> 2) & (FILTER_BITS - 1u);
}

static u32 hook_slot(u32 address) {
    return ((address >> 2) * 2654435761u) % HOOK_HASH;
}

static bool add_hook_at(u32 address, const char* name, HookFn fn, HookFilterFn filter, bool observe) {
    if (g_hook_count >= HOOK_MAX) {
        fprintf(stderr, "[hooks] table full, %s not hooked\n", name);
        return false;
    }
    u32 slot = hook_slot(address);
    while (g_hook_index[slot] >= 0) {
        if (g_hooks[g_hook_index[slot]].address == address) {
            fprintf(stderr, "[hooks] %08x already hooked by %s, %s ignored\n", address,
                    g_hooks[g_hook_index[slot]].name, name);
            return false;
        }
        slot = (slot + 1u) % HOOK_HASH;
    }
    g_hook_index[slot] = (int)g_hook_count;
    g_hooks[g_hook_count].address = address;
    g_hooks[g_hook_count].fn = fn;
    g_hooks[g_hook_count].filter = filter;
    g_hooks[g_hook_count].name = name;
    g_hooks[g_hook_count].observe = observe;
    g_hook_count++;
    g_filter[filter_bit(address) / 64u] |= 1ull << (filter_bit(address) % 64u);
    return true;
}

static bool add_hook(const SymMap* map, const char* name, HookFn fn, HookFilterFn filter, bool observe) {
    u32 address = sym_map_address_of(map, name);
    if (!address) {
        fprintf(stderr, "[hooks] %s not in map, not hooked\n", name);
        return false;
    }
    return add_hook_at(address, name, fn, filter, observe);
}

static const SymMap* g_map;

static void watch_call(CPUState* cpu) {
    u32 off = 0;
    const char* caller = sym_map_lookup(g_map, cpu->lr, &off);
    fprintf(stderr, "[watch] %08x(%08x, %08x, %08x, %08x, %08x, %08x) from %08x %s", cpu->pc, cpu->gpr[3], cpu->gpr[4],
            cpu->gpr[5], cpu->gpr[6], cpu->gpr[7], cpu->gpr[8], cpu->lr, caller ? caller : "");
    u32 frame = cpu->gpr[1];
    for (u32 i = 0; i < 6u && get_ram_ptr(cpu, frame, 8, NULL); i++) {
        frame = mem_read32(cpu, frame);
        if (get_ram_ptr(cpu, frame, 8, NULL))
            fprintf(stderr, " <- %08x", mem_read32(cpu, frame + 4u));
    }
    fprintf(stderr, "\n");
}

static void hook_noop(CPUState* cpu) {
    hook_return(cpu, 0);
}

/** Hooks every address in a comma-separated hex list with fn. */
static void add_list(const char* list, const char* name, HookFn fn, bool observe) {
    while (list && *list) {
        char* end = NULL;
        const u32 address = (u32)strtoul(list, &end, 16);
        if (end == list)
            break;
        if (address)
            add_hook_at(address, name, fn, NULL, observe);
        list = *end == ',' ? end + 1 : end;
    }
}

void hooks_add_watches(const char* list) {
    add_list(list, "watch", watch_call, true);
}

void hooks_add_skips(const char* list) {
    add_list(list, "skip", hook_noop, false);
}

bool hooks_register(const SymMap* map, const char* name, HookFn fn) {
    return add_hook(map, name, fn, NULL, false);
}

bool hooks_observe(const SymMap* map, const char* name, HookFn fn) {
    return add_hook(map, name, fn, NULL, true);
}

bool hooks_filter(const SymMap* map, const char* name, HookFilterFn fn) {
    return add_hook(map, name, NULL, fn, false);
}

bool hooks_filter_at(u32 address, const char* name, HookFilterFn fn) {
    return add_hook_at(address, name, NULL, fn, false);
}

void hooks_init(const SymMap* map) {
    g_hook_count = 0;
    for (u32 i = 0; i < HOOK_HASH; i++)
        g_hook_index[i] = -1;
    memset(g_filter, 0, sizeof(g_filter));
    g_range_lo = 0;
    g_range_span = 0;
    g_range_fn = NULL;
    g_module = NULL;
    g_map = map;
}

static const HookEntry* find_hook(u32 address) {
    u32 slot = hook_slot(address);
    while (g_hook_index[slot] >= 0) {
        const HookEntry* e = &g_hooks[g_hook_index[slot]];
        if (e->address == address)
            return e;
        slot = (slot + 1u) % HOOK_HASH;
    }
    return NULL;
}

static void log_call(u32 address, bool handled) {
    u32 slot = (address * 2654435761u) % LOG_HASH;
    while (g_log_index[slot] >= 0) {
        if (g_log[g_log_index[slot]].address == address) {
            g_log[g_log_index[slot]].count++;
            return;
        }
        slot = (slot + 1u) % LOG_HASH;
    }
    if (g_log_count < LOG_MAX) {
        g_log_index[slot] = (int)g_log_count;
        g_log[g_log_count].address = address;
        g_log[g_log_count].count = 1;
        g_log[g_log_count].handled = handled;
        g_log_count++;
    }
}

typedef struct PassedCall {
    u32 address;
    u32 lr;
    u32 sp;
    u32 args[8];
} PassedCall;

#define PASSED_MAX 32u

static PassedCall g_passed[PASSED_MAX];
static u32 g_passed_count;
static PassedCall g_let_through;
static bool g_let_through_set;
static bool g_at_boundary;
static bool g_handler_ran;

/** True when the call site's arguments, return address and stack pointer match a record. */
static bool same_call(const PassedCall* p, const CPUState* cpu, u32 address) {
    if (p->address != address || p->lr != cpu->lr || p->sp != cpu->gpr[1])
        return false;
    for (u32 a = 0; a < 8; a++)
        if (p->args[a] != cpu->gpr[3 + a])
            return false;
    return true;
}

/** Returns true and forgets the record when a dispatch boundary repeats a call that was let through. */
static bool take_repeat(const CPUState* cpu, u32 address) {
    for (u32 i = g_passed_count; i-- > 0;) {
        if (same_call(&g_passed[i], cpu, address)) {
            memmove(&g_passed[i], &g_passed[i + 1], sizeof(g_passed[0]) * (g_passed_count - i - 1));
            g_passed_count--;
            return true;
        }
    }
    return false;
}

/** Remembers the newest call site that let the function run, as the module sees it after the handler. */
static void note_let_through(const CPUState* cpu, u32 address) {
    g_let_through.address = address;
    g_let_through.lr = cpu->lr;
    g_let_through.sp = cpu->gpr[1];
    memcpy(g_let_through.args, &cpu->gpr[3], sizeof(g_let_through.args));
    g_let_through_set = true;
}

void hooks_module_left(const CPUState* cpu) {
    if (!g_let_through_set)
        return;
    g_let_through_set = false;
    if (!same_call(&g_let_through, cpu, cpu->pc))
        return;
    if (g_passed_count == PASSED_MAX) {
        memmove(&g_passed[0], &g_passed[1], sizeof(g_passed[0]) * (PASSED_MAX - 1));
        g_passed_count--;
    }
    g_passed[g_passed_count++] = g_let_through;
}

#define RETURN_MAX 16u

typedef struct PendingReturn {
    u32 lr;
    u32 sp;
    HookReturnFn fn;
    void* context;
} PendingReturn;

static PendingReturn g_returns[RETURN_MAX];
static u32 g_return_count;

bool hooks_after(CPUState* cpu, HookReturnFn fn, void* context) {
    if (g_return_count >= RETURN_MAX || cpu->lr == HOOKS_RETURN_TRAP)
        return false;
    PendingReturn* r = &g_returns[g_return_count++];
    r->lr = cpu->lr;
    r->sp = cpu->gpr[1];
    r->fn = fn;
    r->context = context;
    cpu->lr = HOOKS_RETURN_TRAP;
    return true;
}

bool hooks_return(CPUState* cpu) {
    if (cpu->pc != HOOKS_RETURN_TRAP || !g_return_count)
        return false;
    u32 i = g_return_count;
    while (i > 0 && g_returns[i - 1u].sp != cpu->gpr[1])
        i--;
    if (!i) {
        fprintf(stderr, "[hooks] return trap at sp %08x matches no pending call, resuming the newest\n", cpu->gpr[1]);
        i = g_return_count;
    }
    const PendingReturn r = g_returns[i - 1u];
    memmove(&g_returns[i - 1u], &g_returns[i], sizeof(g_returns[0]) * (g_return_count - i));
    g_return_count--;
    cpu->pc = r.lr;
    r.fn(cpu, r.context);
    return true;
}

bool hooks_return_pending(const void* context) {
    for (u32 i = 0; i < g_return_count; i++)
        if (g_returns[i].context == context)
            return true;
    return false;
}

u32 hooks_returns_mark(void) {
    return g_return_count;
}

void hooks_drop_returns(u32 mark) {
    if (mark < g_return_count)
        g_return_count = mark;
}

void hooks_mark_boundary(void) {
    g_at_boundary = true;
}

void hooks_set_range_watch(u32 lo, u32 hi, HookRangeFn fn) {
    g_range_lo = lo;
    g_range_span = fn && hi > lo ? hi - lo : 0;
    g_range_fn = g_range_span ? fn : NULL;
}

bool hooks_has_handler(u32 address) {
    return find_hook(address) != NULL;
}

bool hooks_replaced(u32 address) {
    const HookEntry* hook = find_hook(address);
    return hook && hook->fn && !hook->observe;
}

/** Whether address may have a hook: its filter bit is set or every call is wanted. */
static bool filter_hit(u32 address) {
    return g_full_dispatch || (g_filter[filter_bit(address) / 64u] & (1ull << (filter_bit(address) % 64u)));
}

void hooks_set_module(HookModuleFn fn) {
    g_module = fn;
}

/**
 * Runs the function at address, whose return a handler has just trapped, from its call site and takes the trap when it
 * returns to it. When the function stops earlier the trap stays pending and the caller unwinds to the run loop, as it
 * would without the trap. The module asks the hooks about the address once more before it runs it; g_handler_ran
 * answers that. Returns false when the module cannot run it.
 */
static bool run_trapped(CPUState* cpu, u32 address) {
    g_handler_ran = true;
    const bool ran = g_module(cpu, address);
    g_handler_ran = false;
    if (!ran)
        return false;
    hooks_return(cpu);
    return true;
}

/** The rest of hooks_dispatch for a call that reaches the range watch or passes the filter. */
static __attribute__((noinline)) bool dispatch_slow(CPUState* cpu, u32 address, bool boundary) {
    if (g_handler_ran) {
        g_handler_ran = false;
        return false;
    }
    if (address - g_range_lo < g_range_span && !find_hook(address))
        g_range_fn(cpu, address, boundary);
    if (!filter_hit(address))
        return false;
    if (boundary && g_passed_count && take_repeat(cpu, address))
        return false;
    const HookEntry* hook = find_hook(address);
    const u32 lr = cpu->lr;
    bool handled = hook && !hook->observe;
    if (hook && hook->filter)
        handled = hook->filter(cpu);
    if (g_log_enabled)
        log_call(address, handled);
    if (g_tail_size && (!g_tail_total || g_tail[(g_tail_next + g_tail_size - 1u) % g_tail_size].address != address)) {
        TailRecord* r = &g_tail[g_tail_next];
        r->address = address;
        r->caller = cpu->lr;
        r->handled = handled;
        g_tail_next = (g_tail_next + 1u) % g_tail_size;
        g_tail_total++;
    }
    if (!hook)
        return false;
    if (hook->fn)
        hook->fn(cpu);
    if (handled) {
        g_handled_total++;
        return true;
    }
    if (boundary)
        return false;
    const bool trapped = lr != HOOKS_RETURN_TRAP && cpu->lr == HOOKS_RETURN_TRAP;
    if (trapped && g_module && cpu->downcount > -cpu->cycle_budget && run_trapped(cpu, address))
        return true;
    note_let_through(cpu, address);
    return false;
}

bool hooks_dispatch(CPUState* cpu, u32 address) {
    const bool boundary = g_at_boundary;
    g_at_boundary = false;
    if (address - g_range_lo < g_range_span || filter_hit(address))
        return dispatch_slow(cpu, address, boundary);
    return false;
}

u64 hooks_handled(void) {
    return g_handled_total;
}

/** Makes hooks_dispatch see every call while the call log or the tail needs it. */
static void update_full_dispatch(void) {
    g_full_dispatch = g_log_enabled || g_tail_size;
}

void hooks_enable_log(bool enable) {
    g_log_enabled = enable;
    update_full_dispatch();
    for (u32 i = 0; i < LOG_HASH; i++)
        g_log_index[i] = -1;
}

void hooks_enable_tail(u32 size) {
    free(g_tail);
    g_tail = size ? (TailRecord*)calloc(size, sizeof(TailRecord)) : NULL;
    g_tail_size = g_tail ? size : 0;
    g_tail_next = 0;
    g_tail_total = 0;
    update_full_dispatch();
}

void hooks_report_tail(const SymMap* map) {
    if (!g_tail_size)
        return;
    u32 n = g_tail_total < g_tail_size ? (u32)g_tail_total : g_tail_size;
    printf("\nlast %u calls (oldest first):\n", n);
    for (u32 i = 0; i < n; i++) {
        const TailRecord* r = &g_tail[(g_tail_next + g_tail_size - n + i) % g_tail_size];
        u32 off = 0;
        const char* name = sym_map_lookup(map, r->address, &off);
        u32 from_off = 0;
        const char* from = sym_map_lookup(map, r->caller, &from_off);
        printf("  %08x %-34s %-6s from %08x %s\n", r->address, name && !off ? name : "", r->handled ? "HOOKED" : "",
               r->caller, from ? from : "");
    }
}

static int call_compare(const void* lhs, const void* rhs) {
    const CallRecord* a = (const CallRecord*)lhs;
    const CallRecord* b = (const CallRecord*)rhs;
    if (a->count != b->count)
        return a->count > b->count ? -1 : 1;
    return 0;
}

void hooks_report(const SymMap* map) {
    if (!g_log_enabled)
        return;
    u32 lo = 0;
    u32 hi = 0xFFFFFFFFu;
    const char* range = getenv("ALCHEMILLA_CALLS_RANGE");
    const bool ranged = range && sscanf(range, "%x-%x", &lo, &hi) == 2;
    qsort(g_log, g_log_count, sizeof(g_log[0]), call_compare);
    printf("\ncall targets: %u distinct\n", g_log_count);
    for (u32 i = 0, shown = 0; i < g_log_count && (ranged || shown < 60u); i++) {
        if (g_log[i].address < lo || g_log[i].address > hi)
            continue;
        shown++;
        const char* name = sym_map_lookup(map, g_log[i].address, NULL);
        printf("  %08x %-34s %-8s %" PRIu64 "\n", g_log[i].address, name ? name : "", g_log[i].handled ? "HOOKED" : "",
               g_log[i].count);
    }
}

void hooks_state(StateIo* io) {
    state_begin(io, "hooks", 1);
    STATE_VALUE(io, g_passed);
    STATE_VALUE(io, g_passed_count);
    if (g_passed_count > PASSED_MAX)
        state_fail(io);
    state_end(io);
}

bool hooks_busy(void) {
    return g_return_count != 0;
}
