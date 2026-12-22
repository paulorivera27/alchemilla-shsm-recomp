// SPDX-License-Identifier: GPL-3.0-or-later
#include "gxfifo.h"
#include "test_util.h"

#include <stdio.h>
#include <string.h>

#define WGPIPE 0xCC008000u
#define PI_FIFO_BASE 0xCC00300Cu
#define PI_FIFO_END 0xCC003010u
#define PI_FIFO_WPTR 0xCC003014u
#define PI_OTHER 0xCC003018u
#define WRAP 0x20000000u
#define FIFO_PHYS 0x00100000u
#define FIFO_VIRT 0x80100000u

static u8 g_seen[512];
static u32 g_seen_size;

static void sink(void* user, const u8* data, u32 size) {
    (void)user;
    if (g_seen_size + size <= sizeof(g_seen))
        memcpy(g_seen + g_seen_size, data, size);
    g_seen_size += size;
}

/** Stores words 32-bit values to the pipe, counting up from first. */
static void burst(CPUState* cpu, u32 first, u32 words) {
    for (u32 i = 0; i < words; i++)
        gxfifo_write(cpu, WGPIPE, first + i, 4);
}

/** Returns a PI FIFO register, or all ones when the read is refused. */
static u64 reg(u32 ea) {
    u64 value = 0;
    return gxfifo_read(ea, 4, &value) ? value : ~0ull;
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    u64 value = 0;

    check(!gxfifo_write(&cpu, WGPIPE, 1, 4), "a pipe store is refused while off");
    check(!gxfifo_write(&cpu, PI_FIFO_BASE, FIFO_PHYS, 4), "a register write is refused while off");
    check(!gxfifo_read(PI_FIFO_WPTR, 4, &value), "a register read is refused while off");

    gxfifo_enable(sink, NULL);
    mem_write32(&cpu, 0x80000000u, 0xCAFEF00Du);
    burst(&cpu, 0x11111111u, 8);
    check(g_seen_size == 32u, "the sink gets stores made before the FIFO is set up");
    check(mem_read32(&cpu, 0x80000000u) == 0xCAFEF00Du, "no burst is written before the FIFO is set up");

    g_seen_size = 0;
    check(gxfifo_write(&cpu, PI_FIFO_BASE, FIFO_PHYS, 4), "the base register is taken");
    check(gxfifo_write(&cpu, PI_FIFO_END, FIFO_PHYS + 32u, 4), "the end register is taken");
    check(gxfifo_write(&cpu, PI_FIFO_WPTR, FIFO_PHYS, 4), "the write pointer is taken");
    check(!gxfifo_write(&cpu, PI_OTHER, 1, 4), "another register is refused");
    check(reg(PI_FIFO_BASE) == FIFO_PHYS && reg(PI_FIFO_END) == FIFO_PHYS + 32u, "base and end read back");

    check(gxfifo_write(&cpu, WGPIPE, 0x61u, 1), "a byte store is taken");
    check(gxfifo_write(&cpu, WGPIPE, 0x1234u, 2), "a halfword store is taken");
    check(g_seen_size == 3u && g_seen[0] == 0x61u && g_seen[1] == 0x12u && g_seen[2] == 0x34u,
          "the sink gets the bytes most significant first");
    check(mem_read8(&cpu, FIFO_VIRT) == 0u, "a partial burst stays out of memory");

    gxfifo_write(&cpu, PI_FIFO_WPTR, FIFO_PHYS, 4);
    burst(&cpu, 0x01000000u, 7);
    check(gxfifo_write(&cpu, WGPIPE, 0xAAu, 1), "the last byte of the burst is taken");
    check(mem_read32(&cpu, FIFO_VIRT) == 0x61123401u,
          "a write of the write pointer keeps the partial burst, which is written once full");
    check(reg(PI_FIFO_WPTR) == FIFO_PHYS + 32u, "the pointer advances by one burst without wrapping");

    burst(&cpu, 0x02000000u, 8);
    check(mem_read32(&cpu, FIFO_VIRT + 32u) == 0x02000000u, "the burst at the end is written there");
    check(reg(PI_FIFO_WPTR) == (FIFO_PHYS | WRAP), "the pointer returns to the base with the wrap bit");

    gxfifo_write(&cpu, PI_FIFO_WPTR, FIFO_PHYS + 31u, 4);
    check(reg(PI_FIFO_WPTR) == FIFO_PHYS, "a write pointer is aligned down and clears the wrap bit");
    gxfifo_write(&cpu, PI_FIFO_WPTR, 0xC0000000u | WRAP | FIFO_PHYS, 4);
    check(reg(PI_FIFO_WPTR) == (FIFO_PHYS | WRAP), "the wrap bit is read from a write and high bits are dropped");

    check(gxfifo_bytes() == 32u + 3u + 29u + 32u, "every stored byte is counted");

    check(gxfifo_redirects() == 0, "the first base and end are not redirects");
    gxfifo_write(&cpu, PI_FIFO_BASE, FIFO_PHYS, 4);
    gxfifo_write(&cpu, PI_FIFO_END, FIFO_PHYS + 32u, 4);
    check(gxfifo_redirects() == 0, "the same base and end again are not redirects");
    gxfifo_write(&cpu, PI_FIFO_BASE, FIFO_PHYS + 64u, 4);
    gxfifo_write(&cpu, PI_FIFO_END, FIFO_PHYS + 96u, 4);
    check(gxfifo_redirects() == 2u, "a new base and a new end are counted");

    while (gxfifo_bytes() % 32u)
        gxfifo_write(&cpu, WGPIPE, 0, 1);
    gxfifo_write(&cpu, PI_FIFO_BASE, FIFO_PHYS, 4);
    gxfifo_write(&cpu, PI_FIFO_END, FIFO_PHYS + 64u, 4);
    gxfifo_write(&cpu, PI_FIFO_WPTR, FIFO_PHYS, 4);
    burst(&cpu, 0x03000000u, 7);
    g_seen_size = 0;
    check(gxfifo_write(&cpu, WGPIPE, 0x1122334455667788ull, 8), "a doubleword store is taken");
    check(g_seen_size == 8u && g_seen[0] == 0x11u && g_seen[3] == 0x44u && g_seen[4] == 0x55u && g_seen[7] == 0x88u,
          "the sink gets a doubleword most significant first");
    check(mem_read32(&cpu, FIFO_VIRT + 28u) == 0x11223344u, "a store across a burst end completes the first burst");
    burst(&cpu, 0x04000000u, 7);
    check(mem_read32(&cpu, FIFO_VIRT + 32u) == 0x55667788u && mem_read32(&cpu, FIFO_VIRT + 36u) == 0x04000000u,
          "the rest of that store starts the next burst");

    cpu_free(&cpu);
    return test_finish("gxfifo test passed");
}
