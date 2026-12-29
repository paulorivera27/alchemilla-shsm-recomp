// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_BOOT_H
#define ALCHEMILLA_BOOT_H

#include "core/cpu.h"
#include "gxruntime/loader.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOOT_MEM2_SIZE 0x04000000u

typedef struct BootInfo {
    char disc_id[7];
    u32 ios;
    u32 fst_address;
    u32 fst_size;
    u32 bi2_address;
} BootInfo;

/**
 * Leaves guest memory as the console's loader does before it enters the game: the disc header, the BI2 block and
 * the file system table from game_dir/sys, the IOS number from game_dir/tmd.bin and the low-memory system
 * globals. layout is the loaded executable. Returns false when a file is missing or does not fit above it.
 */
bool boot_setup(CPUState* cpu, const char* game_dir, const DolLayout* layout, BootInfo* info);

/**
 * Takes size bytes off the top of the MEM1 arena for the runner's own use and returns their address, or 0 when
 * the arena is not set up or the bytes would reach the loaded executable. Call after boot_setup and before the game
 * runs.
 */
u32 boot_reserve(CPUState* cpu, u32 size);

#ifdef __cplusplus
}
#endif

#endif
