// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from the GX FIFO of the chainbound project at cc6ab72 (same author, GPL-3.0-or-later).
#include "gxfifo.h"

#include "state_io.h"

#include <string.h>

#define WGPIPE 0xCC008000u
#define WGPIPE_END 0xCC008008u
#define PI_FIFO_BASE 0xCC00300Cu
#define PI_FIFO_END 0xCC003010u
#define PI_FIFO_WPTR 0xCC003014u

#define FIFO_ADDRESS_MASK 0x1FFFFFE0u
#define FIFO_WRAP 0x20000000u
#define BURST 32u

static bool g_on;
static bool g_sink_only;
static GxFifoSink g_sink;
static void* g_user;
static u32 g_base;
static u32 g_end;
static u32 g_wptr;
static bool g_wrapped;
static bool g_base_set;
static bool g_end_set;
static u64 g_redirects;
static u8 g_burst[BURST];
static u32 g_burst_fill;
static u64 g_bytes;

void gxfifo_enable(GxFifoSink sink, void* user) {
    g_on = true;
    g_sink = sink;
    g_user = user;
}

/**
 * Writes the full burst at the write pointer, then moves the pointer on, wrapping to the base after the end. Memory is
 * left alone while no FIFO end has been set.
 */
static void flush_burst(CPUState* cpu) {
    u8* dst = g_end ? get_ram_ptr(cpu, g_wptr | 0x80000000u, BURST, NULL) : NULL;
    if (dst)
        memcpy(dst, g_burst, BURST);
    g_burst_fill = 0;
    if (g_end && g_wptr == g_end) {
        g_wptr = g_base;
        g_wrapped = true;
    } else {
        g_wptr += BURST;
    }
}

/** Appends one pipe store to the burst and passes it to the sink. */
static void push(CPUState* cpu, u64 value, u8 size) {
    u8 bytes[8];
    for (u32 i = 0; i < size; i++)
        bytes[i] = (u8)(value >> ((size - 1u - i) * 8u));
    if (g_sink)
        g_sink(g_user, bytes, size);
    g_bytes += size;
    if (g_sink_only)
        return;
    for (u32 i = 0; i < size; i++) {
        g_burst[g_burst_fill++] = bytes[i];
        if (g_burst_fill == BURST)
            flush_burst(cpu);
    }
}

void gxfifo_sink_only(void) {
    g_sink_only = true;
}

bool gxfifo_write(CPUState* cpu, u32 ea, u64 value, u8 size) {
    if (!g_on)
        return false;
    if (ea >= WGPIPE && ea < WGPIPE_END && size <= 8) {
        push(cpu, value, size);
        return true;
    }
    if (g_sink_only)
        return false;
    switch (ea) {
    case PI_FIFO_BASE:
        if (g_base_set && g_base != ((u32)value & FIFO_ADDRESS_MASK))
            g_redirects++;
        g_base_set = true;
        g_base = (u32)value & FIFO_ADDRESS_MASK;
        return true;
    case PI_FIFO_END:
        if (g_end_set && g_end != ((u32)value & FIFO_ADDRESS_MASK))
            g_redirects++;
        g_end_set = true;
        g_end = (u32)value & FIFO_ADDRESS_MASK;
        return true;
    case PI_FIFO_WPTR:
        g_wptr = (u32)value & FIFO_ADDRESS_MASK;
        g_wrapped = ((u32)value & FIFO_WRAP) != 0;
        return true;
    default:
        return false;
    }
}

bool gxfifo_read(u32 ea, u8 size, u64* out) {
    (void)size;
    if (!g_on || g_sink_only)
        return false;
    switch (ea) {
    case PI_FIFO_BASE:
        *out = g_base;
        return true;
    case PI_FIFO_END:
        *out = g_end;
        return true;
    case PI_FIFO_WPTR:
        *out = g_wptr | (g_wrapped ? FIFO_WRAP : 0u);
        return true;
    default:
        return false;
    }
}

u64 gxfifo_redirects(void) {
    return g_redirects;
}

u64 gxfifo_bytes(void) {
    return g_bytes;
}

void gxfifo_state(StateIo* io) {
    state_begin(io, "gx-fifo", 1);
    STATE_VALUE(io, g_base);
    STATE_VALUE(io, g_end);
    STATE_VALUE(io, g_wptr);
    STATE_VALUE(io, g_wrapped);
    STATE_VALUE(io, g_base_set);
    STATE_VALUE(io, g_end_set);
    STATE_VALUE(io, g_burst);
    STATE_VALUE(io, g_burst_fill);
    if (g_burst_fill >= BURST)
        state_fail(io);
    STATE_VALUE(io, g_bytes);
    state_end(io);
}
