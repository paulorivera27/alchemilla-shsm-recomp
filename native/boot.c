// SPDX-License-Identifier: GPL-3.0-or-later
// The low-memory field names and the order they are filled in follow src/boot.c of GXRuntime (GPL-3.0-or-later).
#include "boot.h"

#include "ios_info.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MEM1_BASE 0x80000000u
#define MEM1_SIZE 0x01800000u
#define MEM2_BASE 0x90000000u
#define MEM2_ARENA_LO (MEM2_BASE + 0x800u)
#define MEM2_IPC_SIZE 0x00020000u

#define DISC_HEADER_COPY 0x20u
#define BI2_SIZE 0x2000u
#define TMD_IOS_OFFSET 0x18Bu

#define LOMEM_BOOT_MAGIC 0x80000020u
#define LOMEM_BOOT_VERSION 0x80000024u
#define LOMEM_MEM_SIZE 0x80000028u
#define LOMEM_CONSOLE_TYPE 0x8000002Cu
#define LOMEM_ARENA_LO 0x80000030u
#define LOMEM_ARENA_HI 0x80000034u
#define LOMEM_FST 0x80000038u
#define LOMEM_FST_MAX 0x8000003Cu
#define LOMEM_VIDEO_MODE 0x800000CCu
#define LOMEM_SIM_MEM_SIZE 0x800000F0u
#define LOMEM_BI2 0x800000F4u
#define LOMEM_BUS_CLOCK 0x800000F8u
#define LOMEM_CPU_CLOCK 0x800000FCu
#define LOMEM_MEM1_SIZE 0x80003100u
#define LOMEM_MEM1_SIM_SIZE 0x80003104u
#define LOMEM_MEM1_END 0x80003108u
#define LOMEM_MEM1_ARENA_LO 0x8000310Cu
#define LOMEM_MEM1_ARENA_HI 0x80003110u
#define LOMEM_MEM2_SIZE 0x80003118u
#define LOMEM_MEM2_SIM_SIZE 0x8000311Cu
#define LOMEM_MEM2_END 0x80003120u
#define LOMEM_MEM2_ARENA_LO 0x80003124u
#define LOMEM_MEM2_ARENA_HI 0x80003128u
#define LOMEM_IPC_LO 0x80003130u
#define LOMEM_IPC_HI 0x80003134u
#define LOMEM_HOLLYWOOD_VERSION 0x80003138u
#define LOMEM_IOS_VERSION 0x80003140u
#define LOMEM_IOS_DATE 0x80003144u
#define LOMEM_GAME_ID 0x80003180u
#define LOMEM_APP_TYPE 0x80003184u
#define LOMEM_IOS_EXPECTED 0x80003188u

#define BOOT_MAGIC 0x0D15EA5Eu
#define CONSOLE_TYPE_RETAIL 0x00000023u
#define BUS_CLOCK_HZ 243000000u
#define CPU_CLOCK_HZ 729000000u
#define HOLLYWOOD_VERSION 0x00000011u
#define APP_TYPE_DISC 0x80000000u

static u32 g_image_end;

/** Returns the address just past the highest section or bss byte of the loaded executable. */
static u32 image_end(const DolLayout* layout) {
    u32 end = layout->bss_address + layout->bss_size;
    for (u32 i = 0; i < DOL_NUM_TEXT; i++)
        if (layout->text_size[i] && layout->text_address[i] + layout->text_size[i] > end)
            end = layout->text_address[i] + layout->text_size[i];
    for (u32 i = 0; i < DOL_NUM_DATA; i++)
        if (layout->data_size[i] && layout->data_address[i] + layout->data_size[i] > end)
            end = layout->data_address[i] + layout->data_size[i];
    return end;
}

static void put32(CPUState* cpu, u32 address, u32 value) {
    write_be32(cpu->ram + (address - MEM1_BASE), value);
}

/** Reads a whole file under dir into a malloc'd buffer, or returns NULL. */
static u8* read_file(const char* dir, const char* name, size_t* size) {
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE* file = fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "error: cannot open %s\n", path);
        return NULL;
    }
    fseek(file, 0, SEEK_END);
    const long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    u8* data = length > 0 ? (u8*)malloc((size_t)length) : NULL;
    if (data && fread(data, 1, (size_t)length, file) != (size_t)length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    if (!data)
        fprintf(stderr, "error: cannot read %s\n", path);
    *size = data ? (size_t)length : 0u;
    return data;
}

u32 boot_reserve(CPUState* cpu, u32 size) {
    const u32 arena_hi = read_be32(cpu->ram + (LOMEM_MEM1_ARENA_HI - MEM1_BASE));
    if (size >= MEM1_SIZE || arena_hi <= MEM1_BASE + size || arena_hi > MEM1_BASE + MEM1_SIZE)
        return 0;
    const u32 address = (arena_hi - size) & ~0x1Fu;
    if (!g_image_end || address < g_image_end)
        return 0;
    put32(cpu, LOMEM_ARENA_HI, address);
    put32(cpu, LOMEM_MEM1_ARENA_HI, address);
    return address;
}

bool boot_setup(CPUState* cpu, const char* game_dir, const DolLayout* layout, BootInfo* info) {
    memset(info, 0, sizeof(*info));
    const u32 executable_end = image_end(layout);
    size_t header_size = 0, bi2_size = 0, fst_size = 0, tmd_size = 0;
    u8* header = read_file(game_dir, "sys/boot.bin", &header_size);
    u8* bi2 = read_file(game_dir, "sys/bi2.bin", &bi2_size);
    u8* fst = read_file(game_dir, "sys/fst.bin", &fst_size);
    u8* tmd = read_file(game_dir, "tmd.bin", &tmd_size);
    const IosInfo* ios = tmd && tmd_size > TMD_IOS_OFFSET ? ios_info_find(tmd[TMD_IOS_OFFSET]) : NULL;
    if (tmd && tmd_size > TMD_IOS_OFFSET && !ios)
        fprintf(stderr, "error: the game asks for IOS%u, which is not in the table\n", tmd[TMD_IOS_OFFSET]);
    const bool ok = ios && header && bi2 && fst && tmd && header_size >= DISC_HEADER_COPY && bi2_size <= BI2_SIZE &&
                    fst_size < MEM1_SIZE / 2u && tmd_size > TMD_IOS_OFFSET && cpu->ram_size >= MEM1_SIZE &&
                    executable_end > MEM1_BASE &&
                    executable_end <= ((MEM1_BASE + MEM1_SIZE - (u32)fst_size) & ~0x1Fu) - BI2_SIZE;
    if (ok) {
        g_image_end = executable_end;
        memcpy(cpu->ram, header, DISC_HEADER_COPY);
        memcpy(info->disc_id, header, 6);
        info->ios = ios->number;
        info->fst_size = (u32)fst_size;
        info->fst_address = (MEM1_BASE + MEM1_SIZE - (u32)fst_size) & ~0x1Fu;
        info->bi2_address = info->fst_address - BI2_SIZE;
        memcpy(cpu->ram + (info->fst_address - MEM1_BASE), fst, fst_size);
        memcpy(cpu->ram + (info->bi2_address - MEM1_BASE), bi2, bi2_size);

        put32(cpu, LOMEM_BOOT_MAGIC, BOOT_MAGIC);
        put32(cpu, LOMEM_BOOT_VERSION, 1u);
        put32(cpu, LOMEM_MEM_SIZE, MEM1_SIZE);
        put32(cpu, LOMEM_CONSOLE_TYPE, CONSOLE_TYPE_RETAIL);
        put32(cpu, LOMEM_ARENA_LO, 0u);
        put32(cpu, LOMEM_ARENA_HI, info->bi2_address);
        put32(cpu, LOMEM_FST, info->fst_address);
        put32(cpu, LOMEM_FST_MAX, info->fst_size);
        put32(cpu, LOMEM_VIDEO_MODE, 0u);
        put32(cpu, LOMEM_SIM_MEM_SIZE, MEM1_SIZE);
        put32(cpu, LOMEM_BI2, info->bi2_address);
        put32(cpu, LOMEM_BUS_CLOCK, BUS_CLOCK_HZ);
        put32(cpu, LOMEM_CPU_CLOCK, CPU_CLOCK_HZ);
        put32(cpu, LOMEM_MEM1_SIZE, MEM1_SIZE);
        put32(cpu, LOMEM_MEM1_SIM_SIZE, MEM1_SIZE);
        put32(cpu, LOMEM_MEM1_END, MEM1_BASE + MEM1_SIZE);
        put32(cpu, LOMEM_MEM1_ARENA_LO, 0u);
        put32(cpu, LOMEM_MEM1_ARENA_HI, info->bi2_address);
        put32(cpu, LOMEM_MEM2_SIZE, BOOT_MEM2_SIZE);
        put32(cpu, LOMEM_MEM2_SIM_SIZE, BOOT_MEM2_SIZE);
        put32(cpu, LOMEM_MEM2_END, ios->mem2_end);
        put32(cpu, LOMEM_MEM2_ARENA_LO, MEM2_ARENA_LO);
        put32(cpu, LOMEM_MEM2_ARENA_HI, ios->mem2_end - MEM2_IPC_SIZE);
        put32(cpu, LOMEM_IPC_LO, ios->mem2_end - MEM2_IPC_SIZE);
        put32(cpu, LOMEM_IPC_HI, ios->mem2_end);
        put32(cpu, LOMEM_HOLLYWOOD_VERSION, HOLLYWOOD_VERSION);
        put32(cpu, LOMEM_IOS_VERSION, ios->version);
        put32(cpu, LOMEM_IOS_DATE, ios->date);
        put32(cpu, LOMEM_GAME_ID, read_be32(header));
        put32(cpu, LOMEM_APP_TYPE, APP_TYPE_DISC);
        put32(cpu, LOMEM_IOS_EXPECTED, ios->version);

        cpu->msr = PPC_MSR_FP | PPC_MSR_IR | PPC_MSR_DR | PPC_MSR_RI;
    } else if (header && bi2 && fst && tmd) {
        fprintf(stderr, "error: the system files under %s have unexpected sizes\n", game_dir);
    }
    free(header);
    free(bi2);
    free(fst);
    free(tmd);
    return ok;
}
