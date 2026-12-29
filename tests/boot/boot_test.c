// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Unit tests for the state of guest memory before the game starts, on synthetic system files. */
#define _POSIX_C_SOURCE 200809L

#include "boot.h"
#include "ios_info.h"
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MEM1_BASE 0x80000000u
#define MEM1_END 0x81800000u
#define HEADER_SIZE 0x440u
#define BI2_SIZE 0x2000u
#define FST_SIZE 0x1234u
#define TMD_SIZE 0x200u
#define TMD_IOS_OFFSET 0x18Bu
#define IOS_NUMBER 36u
#define FST_ADDRESS ((MEM1_END - FST_SIZE) & ~0x1Fu)
#define BI2_ADDRESS (FST_ADDRESS - BI2_SIZE)
#define TEXT_ADDRESS 0x80004000u
#define TEXT_SIZE 0x1000u

static const char* const g_files[] = {"sys/boot.bin", "sys/bi2.bin", "sys/fst.bin", "tmd.bin"};

static char g_root[] = "/tmp/alchemilla-boot-test-XXXXXX";
static CPUState g_cpu;

/** Writes size bytes of the given value under the root, with the byte at `at` set to `byte`. */
static void write_file(const char* name, size_t size, u8 value, size_t at, u8 byte) {
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", g_root, name);
    u8* data = (u8*)malloc(size);
    FILE* f = fopen(path, "wb");
    if (!data || !f)
        exit(2);
    memset(data, value, size);
    data[at] = byte;
    if (fwrite(data, 1, size, f) != size)
        exit(2);
    fclose(f);
    free(data);
}

/** Writes the four system files. */
static void make_files(void) {
    write_file(g_files[0], HEADER_SIZE, 'T', 5, 'X');
    write_file(g_files[1], BI2_SIZE, 0x22, 0, 0x23);
    write_file(g_files[2], FST_SIZE, 0x33, 0, 0x34);
    write_file(g_files[3], TMD_SIZE, 0, TMD_IOS_OFFSET, IOS_NUMBER);
}

/** An executable with one text section and a bss that ends at bss_end. */
static DolLayout layout_to(u32 bss_end) {
    DolLayout layout = {0};
    layout.text_address[0] = TEXT_ADDRESS;
    layout.text_size[0] = TEXT_SIZE;
    layout.bss_address = TEXT_ADDRESS + TEXT_SIZE;
    layout.bss_size = bss_end - layout.bss_address;
    return layout;
}

/** Sets guest memory up for an executable that ends at end. */
static bool setup(u32 end, BootInfo* info) {
    const DolLayout layout = layout_to(end);
    return boot_setup(&g_cpu, g_root, &layout, info);
}

static u32 word(u32 address) {
    return read_be32(g_cpu.ram + (address - MEM1_BASE));
}

/** Checks what a good start leaves in guest memory. */
static void test_memory(void) {
    BootInfo info;
    check(setup(0x80100000u, &info), "guest memory is set up");
    check(strcmp(info.disc_id, "TTTTTX") == 0, "the disc ID is the start of the header");
    check(info.ios == IOS_NUMBER, "the IOS number is the title's");
    check(info.fst_address == FST_ADDRESS && info.fst_size == FST_SIZE, "the file table is at the end of MEM1");
    check(info.bi2_address == BI2_ADDRESS, "BI2 is below the file table");
    check(g_cpu.ram[0] == 'T' && g_cpu.ram[5] == 'X' && g_cpu.ram[0x1F] == 'T', "the disc header is at the start");
    check(g_cpu.ram[FST_ADDRESS - MEM1_BASE] == 0x34 && g_cpu.ram[FST_ADDRESS + FST_SIZE - 1u - MEM1_BASE] == 0x33,
          "the whole file table is copied");
    check(g_cpu.ram[BI2_ADDRESS - MEM1_BASE] == 0x23 && g_cpu.ram[BI2_ADDRESS + BI2_SIZE - 1u - MEM1_BASE] == 0x22,
          "the whole of BI2 is copied");
    check(word(0x80000038u) == FST_ADDRESS && word(0x8000003Cu) == FST_SIZE, "the globals give the file table");
    check(word(0x800000F4u) == BI2_ADDRESS, "the globals give BI2");
    check(word(0x80000034u) == BI2_ADDRESS && word(0x80003110u) == BI2_ADDRESS, "the MEM1 arena ends at BI2");
    check(word(0x80000028u) == MEM1_END - MEM1_BASE, "the globals give the size of MEM1");
    const IosInfo* ios = ios_info_find(IOS_NUMBER);
    check(ios && word(0x80003140u) == ios->version && word(0x80003188u) == ios->version &&
              word(0x80003144u) == ios->date,
          "the globals give the IOS version and date");
    check(ios && word(0x80003134u) == ios->mem2_end && word(0x80003130u) == word(0x80003128u),
          "the MEM2 arena ends where the IOS area starts");
    check(word(0x80003180u) == 0x54545454u, "the globals give the game code");
}

/** Checks the memory taken off the top of the arena. */
static void test_reserve(void) {
    BootInfo info;
    check(setup(BI2_ADDRESS - 0x1000u, &info), "a large executable is set up");
    const u32 first = boot_reserve(&g_cpu, 0x21u);
    check(first == BI2_ADDRESS - 0x40u, "a reservation is below the arena's end and aligned to 32 bytes");
    check(word(0x80000034u) == first && word(0x80003110u) == first, "the arena ends below it");
    check(boot_reserve(&g_cpu, 0x20u) == first - 0x20u, "the next one is below the first");
    check(boot_reserve(&g_cpu, 0x1000u) == 0, "one that would reach the executable is refused");
    check(boot_reserve(&g_cpu, 0x01800000u) == 0, "one of the size of MEM1 is refused");
    check(word(0x80000034u) == first - 0x20u, "a refused one leaves the arena as it was");
    check(boot_reserve(&g_cpu, 0xFA0u) == BI2_ADDRESS - 0x1000u, "the space down to the executable can be used");
}

/** Checks the starts that are refused. */
static void test_refused(void) {
    BootInfo info;
    check(setup(BI2_ADDRESS, &info), "an executable may end where BI2 starts");
    check(!setup(BI2_ADDRESS + 1u, &info), "one that reaches BI2 is refused");
    for (size_t i = 0; i < sizeof(g_files) / sizeof(g_files[0]); i++) {
        char path[4096];
        snprintf(path, sizeof(path), "%s/%s", g_root, g_files[i]);
        unlink(path);
        check(!setup(0x80100000u, &info), g_files[i]);
        make_files();
    }
    write_file(g_files[3], TMD_IOS_OFFSET, 0, 0, 0);
    check(!setup(0x80100000u, &info), "a short title file is refused");
    write_file(g_files[3], TMD_SIZE, 0, TMD_IOS_OFFSET, 3);
    check(!setup(0x80100000u, &info), "an unknown IOS number is refused");
    make_files();
    write_file(g_files[0], 0x1Fu, 'T', 0, 'T');
    check(!setup(0x80100000u, &info), "a short disc header is refused");
    make_files();
    write_file(g_files[1], BI2_SIZE + 1u, 0, 0, 0);
    check(!setup(0x80100000u, &info), "a BI2 that is too large is refused");
    make_files();
    check(setup(0x80100000u, &info), "the files are good again");
}

int main(void) {
    char path[4096];
    if (!cpu_init(&g_cpu) || !mkdtemp(g_root))
        return 2;
    snprintf(path, sizeof(path), "%s/sys", g_root);
    if (mkdir(path, 0700) != 0)
        return 2;
    make_files();
    test_memory();
    test_reserve();
    test_refused();
    check(!ios_info_find(0) && ios_info_find(257u), "an unknown IOS number has no entry and the last one has");
    for (size_t i = 0; i < sizeof(g_files) / sizeof(g_files[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", g_root, g_files[i]);
        unlink(path);
    }
    snprintf(path, sizeof(path), "%s/sys", g_root);
    rmdir(path);
    rmdir(g_root);
    cpu_free(&g_cpu);
    return test_finish("boot test: passed");
}
