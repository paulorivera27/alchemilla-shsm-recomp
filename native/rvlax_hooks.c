// SPDX-License-Identifier: GPL-3.0-or-later
#include "rvlax_hooks.h"

#include "audio.h"
#include "boot.h"
#include "events.h"
#include "hooks.h"
#include "rvlax.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LAYOUT_FILE_MAX 65536u
#define RESERVE_BYTES 0x1300u
#define MEM1_SIZE 0x01800000u
#define ADDRESS_PHYSICAL_MASK 0x3FFFFFFFu
#define TRIPWIRE_TARGETS_MAX 64u
#define GUARD_DEPTH_MAX 4u
#define ARRAY_BYTES_MAX 0x1000000u

_Static_assert(RESERVE_BYTES >= RVLAX_RESERVE_BYTES, "the reservation holds the output buffers and the aux blocks");

typedef struct Binding {
    const char* name;
    HookFn fn;
} Binding;

static Rvlax g_rx;
static bool g_active;
static u32 g_range_lo;
static u32 g_range_hi;
static u32 g_poison;
static u32 g_guard_depth;
static u64 g_guard_calls;
static u64 g_guard_skipped;
static u64 g_guard_violations;
static u32 g_guard_last_function;
static u32 g_guard_reported[TRIPWIRE_TARGETS_MAX];
static u32 g_guard_reported_count;
static u32 g_trip_seen[TRIPWIRE_TARGETS_MAX];
static u32 g_trip_seen_count;
static bool g_trip_full_noted;
static u64 g_trip_total;
static const SymMap* g_map;
static char g_unhooked[RVLAX_NAMES_MAX][RVLAX_NAME_MAX];
static u32 g_unhooked_count;

static uint32_t guest_load32(void* ctx, uint32_t where) {
    return mem_read32((CPUState*)ctx, where);
}

static uint16_t guest_load16(void* ctx, uint32_t where) {
    return mem_read16((CPUState*)ctx, where);
}

static void guest_store32(void* ctx, uint32_t where, uint32_t what) {
    mem_write32((CPUState*)ctx, where, what);
}

static void guest_store16(void* ctx, uint32_t where, uint16_t what) {
    mem_write16((CPUState*)ctx, where, what);
}

static bool guest_read16_block(void* ctx, uint32_t where, uint16_t* out, uint32_t count) {
    const u8* ptr = get_ram_ptr((CPUState*)ctx, where, count * 2u, NULL);
    if (!ptr)
        return false;
    for (uint32_t i = 0; i < count; i++)
        out[i] = read_be16(ptr + 2u * i);
    return true;
}

static bool guest_invoke(void* ctx, uint32_t function, const uint32_t* args, uint32_t argc, uint32_t* result) {
    return events_call_value((CPUState*)ctx, function, args, argc, result);
}

static void h_init(CPUState* cpu) {
    rvlax_init(&g_rx);
    hook_return(cpu, 0);
}

static void h_quit(CPUState* cpu) {
    rvlax_quit(&g_rx);
    hook_return(cpu, 0);
}

static void h_is_init(CPUState* cpu) {
    hook_return(cpu, rvlax_is_init(&g_rx) ? 1u : 0u);
}

static void h_acquire(CPUState* cpu) {
    hook_return(cpu, rvlax_acquire(&g_rx, hook_arg(cpu, 0), hook_arg(cpu, 1), hook_arg(cpu, 2)));
}

static void h_free(CPUState* cpu) {
    rvlax_free(&g_rx, hook_arg(cpu, 0));
    hook_return(cpu, 0);
}

static void h_set_priority(CPUState* cpu) {
    rvlax_set_priority(&g_rx, hook_arg(cpu, 0), hook_arg(cpu, 1));
    hook_return(cpu, 0);
}

static void h_register_callback(CPUState* cpu) {
    hook_return(cpu, rvlax_register_callback(&g_rx, hook_arg(cpu, 0)));
}

static void register_aux(CPUState* cpu, u32 bus) {
    rvlax_register_aux(&g_rx, bus, hook_arg(cpu, 0), hook_arg(cpu, 1));
    hook_return(cpu, 0);
}

static void h_register_aux_a(CPUState* cpu) {
    register_aux(cpu, 0);
}

static void h_register_aux_b(CPUState* cpu) {
    register_aux(cpu, 1);
}

static void h_register_aux_c(CPUState* cpu) {
    register_aux(cpu, 2);
}

static void get_aux(CPUState* cpu, u32 bus) {
    rvlax_get_aux(&g_rx, bus, hook_arg(cpu, 0), hook_arg(cpu, 1));
    hook_return(cpu, 0);
}

static void h_get_aux_a(CPUState* cpu) {
    get_aux(cpu, 0);
}

static void h_get_aux_b(CPUState* cpu) {
    get_aux(cpu, 1);
}

static void h_get_aux_c(CPUState* cpu) {
    get_aux(cpu, 2);
}

static void h_set_mode(CPUState* cpu) {
    rvlax_set_mode(&g_rx, hook_arg(cpu, 0));
    hook_return(cpu, 0);
}

static void h_get_mode(CPUState* cpu) {
    hook_return(cpu, rvlax_get_mode(&g_rx));
}

static void h_set_master_volume(CPUState* cpu) {
    rvlax_set_master_volume(&g_rx, (uint16_t)hook_arg(cpu, 0));
    hook_return(cpu, 0);
}

static void h_get_master_volume(CPUState* cpu) {
    hook_return(cpu, rvlax_get_master_volume(&g_rx));
}

static void set_aux_volume(CPUState* cpu, u32 bus) {
    rvlax_set_aux_volume(&g_rx, bus, (uint16_t)hook_arg(cpu, 0));
    hook_return(cpu, 0);
}

static void h_set_aux_a_volume(CPUState* cpu) {
    set_aux_volume(cpu, 0);
}

static void h_set_aux_b_volume(CPUState* cpu) {
    set_aux_volume(cpu, 1);
}

static void h_set_aux_c_volume(CPUState* cpu) {
    set_aux_volume(cpu, 2);
}

static void h_get_aux_a_volume(CPUState* cpu) {
    hook_return(cpu, rvlax_get_aux_volume(&g_rx, 0));
}

static void h_get_aux_b_volume(CPUState* cpu) {
    hook_return(cpu, rvlax_get_aux_volume(&g_rx, 1));
}

static void h_get_aux_c_volume(CPUState* cpu) {
    hook_return(cpu, rvlax_get_aux_volume(&g_rx, 2));
}

static void h_max_voices(CPUState* cpu) {
    hook_return(cpu, rvlax_max_voices(&g_rx));
}

static void h_set_cycle_limit(CPUState* cpu) {
    rvlax_set_cycle_limit(&g_rx, hook_arg(cpu, 0));
    hook_return(cpu, 0);
}

static void h_get_cycle_limit(CPUState* cpu) {
    hook_return(cpu, rvlax_get_cycle_limit(&g_rx));
}

static void h_cycles_used(CPUState* cpu) {
    hook_return(cpu, 0);
}

static void h_remote_get(CPUState* cpu) {
    hook_return(cpu, rvlax_remote_get(&g_rx, hook_arg(cpu, 0), hook_arg(cpu, 1), hook_arg(cpu, 2)));
}

static void h_remote_advance(CPUState* cpu) {
    hook_return(cpu, rvlax_remote_advance(&g_rx, hook_arg(cpu, 0)));
}

static void h_remote_left(CPUState* cpu) {
    hook_return(cpu, rvlax_remote_left(&g_rx));
}

static void h_frame(CPUState* cpu) {
    rvlax_frame(&g_rx);
    hook_return(cpu, 0);
}

static void h_noop(CPUState* cpu) {
    hook_return(cpu, 0);
}

static void h_period(CPUState* cpu) {
    audio_period(cpu);
    hook_return(cpu, 0);
}

static const Binding g_bindings[] = {
    {"AXInit", h_init},
    {"AXQuit", h_quit},
    {"AXIsInit", h_is_init},
    {"AXAcquireVoice", h_acquire},
    {"AXFreeVoice", h_free},
    {"AXSetVoicePriority", h_set_priority},
    {"AXRegisterCallback", h_register_callback},
    {"AXRegisterAuxACallback", h_register_aux_a},
    {"AXRegisterAuxBCallback", h_register_aux_b},
    {"AXRegisterAuxCCallback", h_register_aux_c},
    {"AXGetAuxACallback", h_get_aux_a},
    {"AXGetAuxBCallback", h_get_aux_b},
    {"AXGetAuxCCallback", h_get_aux_c},
    {"AXSetMode", h_set_mode},
    {"AXGetMode", h_get_mode},
    {"AXSetMasterVolume", h_set_master_volume},
    {"AXGetMasterVolume", h_get_master_volume},
    {"AXSetAuxAReturnVolume", h_set_aux_a_volume},
    {"AXSetAuxBReturnVolume", h_set_aux_b_volume},
    {"AXSetAuxCReturnVolume", h_set_aux_c_volume},
    {"AXGetAuxAReturnVolume", h_get_aux_a_volume},
    {"AXGetAuxBReturnVolume", h_get_aux_b_volume},
    {"AXGetAuxCReturnVolume", h_get_aux_c_volume},
    {"AXGetMaxVoices", h_max_voices},
    {"AXSetMaxDspCycles", h_set_cycle_limit},
    {"AXGetMaxDspCycles", h_get_cycle_limit},
    {"AXGetDspCycles", h_cycles_used},
    {"AXRmtGetSamples", h_remote_get},
    {"AXRmtAdvancePtr", h_remote_advance},
    {"AXRmtGetSamplesLeft", h_remote_left},
    {"__AXOutAiCallback", h_frame},
    {"__AXDSPInitCallback", h_noop},
    {"__AXDSPResumeCallback", h_period},
    {"__AXDSPDoneCallback", h_noop},
    {"__AXDSPRequestCallback", h_noop},
};

#define BINDING_COUNT (sizeof(g_bindings) / sizeof(g_bindings[0]))

static const char* const g_required[] = {"AXInit", "AXQuit", "AXAcquireVoice", "AXFreeVoice", "__AXOutAiCallback"};

/** Reads a whole text file into a malloc'd buffer, or returns NULL. */
static char* read_text(const char* path) {
    FILE* file = fopen(path, "rb");
    if (!file)
        return NULL;
    char* text = (char*)malloc(LAYOUT_FILE_MAX + 1u);
    const size_t n = text ? fread(text, 1, LAYOUT_FILE_MAX + 1u, file) : 0;
    fclose(file);
    if (!text || n == 0 || n > LAYOUT_FILE_MAX) {
        free(text);
        return NULL;
    }
    text[n] = '\0';
    return text;
}

/** True when name is in the descriptor's verified list. */
static bool is_verified(const RvlaxLayout* layout, const char* name) {
    for (u32 i = 0; i < layout->verified_count; i++)
        if (strcmp(layout->verified_names[i], name) == 0)
            return true;
    return false;
}

/** Finds a map entry by name; returns NULL when it is absent. */
static const SymMapEntry* find_entry(const SymMap* map, const char* name) {
    for (u32 i = 0; i < map->count; i++)
        if (strcmp(map->entries[i].name, name) == 0)
            return &map->entries[i];
    return NULL;
}

/** Reports a call into the library's code range that nothing replaces or guards, once per target. */
static void tripwire(CPUState* cpu, u32 address, bool boundary) {
    u32 offset = 0;
    const char* name = sym_map_lookup(g_map, address, &offset);
    if (boundary && (!name || offset))
        return;
    g_trip_total++;
    for (u32 i = 0; i < g_trip_seen_count; i++)
        if (g_trip_seen[i] == address)
            return;
    if (g_trip_seen_count == TRIPWIRE_TARGETS_MAX) {
        if (!g_trip_full_noted)
            fprintf(stderr, "[rvlax] tripwire: more than %u distinct targets, the rest are counted but not listed\n",
                    TRIPWIRE_TARGETS_MAX);
        g_trip_full_noted = true;
        return;
    }
    g_trip_seen[g_trip_seen_count++] = address;
    u32 caller_offset = 0;
    const char* caller = sym_map_lookup(g_map, cpu->lr, &caller_offset);
    fprintf(stderr, "[rvlax] tripwire: call into the audio library at %08x %s+0x%x from %08x %s+0x%x\n", address,
            name ? name : "?", offset, cpu->lr, caller ? caller : "?", caller_offset);
}

typedef struct GuardSlot {
    u8* before;
    u32 function;
    u32 voice;
} GuardSlot;

static GuardSlot g_guard_slots[GUARD_DEPTH_MAX];
static u32 g_array_size;

/**
 * Returns the host pointer of size bytes at a guest address, or NULL. The whole range [address, address + size) must
 * lie in one mapping of guest RAM (MEM1 or MEM2): the pointer is used for all size bytes. A size of 0, a size above
 * ARRAY_BYTES_MAX (the voice array limit of the layout loader) and a size above a RAM region are refused before the
 * mapping lookup, whose own size check wraps for such sizes.
 */
static u8* ram_range(CPUState* cpu, u32 address, u32 size) {
    if (!size || size > ARRAY_BYTES_MAX || size > cpu->ram_size || (cpu->exram && size > cpu->exram_size))
        return NULL;
    return get_ram_ptr(cpu, address, size, NULL);
}

/** Returns the host pointer of the voice array, all g_array_size bytes in one mapping, or NULL. */
static const u8* array_bytes(CPUState* cpu) {
    return ram_range(cpu, g_rx.layout.array_base, g_array_size);
}

/**
 * Compares the voice array with the copy taken when a pure function was entered; reports a write outside its voice.
 * When the array is not wholly mapped the call is counted as not checked. The depth decrement is also made by the
 * sweep at the next entry; it is kept so that the depth is exact between calls.
 */
static void guard_exit(CPUState* cpu, void* context) {
    GuardSlot* slot = (GuardSlot*)context;
    const u8* now = array_bytes(cpu);
    if (!now) {
        g_guard_skipped++;
        if (g_guard_depth)
            g_guard_depth--;
        return;
    }
    u32 own = 0;
    u32 own_end = 0;
    u32 index = 0;
    if (rvlax_index_of_voice_address(&g_rx, slot->voice, &index)) {
        own = index * g_rx.layout.stride;
        own_end = own + g_rx.layout.stride;
    }
    for (u32 i = 0; i < g_array_size; i++) {
        if ((i >= own && i < own_end) || now[i] == slot->before[i])
            continue;
        g_guard_violations++;
        g_guard_last_function = slot->function;
        bool seen = false;
        for (u32 k = 0; k < g_guard_reported_count; k++)
            seen = seen || g_guard_reported[k] == slot->function;
        if (!seen && g_guard_reported_count < TRIPWIRE_TARGETS_MAX) {
            g_guard_reported[g_guard_reported_count++] = slot->function;
            u32 offset = 0;
            const char* name = sym_map_lookup(g_map, slot->function, &offset);
            fprintf(stderr, "[rvlax] purity guard: %08x %s changed voice-array byte +0x%x outside its voice %08x\n",
                    slot->function, name ? name : "?", i, slot->voice);
        }
        break;
    }
    if (g_guard_depth)
        g_guard_depth--;
}

/**
 * Filter on a function the descriptor lists as pure: copies the voice array, lets the function run and compares at
 * return. A call whose array is not wholly in one mapping at entry or at return is counted as not checked.
 */
static bool guard_enter(CPUState* cpu) {
    g_guard_calls++;
    while (g_guard_depth && !hooks_return_pending(&g_guard_slots[g_guard_depth - 1u]))
        g_guard_depth--;
    if (g_guard_depth >= GUARD_DEPTH_MAX) {
        g_guard_skipped++;
        return false;
    }
    GuardSlot* slot = &g_guard_slots[g_guard_depth];
    const u8* before = array_bytes(cpu);
    if (!before) {
        g_guard_skipped++;
        return false;
    }
    memcpy(slot->before, before, g_array_size);
    slot->function = cpu->pc;
    slot->voice = hook_arg(cpu, 0);
    if (hooks_after(cpu, guard_exit, slot))
        g_guard_depth++;
    else
        g_guard_skipped++;
    return false;
}

/** Records a name that stays unhooked and why, for the report. */
static void note_unhooked(const char* name) {
    if (g_unhooked_count < RVLAX_NAMES_MAX)
        snprintf(g_unhooked[g_unhooked_count++], RVLAX_NAME_MAX, "%s", name);
}

/** Registers every binding whose name is in the map; the descriptor has already been checked to list them all. */
static bool register_bindings(const SymMap* map) {
    for (size_t i = 0; i < BINDING_COUNT; i++) {
        const char* name = g_bindings[i].name;
        if (!find_entry(map, name)) {
            note_unhooked(name);
        } else if (!hooks_register(map, name, g_bindings[i].fn)) {
            fprintf(stderr, "[rvlax] %s could not be hooked\n", name);
            return false;
        }
    }
    return true;
}

/** Puts the purity guard on every function the descriptor lists as pure; false when a guard cannot be set. */
static bool install_guards(CPUState* cpu, const SymMap* map, const RvlaxLayout* layout) {
    g_array_size = layout->stride * layout->count;
    (void)cpu;
    for (u32 i = 0; i < GUARD_DEPTH_MAX; i++) {
        free(g_guard_slots[i].before);
        g_guard_slots[i].before = (u8*)malloc(g_array_size);
        if (!g_guard_slots[i].before)
            return false;
    }
    g_guard_depth = 0;
    for (u32 i = 0; i < layout->pure_name_count; i++) {
        if (!find_entry(map, layout->pure_names[i]))
            fprintf(stderr, "[rvlax] pure name %s is not in the map\n", layout->pure_names[i]);
        else if (!hooks_filter(map, layout->pure_names[i], guard_enter))
            return false;
    }
    for (u32 i = 0; i < layout->pure_address_count; i++)
        if (!hooks_filter_at(layout->pure_addresses[i], "pure", guard_enter))
            return false;
    return true;
}

/** Returns true when the whole voice array lies in one mapping of guest RAM. */
static bool array_in_ram(CPUState* cpu, const RvlaxLayout* layout) {
    return ram_range(cpu, layout->array_base, layout->stride * layout->count) != NULL;
}

/**
 * Returns true when the whole output reservation at address lies in MEM1 through one of the two windows the RAM lookup
 * maps: the cached one at 0x80000000 or the uncached one at 0xC0000000. Any other top bits are refused.
 */
static bool reservation_in_mem1(u32 address) {
    const u32 window = address & ~ADDRESS_PHYSICAL_MASK;
    const u32 physical = address & ADDRESS_PHYSICAL_MASK;
    if (window != 0x80000000u && window != 0xC0000000u)
        return false;
    return physical < MEM1_SIZE && RVLAX_RESERVE_BYTES <= MEM1_SIZE - physical;
}

/** Maps the THAWMERE_RVLAX_POISON setting to core flags. */
static u32 poison_from_env(void) {
    const char* value = getenv("THAWMERE_RVLAX_POISON");
    if (!value || !*value)
        return RVLAX_POISON_NONE;
    if (strcmp(value, "links") == 0)
        return RVLAX_POISON_LINKS;
    if (strcmp(value, "internal") == 0)
        return RVLAX_POISON_INTERNAL;
    if (strcmp(value, "all") == 0)
        return RVLAX_POISON_LINKS | RVLAX_POISON_INTERNAL;
    fprintf(stderr, "[rvlax] THAWMERE_RVLAX_POISON=%s ignored (links, internal or all)\n", value);
    return RVLAX_POISON_NONE;
}

/** Does the work of rvlax_hooks_init; output_base 0 asks boot_reserve for the guest memory. */
static bool init_with(CPUState* cpu, const SymMap* map, const char* layout_path, u32 output_base) {
    g_active = false;
    const char* enable = getenv("THAWMERE_RVLAX");
    if (!enable || strcmp(enable, "1") != 0)
        return false;
    char* text = read_text(layout_path);
    if (!text) {
        fprintf(stderr, "[rvlax] cannot read the layout descriptor %s, native audio library off\n", layout_path);
        return false;
    }
    RvlaxLayout layout;
    char error[200] = "";
    const bool parsed = rvlax_layout_parse(text, &layout, error, sizeof(error));
    free(text);
    if (!parsed) {
        fprintf(stderr, "[rvlax] %s: %s, native audio library off\n", layout_path, error);
        return false;
    }
    for (size_t i = 0; i < sizeof(g_required) / sizeof(g_required[0]); i++) {
        if (!find_entry(map, g_required[i])) {
            fprintf(stderr, "[rvlax] %s is not in the map, native audio library off\n", g_required[i]);
            return false;
        }
    }
    for (u32 i = 0; i < layout.verified_count; i++) {
        if (!find_entry(map, layout.verified_names[i])) {
            fprintf(stderr, "[rvlax] verified name %s is not in the map, native audio library off\n",
                    layout.verified_names[i]);
            return false;
        }
    }
    for (size_t i = 0; i < BINDING_COUNT; i++) {
        const SymMapEntry* entry = find_entry(map, g_bindings[i].name);
        if (!entry)
            continue;
        if (!is_verified(&layout, g_bindings[i].name)) {
            fprintf(stderr, "[rvlax] %s is in the map but not listed as verified, native audio library off\n",
                    g_bindings[i].name);
            return false;
        }
        if (hooks_has_handler(entry->address)) {
            fprintf(stderr, "[rvlax] %s already has a handler, native audio library off\n", g_bindings[i].name);
            return false;
        }
    }
    if (!sym_map_address_of(map, "ax_dma_callback")) {
        fprintf(stderr, "[rvlax] the AI DMA callback slot is not in the map, native audio library off\n");
        return false;
    }
    const u32 ai_register = sym_map_address_of(map, "AIRegisterDMACallback");
    const u32 ai_init = sym_map_address_of(map, "AIInitDMA");
    const u32 ai_start = sym_map_address_of(map, "AIStartDMA");
    const u32 ai_stop = sym_map_address_of(map, "AIStopDMA");
    if (!ai_register || !ai_init || !ai_start || !ai_stop) {
        fprintf(stderr, "[rvlax] an AI DMA function is not in the map, native audio library off\n");
        return false;
    }
    const SymMapEntry* first = find_entry(map, layout.range_first);
    const SymMapEntry* last = find_entry(map, layout.range_last);
    if (!first || !last || first->address > last->address) {
        fprintf(stderr,
                "[rvlax] the range names %s and %s do not bound a code range in the map, native audio library off\n",
                layout.range_first, layout.range_last);
        return false;
    }
    if (!array_in_ram(cpu, &layout)) {
        fprintf(stderr, "[rvlax] the voice array is not in guest RAM, native audio library off\n");
        return false;
    }
    const u32 reserved = output_base ? output_base : boot_reserve(cpu, RESERVE_BYTES);
    if (!reserved) {
        fprintf(stderr, "[rvlax] no room in the MEM1 arena for the output buffers, native audio library off\n");
        return false;
    }
    if (!reservation_in_mem1(reserved)) {
        fprintf(stderr, "[rvlax] the output buffers at %08x are not in MEM1, native audio library off\n", reserved);
        return false;
    }
    const RvlaxGuest guest = {cpu,          guest_invoke, guest_store16,     guest_store32,
                              guest_load16, guest_load32, guest_read16_block};
    const RvlaxWiring wiring = {ai_register, ai_init, ai_start, ai_stop, sym_map_address_of(map, "__AXOutAiCallback"),
                                reserved};
    rvlax_attach(&g_rx, &guest, &layout, &wiring);
    g_poison = poison_from_env();
    rvlax_set_poison(&g_rx, g_poison);
    g_map = map;
    g_unhooked_count = 0;
    g_trip_seen_count = 0;
    g_trip_full_noted = false;
    g_trip_total = 0;
    g_guard_calls = g_guard_skipped = g_guard_violations = 0;
    g_guard_last_function = 0;
    g_guard_reported_count = 0;
    if (!register_bindings(map) || !install_guards(cpu, map, &layout)) {
        fprintf(stderr, "[rvlax] hooks could not be set up after the checks passed, refusing to run\n");
        exit(1);
    }
    g_range_lo = first->address;
    g_range_hi = last->address + (last->size ? last->size : 4u);
    hooks_set_range_watch(g_range_lo, g_range_hi, tripwire);
    g_active = true;
    printf("rvlax: native audio library on, %u voices, library range %08x-%08x, %u names absent from the build, output "
           "buffers at %08x, poison %s\n",
           layout.count, g_range_lo, g_range_hi, g_unhooked_count, reserved,
           g_poison == RVLAX_POISON_NONE       ? "none"
           : g_poison == RVLAX_POISON_LINKS    ? "links"
           : g_poison == RVLAX_POISON_INTERNAL ? "internal"
                                               : "links and internal");
    return true;
}

bool rvlax_hooks_init(CPUState* cpu, const SymMap* map, const char* layout_path) {
    return init_with(cpu, map, layout_path, 0);
}

bool rvlax_hooks_init_at(CPUState* cpu, const SymMap* map, const char* layout_path, u32 output_base) {
    return init_with(cpu, map, layout_path, output_base);
}

u64 rvlax_hooks_guard_skipped(void) {
    return g_guard_skipped;
}

u32 rvlax_hooks_guard_last_function(void) {
    return g_guard_last_function;
}

void rvlax_hooks_guard_counts(u64* calls, u64* violations) {
    *calls = g_guard_calls;
    *violations = g_guard_violations;
}

u64 rvlax_hooks_tripwire_count(void) {
    return g_trip_total;
}

bool rvlax_active(void) {
    return g_active;
}

void rvlax_hooks_report(void) {
    if (!g_active)
        return;
    rvlax_report(&g_rx);
    printf("rvlax tripwire: %" PRIu64 " calls into the library range, %u distinct targets reported\n", g_trip_total,
           g_trip_seen_count);
    printf("rvlax guard   : %" PRIu64 " pure calls checked, %" PRIu64 " not checked (depth), %" PRIu64 " violations\n",
           g_guard_calls - g_guard_skipped, g_guard_skipped, g_guard_violations);
    if (g_unhooked_count) {
        printf("rvlax names absent from the build:");
        for (u32 i = 0; i < g_unhooked_count; i++)
            printf(" %s", g_unhooked[i]);
        printf("\n");
    }
}
