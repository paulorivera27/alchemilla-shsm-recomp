// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_GXFIFO_H
#define ALCHEMILLA_GXFIFO_H

#include "core/cpu.h"
#include "state_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Receives the bytes of one store to the write-gather pipe, most significant byte first. */
typedef void (*GxFifoSink)(void* user, const u8* data, u32 size);

/**
 * Turns the write-gather pipe and the PI FIFO registers on. While off (the default) gxfifo_write and gxfifo_read
 * handle nothing, so those accesses stay unknown device accesses. While on, pipe stores are passed to the sink and
 * written in 32-byte bursts at the PI write pointer, which advances and wraps at the FIFO end as the hardware does.
 * Until a FIFO end has been set, no burst is written to memory. A write of the write pointer keeps the partial burst.
 * The sink gets every pipe store, also while the FIFO points somewhere other than where it started.
 */
void gxfifo_enable(GxFifoSink sink, void* user);

/**
 * Leaves the PI FIFO registers alone from now on (their accesses stay unknown device accesses) and writes no burst to
 * memory; pipe stores still reach the sink and are counted. For the by-name mode, whose native FIFO functions own the
 * FIFO state.
 */
void gxfifo_sink_only(void);

/** Handles a write to the write-gather pipe or the PI FIFO registers. Returns false for other addresses or when off. */
bool gxfifo_write(CPUState* cpu, u32 ea, u64 value, u8 size);

/** Stores a PI FIFO register value into out. Returns false for other addresses or when off. */
bool gxfifo_read(u32 ea, u8 size, u64* out);

/** Returns how many times the FIFO base or end register was changed after its first write. */
u64 gxfifo_redirects(void);

/** Returns the number of bytes stored to the write-gather pipe. */
u64 gxfifo_bytes(void);

/** Saves or loads the FIFO registers, the unfinished burst and the pipe byte count. */
void gxfifo_state(StateIo* io);

#ifdef __cplusplus
}
#endif

#endif
