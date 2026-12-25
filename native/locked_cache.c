// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from the locked cache of the chainbound project at 081d55b (same author, GPL-3.0-or-later).
#include "locked_cache.h"

#include "state_io.h"

#include <stdio.h>
#include <string.h>

#define LC_BASE 0xE0000000u
#define LC_SIZE 0x4000u
#define LC_BLOCK 32u
#define LC_BLOCKS_MAX 128u

#define SPR_DMAU 922u
#define SPR_DMAL 923u

#define DMAU_LEN_HIGH 0x1Fu
#define DMAL_LOAD 0x10u
#define DMAL_LEN_LOW_SHIFT 2u
#define DMAL_LEN_LOW 0x3u
#define DMAL_TRIGGER 0x02u
#define DMA_ADDRESS_MASK 0xFFFFFFE0u
#define PHYSICAL_MASK 0x1FFFFFFFu
#define CACHED_BASE 0x80000000u
#define DROPS_REPORTED_MAX 8u

static u8 g_cache[LC_SIZE];
static u32 g_dmau;
static u32 g_dmal;
static u32 g_drops;
static LockedCacheBarrierFn g_write_barrier;

/** Reports a transfer that was clipped or not carried out, for the first few occurrences. */
static void report_limit(const char* why, u32 memory, u32 cache, u32 bytes) {
    g_drops++;
    if (g_drops <= DROPS_REPORTED_MAX)
        fprintf(stderr, "[locked-cache] transfer limited (%s): memory %08x cache %08x bytes %u\n", why, memory, cache,
                bytes);
    if (g_drops == DROPS_REPORTED_MAX)
        fprintf(stderr, "[locked-cache] further limited transfers are not reported\n");
}

static bool contains(u32 ea, u8 size) {
    return ea >= LC_BASE && ea - LC_BASE <= LC_SIZE - size;
}

bool locked_cache_read(u32 ea, u8 size, u64* out) {
    if (!contains(ea, size))
        return false;
    u64 value = 0;
    for (u32 i = 0; i < size; i++)
        value = (value << 8) | g_cache[ea - LC_BASE + i];
    *out = value;
    return true;
}

bool locked_cache_write(u32 ea, u64 value, u8 size) {
    if (!contains(ea, size))
        return false;
    for (u32 i = 0; i < size; i++)
        g_cache[ea - LC_BASE + i] = (u8)(value >> ((size - 1u - i) * 8u));
    return true;
}

void locked_cache_set_write_barrier(LockedCacheBarrierFn fn) {
    g_write_barrier = fn;
}

/** Copies whole 32-byte blocks between guest memory and the locked cache in the direction DMAL selects. */
static void transfer(CPUState* cpu) {
    const u32 memory = ((g_dmau & DMA_ADDRESS_MASK) & PHYSICAL_MASK) | CACHED_BASE;
    const u32 cache = (g_dmal & DMA_ADDRESS_MASK) - LC_BASE;
    u32 blocks = ((g_dmau & DMAU_LEN_HIGH) << 2) | ((g_dmal >> DMAL_LEN_LOW_SHIFT) & DMAL_LEN_LOW);
    if (!blocks)
        blocks = LC_BLOCKS_MAX;
    u32 bytes = blocks * LC_BLOCK;
    if (cache >= LC_SIZE) {
        report_limit("cache address outside the window", memory, cache, bytes);
        return;
    }
    if (bytes > LC_SIZE - cache) {
        report_limit("length clipped to the window", memory, cache, bytes);
        bytes = LC_SIZE - cache;
    }
    u8* ram = get_ram_ptr(cpu, memory, bytes, NULL);
    if (!ram) {
        report_limit("memory range outside RAM", memory, cache, bytes);
        return;
    }
    if (g_dmal & DMAL_LOAD) {
        memcpy(g_cache + cache, ram, bytes);
        return;
    }
    if (g_write_barrier)
        g_write_barrier();
    memcpy(ram, g_cache + cache, bytes);
    for (u32 offset = 0; offset < bytes; offset += LC_BLOCK)
        clear_matching_reservation(cpu, memory + offset);
}

bool locked_cache_spr_write(CPUState* cpu, u16 spr, u32 value) {
    if (spr == SPR_DMAU) {
        g_dmau = value;
        return true;
    }
    if (spr != SPR_DMAL)
        return false;
    g_dmal = value;
    if (g_dmal & DMAL_TRIGGER)
        transfer(cpu);
    g_dmal &= ~DMAL_TRIGGER;
    return true;
}

bool locked_cache_spr_read(u16 spr, u32* out) {
    if (spr == SPR_DMAU) {
        *out = g_dmau;
        return true;
    }
    if (spr == SPR_DMAL) {
        *out = g_dmal;
        return true;
    }
    return false;
}

void locked_cache_state(StateIo* io) {
    state_begin(io, "locked-cache", 1);
    STATE_VALUE(io, g_cache);
    STATE_VALUE(io, g_dmau);
    STATE_VALUE(io, g_dmal);
    state_end(io);
}
