// SPDX-License-Identifier: GPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L

#include "boot.h"
#include "dvd.h"
#include "hooks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BOOT_SIZE 0x440u
#define FST_DISC_OFFSET 0x9000u
#define FIRST_OFFSET 0x10000u
#define FIRST_SIZE 0x100u
#define SECOND_OFFSET 0x10200u
#define SECOND_SIZE 0x80u
#define FIRST_BYTE 0xA1u
#define SECOND_BYTE 0xB2u
#define INSIDE_OFFSET 0x10040u
#define INSIDE_SIZE 0x20u
#define STRADDLE_OFFSET 0x10260u
#define STRADDLE_SIZE 0x40u
#define STRADDLE_BYTE 0xD4u
#define SAME_START_SIZE 0x10u
#define FILL_BYTE 0xEEu

static int g_failures;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

static void put32(u8* p, u32 value) {
    p[0] = (u8)(value >> 24);
    p[1] = (u8)(value >> 16);
    p[2] = (u8)(value >> 8);
    p[3] = (u8)value;
}

static void write_file(const char* dir, const char* name, const u8* data, size_t size) {
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE* f = fopen(path, "wb");
    if (!f || fwrite(data, 1, size, f) != size) {
        fprintf(stderr, "cannot write %s\n", path);
        exit(2);
    }
    fclose(f);
}

/** Returns true when every byte of the range has the given value. */
static bool all(const u8* p, size_t size, u8 value) {
    for (size_t i = 0; i < size; i++)
        if (p[i] != value)
            return false;
    return true;
}

/**
 * Writes a made-up disc: two files with a gap between them, a third that lies inside the first, a fourth that
 * starts inside the second and runs past its end, and a fifth that starts where the first does and is shorter.
 * Files that share disc bytes hold the same bytes there, as on a real disc.
 */
static void make_disc(const char* root) {
    char path[4096];
    snprintf(path, sizeof(path), "%s/sys", root);
    mkdir(path, 0700);
    snprintf(path, sizeof(path), "%s/files", root);
    mkdir(path, 0700);

    u8 boot[BOOT_SIZE] = {0};
    put32(boot + 0x424u, FST_DISC_OFFSET >> 2);
    write_file(root, "sys/boot.bin", boot, sizeof(boot));

    u8 fst[72 + 30] = {0};
    fst[0] = 1;
    put32(fst + 8, 6);
    put32(fst + 12, 0);
    put32(fst + 16, FIRST_OFFSET >> 2);
    put32(fst + 20, FIRST_SIZE);
    put32(fst + 24, 6);
    put32(fst + 28, SECOND_OFFSET >> 2);
    put32(fst + 32, SECOND_SIZE);
    put32(fst + 36, 12);
    put32(fst + 40, INSIDE_OFFSET >> 2);
    put32(fst + 44, INSIDE_SIZE);
    put32(fst + 48, 18);
    put32(fst + 52, STRADDLE_OFFSET >> 2);
    put32(fst + 56, STRADDLE_SIZE);
    put32(fst + 60, 24);
    put32(fst + 64, FIRST_OFFSET >> 2);
    put32(fst + 68, SAME_START_SIZE);
    memcpy(fst + 72, "a.bin\0b.bin\0c.bin\0d.bin\0e.bin", 30);
    write_file(root, "sys/fst.bin", fst, sizeof(fst));

    u8 data[FIRST_SIZE];
    memset(data, FIRST_BYTE, FIRST_SIZE);
    write_file(root, "files/a.bin", data, FIRST_SIZE);
    memset(data, SECOND_BYTE, SECOND_SIZE);
    write_file(root, "files/b.bin", data, SECOND_SIZE);
    memset(data, FIRST_BYTE, INSIDE_SIZE);
    write_file(root, "files/c.bin", data, INSIDE_SIZE);
    write_file(root, "files/e.bin", data, SAME_START_SIZE);
    memset(data, SECOND_BYTE, STRADDLE_SIZE);
    memset(data + (SECOND_OFFSET + SECOND_SIZE - STRADDLE_OFFSET), STRADDLE_BYTE,
           STRADDLE_OFFSET + STRADDLE_SIZE - (SECOND_OFFSET + SECOND_SIZE));
    write_file(root, "files/d.bin", data, STRADDLE_SIZE);
}

/** Checks the guest range helper the read hook uses, against a CPU with both RAM regions. */
static void test_guest_range(void) {
    CPUState cpu;
    if (!cpu_init(&cpu)) {
        fprintf(stderr, "cpu_init failed\n");
        exit(2);
    }
    cpu.exram = (u8*)calloc(1, BOOT_MEM2_SIZE);
    if (!cpu.exram) {
        fprintf(stderr, "cannot allocate MEM2\n");
        exit(2);
    }
    cpu.exram_size = BOOT_MEM2_SIZE;
    const u32 mem1 = cpu.ram_size;
    const u32 mem2 = cpu.exram_size;
    check(guest_range(&cpu, 0x80000000u, mem1) == cpu.ram, "all of MEM1 is one range");
    check(!guest_range(&cpu, 0x80000000u, mem1 + 1u), "one byte past MEM1 is refused");
    check(!guest_range(&cpu, 0x80000000u + mem1 - 4u, 8u), "a range running off the end of MEM1 is refused");
    check(!guest_range(&cpu, 0x80000000u, mem1 + 0x00800000u), "a size above MEM1 is refused");
    check(guest_range(&cpu, 0xC0000010u, 0x10u) == cpu.ram + 0x10u, "the uncached mirror maps to MEM1");
    check(guest_range(&cpu, 0x90000000u, mem2) == cpu.exram, "all of MEM2 is one range");
    check(!guest_range(&cpu, 0x90000000u, mem2 + 1u), "one byte past MEM2 is refused");
    check(!guest_range(&cpu, 0x90000000u + mem2 - 4u, 8u), "a range running off the end of MEM2 is refused");
    check(!guest_range(&cpu, 0x90000000u, 0x7FFFFFFFu), "a size above MEM2 is refused");
    check(guest_range(&cpu, 0xD0000020u, 0x10u) == cpu.exram + 0x20u, "the uncached mirror maps to MEM2");
    check(!guest_range(&cpu, 0x70000000u, 4u), "an unmapped address is refused");
    check(guest_range(&cpu, 0x80001000u, 0) == cpu.ram + 0x1000u, "a size of 0 needs only a mapped address");
    check(!guest_range(&cpu, 0x80000000u + mem1, 0), "the address just past MEM1 is refused, even for size 0");
    check(!guest_range(&cpu, 0x90000000u + mem2, 0), "the address just past MEM2 is refused, even for size 0");
    free(cpu.exram);
    cpu_free(&cpu);
}

int main(void) {
    test_guest_range();
    char root[] = "/tmp/thawmere-dvd-test-XXXXXX";
    if (!mkdtemp(root)) {
        perror("mkdtemp");
        return 2;
    }
    make_disc(root);
    check(dvd_init(root), "the made-up disc is indexed");

    u8 buffer[0x400];
    memset(buffer, FILL_BYTE, sizeof(buffer));
    check(dvd_read(FIRST_OFFSET + 0x10u, buffer, 0x20), "a read inside one file succeeds");
    check(all(buffer, 0x20, FIRST_BYTE), "a read inside one file returns its bytes");
    check(buffer[0x20] == FILL_BYTE, "a read does not write past its length");

    const u32 start = FIRST_OFFSET + FIRST_SIZE - 0x10u;
    const u32 gap = SECOND_OFFSET - (FIRST_OFFSET + FIRST_SIZE);
    memset(buffer, FILL_BYTE, sizeof(buffer));
    check(dvd_read(start, buffer, 0x10u + gap + 0x10u), "a read across two files succeeds");
    check(all(buffer, 0x10, FIRST_BYTE), "the first file's tail is returned");
    check(all(buffer + 0x10, gap, 0), "the gap between files reads as zero");
    check(all(buffer + 0x10 + gap, 0x10, SECOND_BYTE), "the second file's head is returned");

    memset(buffer, FILL_BYTE, sizeof(buffer));
    check(dvd_read(INSIDE_OFFSET - 0x10u, buffer, 0x40), "a read over a file inside another succeeds");
    check(all(buffer, 0x40, FIRST_BYTE), "a file inside another does not hide the outer file's bytes");

    memset(buffer, FILL_BYTE, sizeof(buffer));
    check(dvd_read(SECOND_OFFSET + SECOND_SIZE - 8u, buffer, 0x40), "a read running past the last file succeeds");
    check(all(buffer, 8, SECOND_BYTE), "bytes shared by two files are returned");
    check(all(buffer + 8, 0x20, STRADDLE_BYTE), "a file that starts inside another continues past its end");
    check(all(buffer + 0x28, 0x18, 0), "bytes past the last file read as zero");

    memset(buffer, FILL_BYTE, sizeof(buffer));
    check(!dvd_read(FIRST_OFFSET + FIRST_SIZE + 0x10u, buffer, 0x20), "a read holding no file data fails");
    check(all(buffer, 0x20, 0), "a failed read leaves zeros");
    check(!dvd_read(0x40000000ull, buffer, 0x20), "a read beyond the disc fails");
    check(dvd_read(FIRST_OFFSET, buffer, 0), "an empty read succeeds");
    check(dvd_read(0, buffer, 0x20), "the disc header is readable");
    memset(buffer, FILL_BYTE, sizeof(buffer));
    check(dvd_read(FIRST_OFFSET, buffer, FIRST_SIZE) && all(buffer, FIRST_SIZE, FIRST_BYTE),
          "a shorter file at the same start does not hide the longer one");
    check(dvd_read(FST_DISC_OFFSET, buffer, 0x10) && buffer[0] == 1 && buffer[11] == 6,
          "the file system table is readable");

    dvd_shutdown();
    char command[4200];
    snprintf(command, sizeof(command), "rm -rf '%s'", root);
    if (system(command) != 0)
        fprintf(stderr, "could not remove %s\n", root);
    printf("dvd read test: %s\n", g_failures ? "FAILED" : "passed");
    return g_failures ? 1 : 0;
}
