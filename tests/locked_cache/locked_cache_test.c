// SPDX-License-Identifier: GPL-3.0-or-later
#include "locked_cache.h"

#include <stdio.h>

#define LC_BASE 0xE0000000u
#define LC_SIZE 0x4000u
#define SPR_DMAU 922u
#define SPR_DMAL 923u
#define SPR_OTHER 100u
#define DMAL_LOAD 0x10u
#define DMAL_TRIGGER 0x02u
#define MEM_BASE 0x80100000u

static int g_failures;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

/** Starts a transfer of blocks 32-byte blocks between memory at MEM_BASE and the cache at offset. */
static void dma(CPUState* cpu, u32 offset, u32 blocks, bool load) {
    locked_cache_spr_write(cpu, SPR_DMAU, (MEM_BASE & 0x1FFFFFE0u) | ((blocks >> 2) & 0x1Fu));
    locked_cache_spr_write(cpu, SPR_DMAL,
                           (LC_BASE + offset) | (load ? DMAL_LOAD : 0u) | ((blocks & 3u) << 2) | DMAL_TRIGGER);
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    u64 value = 0;

    check(locked_cache_write(LC_BASE, 0x1122334455667788ull, 8), "an eight-byte write inside the cache is taken");
    check(locked_cache_read(LC_BASE, 8, &value) && value == 0x1122334455667788ull, "the eight-byte value reads back");
    check(locked_cache_read(LC_BASE + 1u, 2, &value) && value == 0x2233u, "a halfword inside it reads big-endian");
    check(locked_cache_write(LC_BASE + LC_SIZE - 4u, 0xAABBCCDDu, 4) &&
              locked_cache_read(LC_BASE + LC_SIZE - 4u, 4, &value) && value == 0xAABBCCDDu,
          "the last word of the cache is usable");
    check(!locked_cache_write(LC_BASE + LC_SIZE - 2u, 1, 4), "a write that crosses the end is refused");
    check(!locked_cache_read(LC_BASE + LC_SIZE, 1, &value), "a read at the end is refused");
    check(!locked_cache_read(LC_BASE - 1u, 1, &value), "a read below the cache is refused");
    check(!locked_cache_write(0xCC008000u, 1, 4), "a hardware address is refused");

    for (u32 i = 0; i < 128u; i++)
        mem_write8(&cpu, MEM_BASE + i, (u8)(i + 1u));
    dma(&cpu, 0x100, 2, true);
    check(locked_cache_read(LC_BASE + 0x100u, 1, &value) && value == 1u, "a load copies the first byte");
    check(locked_cache_read(LC_BASE + 0x100u + 63u, 1, &value) && value == 64u, "a load of two blocks copies 64 bytes");
    check(locked_cache_read(LC_BASE + 0x100u + 64u, 1, &value) && value == 0u,
          "a load of two blocks stops after 64 bytes");

    for (u32 i = 0; i < 32u; i++)
        locked_cache_write(LC_BASE + 0x200u + i, 0xE0u + i, 1);
    dma(&cpu, 0x200, 1, false);
    check(mem_read8(&cpu, MEM_BASE) == 0xE0u && mem_read8(&cpu, MEM_BASE + 31u) == 0xFFu, "a store copies to memory");
    check(mem_read8(&cpu, MEM_BASE + 32u) == 33u, "a store of one block leaves the next block alone");

    u32 reg = 0;
    check(locked_cache_spr_read(SPR_DMAL, &reg) && (reg & DMAL_TRIGGER) == 0, "the trigger bit reads back clear");
    check(locked_cache_spr_read(SPR_DMAU, &reg) && reg == (MEM_BASE & 0x1FFFFFE0u), "the upper register reads back");
    check(!locked_cache_spr_read(SPR_OTHER, &reg), "other registers are not claimed on read");
    check(!locked_cache_spr_write(&cpu, SPR_OTHER, 1), "other registers are not claimed on write");

    mem_write8(&cpu, MEM_BASE, 0x5A);
    locked_cache_spr_write(&cpu, SPR_DMAU, MEM_BASE & 0x1FFFFFE0u);
    locked_cache_spr_write(&cpu, SPR_DMAL, (LC_BASE + 0x300u) | DMAL_LOAD);
    check(locked_cache_read(LC_BASE + 0x300u, 1, &value) && value == 0u, "no transfer happens without the trigger bit");

    mem_write8(&cpu, MEM_BASE + 127u * 32u, 0x77);
    dma(&cpu, 0x0, 0, true);
    check(locked_cache_read(LC_BASE + 127u * 32u, 1, &value) && value == 0x77u, "a length of zero means 128 blocks");
    dma(&cpu, LC_SIZE - 32u, 8, true);
    check(locked_cache_read(LC_BASE + LC_SIZE - 32u, 1, &value) && value == 0x5Au,
          "a transfer past the end is clipped");

    for (u32 i = 0; i < 32u; i++)
        locked_cache_write(LC_BASE + LC_SIZE - 32u + i, 0xC0u, 1);
    dma(&cpu, LC_SIZE - 32u, 8, false);
    check(mem_read8(&cpu, MEM_BASE) == 0xC0u && mem_read8(&cpu, MEM_BASE + 31u) == 0xC0u,
          "a clipped store writes the part inside the window");
    check(mem_read8(&cpu, MEM_BASE + 32u) == 33u && mem_read8(&cpu, MEM_BASE + 255u) == 0u,
          "a clipped store leaves memory past the window alone");

    cpu.reserve_valid = true;
    cpu.reserve_addr = MEM_BASE + 8u;
    dma(&cpu, 0x200, 1, false);
    check(!cpu.reserve_valid, "a store into a reserved line clears the reservation");
    cpu.reserve_valid = true;
    cpu.reserve_addr = MEM_BASE + 64u;
    dma(&cpu, 0x200, 1, false);
    check(cpu.reserve_valid, "a store elsewhere keeps the reservation");
    cpu.reserve_valid = true;
    cpu.reserve_addr = MEM_BASE;
    dma(&cpu, 0x200, 1, true);
    check(cpu.reserve_valid, "a load does not touch the reservation");

    locked_cache_write(LC_BASE + 0x400u, 0xEEu, 1);
    locked_cache_spr_write(&cpu, SPR_DMAU, ((0x80000000u + cpu.ram_size - 32u) & 0x1FFFFFE0u) | 1u);
    locked_cache_spr_write(&cpu, SPR_DMAL, (LC_BASE + 0x400u) | DMAL_LOAD | DMAL_TRIGGER);
    check(locked_cache_read(LC_BASE + 0x400u, 1, &value) && value == 0xEEu,
          "a load whose memory range leaves RAM changes nothing");

    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("locked cache test: all checks passed\n");
    return 0;
}
