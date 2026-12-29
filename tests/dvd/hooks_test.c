// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Unit tests for the native disc functions the game calls, on a synthetic disc with a folder in it. */
#define _POSIX_C_SOURCE 200809L

#include "dvd.h"
#include "events.h"
#include "hooks.h"
#include "test_sym.h"
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CALLER 0x80100800u
#define CALLBACK 0x80100900u
#define STACK 0x80300000u
#define BLOCK 0x80200000u
#define TARGET 0x80210000u
#define OUTSIDE 0x70000000u
#define FILE_OFFSET 0x10000u
#define LOST_OFFSET 0x20000u
#define LAST_OFFSET 0x30000u
#define FILE_SIZE 0x40u
#define STATE_END 0u
#define STATE_FATAL 0xFFFFFFFFu

enum { LOW_INIT, READ, INQUIRY, CHECK_DEVICE, PUSH_QUEUE, NAME_COUNT };

static const char* const g_names[NAME_COUNT] = {"DVDLowInit", "DVDReadAbsAsyncPrio", "DVDInquiryAsync",
                                                "__DVDCheckDevice", "__DVDPushWaitingQueue"};
static const char* const g_files[] = {"sys/boot.bin", "sys/fst.bin", "files/sub/in.bin", "files/last.bin"};
static const char* const g_folders[] = {"files/sub", "files", "sys"};

static char g_root[] = "/tmp/alchemilla-dvd-hooks-XXXXXX";
static CPUState g_cpu;
static u32 g_calls;
static u32 g_result;
static u32 g_block;

/** Stands for the game's callback. */
static bool record_call(CPUState* cpu, u32 fn, const u32* args, u32 argc) {
    (void)cpu;
    g_calls += fn == CALLBACK && argc == 2u;
    g_result = args[0];
    g_block = args[1];
    return true;
}

static u32 address_of(int index) {
    return 0x80100000u + 0x10u * (u32)index;
}

/** Calls the function at index with up to five arguments; returns whether a replacement ran and came back. */
static bool call(int index, u32 a0, u32 a1, u32 a2, u32 a3, u32 a4) {
    const u32 args[5] = {a0, a1, a2, a3, a4};
    g_cpu.lr = CALLER;
    g_cpu.pc = 0;
    g_cpu.gpr[1] = STACK;
    for (u32 i = 0; i < 5u; i++)
        g_cpu.gpr[3u + i] = args[i];
    return hooks_dispatch(&g_cpu, address_of(index)) && g_cpu.pc == CALLER;
}

/** Runs the queued callbacks and returns how many there were. */
static u32 deliver(void) {
    g_calls = 0;
    g_cpu.msr |= PPC_MSR_EE;
    events_deliver(&g_cpu);
    return g_calls;
}

static void write_file(const char* name, const u8* data, size_t size) {
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", g_root, name);
    FILE* f = fopen(path, "wb");
    if (!f || fwrite(data, 1, size, f) != size)
        exit(2);
    fclose(f);
}

/** Fills in one entry of the file table. */
static void entry(u8* fst, u32 index, bool folder, u32 name, u32 second, u32 third) {
    write_be32(fst + 12u * index, name | (folder ? 0x01000000u : 0));
    write_be32(fst + 12u * index + 4u, second);
    write_be32(fst + 12u * index + 8u, third);
}

/** Writes a disc with a file in a folder, a file that is missing there and a file after the folder. */
static void make_disc(void) {
    char path[4096];
    for (int i = 2; i >= 0; i--) {
        snprintf(path, sizeof(path), "%s/%s", g_root, g_folders[i]);
        if (mkdir(path, 0700) != 0)
            exit(2);
    }
    u8 boot[0x440] = {0};
    write_be32(boot + 0x424, 0x9000u >> 2);
    write_file(g_files[0], boot, sizeof(boot));
    static const char names[] = "sub\0in.bin\0lost.bin\0last.bin";
    u8 fst[60 + sizeof(names)] = {0};
    entry(fst, 0, true, 0, 0, 5);
    entry(fst, 1, true, 0, 0, 4);
    entry(fst, 2, false, 4, FILE_OFFSET >> 2, FILE_SIZE);
    entry(fst, 3, false, 11, LOST_OFFSET >> 2, FILE_SIZE);
    entry(fst, 4, false, 20, LAST_OFFSET >> 2, FILE_SIZE);
    memcpy(fst + 60, names, sizeof(names));
    write_file(g_files[1], fst, sizeof(fst));
    u8 data[FILE_SIZE];
    memset(data, 0xA1, sizeof(data));
    write_file(g_files[2], data, sizeof(data));
    memset(data, 0xB2, sizeof(data));
    write_file(g_files[3], data, sizeof(data));
}

/** Checks a block after a read, and the callback it queued. */
static void check_read(u32 target, u32 offset, bool good, const char* what) {
    check(call(READ, BLOCK, target, FILE_SIZE, offset >> 2, CALLBACK) && g_cpu.gpr[3] == 1u, what);
    check(mem_read32(&g_cpu, BLOCK + 0x08u) == 1u, "the block holds the read command");
    check(mem_read32(&g_cpu, BLOCK + 0x0Cu) == (good ? STATE_END : STATE_FATAL), "the block holds the state");
    check(mem_read32(&g_cpu, BLOCK + 0x10u) == offset >> 2, "the block holds the offset");
    check(mem_read32(&g_cpu, BLOCK + 0x14u) == FILE_SIZE, "the block holds the length");
    check(mem_read32(&g_cpu, BLOCK + 0x18u) == target, "the block holds the target");
    check(mem_read32(&g_cpu, BLOCK + 0x20u) == (good ? FILE_SIZE : 0), "the block holds the size read");
    check(deliver() == 1u && g_block == BLOCK && g_result == (good ? FILE_SIZE : STATE_FATAL),
          "the callback gets the result and the block");
}

int main(void) {
    if (!cpu_init(&g_cpu) || !mkdtemp(g_root))
        return 2;
    make_disc();
    SymMap map = {0};
    map.capacity = NAME_COUNT;
    map.entries = (SymMapEntry*)calloc(NAME_COUNT, sizeof(SymMapEntry));
    if (!map.entries)
        return 2;
    for (int i = 0; i < NAME_COUNT; i++)
        test_sym_add(&map, address_of(i), 0x10, g_names[i]);
    events_set_runner(record_call);
    hooks_init(&map);
    dvd_hooks_init(&map);
    check(!dvd_init("/nonexistent"), "a folder without a disc is refused");
    check(dvd_init(g_root), "the synthetic disc is indexed");

    check(call(LOW_INIT, 0, 0, 0, 0, 0), "the drive is not set up by the game");
    check(call(CHECK_DEVICE, 0, 0, 0, 0, 0) && g_cpu.gpr[3] == 1u, "the drive is there");

    check_read(TARGET, FILE_OFFSET, true, "a file in a folder is read");
    check(g_cpu.ram[TARGET - 0x80000000u] == 0xA1 && g_cpu.ram[TARGET - 0x80000000u + FILE_SIZE - 1u] == 0xA1,
          "its bytes are in guest memory");
    check_read(TARGET, LAST_OFFSET, true, "a file after the folder is read");
    check(g_cpu.ram[TARGET - 0x80000000u] == 0xB2, "its bytes are in guest memory");
    check_read(TARGET, LOST_OFFSET, false, "a read of a missing file returns");
    check(g_cpu.ram[TARGET - 0x80000000u] == 0, "a missing file leaves zeros");
    check_read(OUTSIDE, FILE_OFFSET, false, "a read to a bad address returns");
    u64 reads = 0, bytes = 0;
    dvd_read_totals(&reads, &bytes);
    check(reads == 4u && bytes == 2u * FILE_SIZE, "every read is counted, and the bytes of the good ones");

    check(call(INQUIRY, BLOCK, TARGET, CALLBACK, 0, 0) && g_cpu.gpr[3] == 1u, "an inquiry returns");
    check(mem_read32(&g_cpu, BLOCK + 0x08u) == 14u && mem_read32(&g_cpu, BLOCK + 0x0Cu) == STATE_END,
          "the block holds the finished inquiry");
    check(mem_read32(&g_cpu, TARGET + 4u) != 0 && mem_read32(&g_cpu, TARGET + 0x1Cu) == 0,
          "the drive information is filled in");
    check(deliver() == 1u && g_result == 0x20u && g_block == BLOCK, "its callback gets the size and the block");

    mem_write32(&g_cpu, BLOCK + 0x08u, 7u);
    check(!call(PUSH_QUEUE, 0, BLOCK, 0, 0, 0), "a command for the drive queue goes on to the game's own code");
    dvd_report(&map);

    dvd_shutdown();
    char path[4096];
    for (size_t i = 0; i < 4u; i++) {
        snprintf(path, sizeof(path), "%s/%s", g_root, g_files[i]);
        unlink(path);
    }
    for (size_t i = 0; i < 3u; i++) {
        snprintf(path, sizeof(path), "%s/%s", g_root, g_folders[i]);
        rmdir(path);
    }
    rmdir(g_root);
    sym_map_free(&map);
    cpu_free(&g_cpu);
    return test_finish("dvd hooks test: passed");
}
