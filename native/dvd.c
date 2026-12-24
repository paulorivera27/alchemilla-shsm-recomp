// SPDX-License-Identifier: GPL-3.0-or-later
// The drive information values (DRIVE_*) are those of Dolphin's Source/Core/Core/HW/DVD/DVDInterface.cpp
// (Copyright 2008 Dolphin Emulator Project, GPL-2.0-or-later).
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64

#include "dvd.h"

#include "events.h"
#include "hooks.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BOOT_DOL_OFFSET 0x420u
#define BOOT_FST_OFFSET 0x424u
#define BOOT_MIN_SIZE 0x440u
#define DISC_BI2_OFFSET 0x440u
#define DISC_APPLOADER_OFFSET 0x2440u
#define FST_ENTRY_SIZE 12u

#define BLOCK_COMMAND 0x08u
#define BLOCK_STATE 0x0Cu
#define BLOCK_OFFSET 0x10u
#define BLOCK_LENGTH 0x14u
#define BLOCK_ADDR 0x18u
#define BLOCK_CURR_TRANSFER 0x1Cu
#define BLOCK_TRANSFERRED 0x20u
#define BLOCK_CALLBACK 0x28u

#define DVD_COMMAND_READ 1u
#define DVD_COMMAND_INQUIRY 14u
#define DVD_INQUIRY_SIZE 0x20u
#define DRIVE_REVISION_DEVICE 0x00000002u
#define DRIVE_RELEASE_DATE 0x20060526u
#define DRIVE_VERSION 0x41000000u
#define DVD_STATE_END 0u
#define DVD_STATE_FATAL 0xFFFFFFFFu
#define DVD_DEVICE_OK 1u

#define QUEUE_RECORD_MAX 32u
#define NO_REGION 0xFFFFFFFFu
#define READ_FILE_MAX 0x04000000u

typedef struct DiscRegion {
    u64 offset;
    u64 size;
    char* path;
} DiscRegion;

typedef struct QueueRecord {
    u32 command;
    u32 caller;
} QueueRecord;

static DiscRegion* g_regions;
static u32 g_region_count;

static u64 g_reads;
static u64 g_read_bytes;
static u64 g_read_misses;
static QueueRecord g_queue[QUEUE_RECORD_MAX];
static u32 g_queue_count;
static u64 g_queue_total;

static bool g_log_reads;
static FILE* g_open_file;
static u32 g_open_region = NO_REGION;

static char* copy_string(const char* s) {
    const size_t n = strlen(s) + 1u;
    char* out = (char*)malloc(n);
    if (out)
        memcpy(out, s, n);
    return out;
}

/** Reads a whole non-empty file into a malloc'd buffer, or returns NULL. */
static u8* read_file(const char* path, u32* out_size) {
    FILE* f = fopen(path, "rb");
    if (!f)
        return NULL;
    u8* data = NULL;
    if (fseeko(f, 0, SEEK_END) == 0) {
        const off_t size = ftello(f);
        if (size > 0 && size <= (off_t)READ_FILE_MAX && fseeko(f, 0, SEEK_SET) == 0)
            data = (u8*)malloc((size_t)size);
        if (data && fread(data, 1, (size_t)size, f) != (size_t)size) {
            free(data);
            data = NULL;
        }
        if (data)
            *out_size = (u32)size;
    }
    fclose(f);
    return data;
}

static u64 file_size(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f)
        return 0;
    const off_t size = fseeko(f, 0, SEEK_END) == 0 ? ftello(f) : 0;
    fclose(f);
    return size > 0 ? (u64)size : 0;
}

static char* join(const char* a, const char* b) {
    const size_t n = strlen(a) + strlen(b) + 2u;
    char* s = (char*)malloc(n);
    if (s)
        snprintf(s, n, "%s/%s", a, b);
    return s;
}

/** Adds a disc region backed by path, taking ownership of it. Empty files hold no data and are skipped. */
static void add_region(u64 offset, u64 size, char* path) {
    if (!size || !path) {
        free(path);
        return;
    }
    DiscRegion* grown = (DiscRegion*)realloc(g_regions, (g_region_count + 1u) * sizeof(*g_regions));
    if (!grown) {
        fprintf(stderr, "error: out of memory adding a disc region\n");
        free(path);
        return;
    }
    g_regions = grown;
    g_regions[g_region_count].offset = offset;
    g_regions[g_region_count].size = size;
    g_regions[g_region_count].path = path;
    g_region_count++;
}

/**
 * Makes the sorted regions disjoint. Files that share disc bytes hold the same data there, so a region inside an
 * earlier one is dropped and a region that runs into the next one is cut short where the next begins.
 */
static void resolve_overlaps(void) {
    u32 kept = 0;
    for (u32 i = 0; i < g_region_count; i++) {
        DiscRegion* previous = kept ? &g_regions[kept - 1u] : NULL;
        const DiscRegion* r = &g_regions[i];
        if (previous && r->offset + r->size <= previous->offset + previous->size) {
            free(r->path);
            continue;
        }
        if (previous && previous->offset + previous->size > r->offset)
            previous->size = r->offset - previous->offset;
        if (previous && !previous->size) {
            free(previous->path);
            kept--;
        }
        g_regions[kept++] = *r;
    }
    g_region_count = kept;
}

static int region_compare(const void* lhs, const void* rhs) {
    const DiscRegion* a = (const DiscRegion*)lhs;
    const DiscRegion* b = (const DiscRegion*)rhs;
    return a->offset < b->offset ? -1 : a->offset > b->offset ? 1 : 0;
}

/** Adds one region per file in the disc file system table, whose file offsets are stored shifted right by 2. */
static void index_fst(const u8* fst, u32 fst_size, const char* files_dir) {
    const u32 total = read_be32(fst + 8);
    if (!total || (u64)total * FST_ENTRY_SIZE > fst_size)
        return;
    const char* names = (const char*)fst + total * FST_ENTRY_SIZE;
    u32* dir_end = (u32*)calloc(total + 1u, sizeof(u32));
    char** dir_path = (char**)calloc(total + 1u, sizeof(char*));
    if (!dir_end || !dir_path) {
        fprintf(stderr, "error: out of memory indexing the file system table (%u entries)\n", total);
        free(dir_end);
        free(dir_path);
        return;
    }
    u32 depth = 0;
    dir_end[0] = total;
    dir_path[0] = copy_string(files_dir);
    for (u32 i = 1; i < total && dir_path[depth]; i++) {
        while (depth > 0 && i >= dir_end[depth]) {
            free(dir_path[depth]);
            depth--;
        }
        const u8* e = fst + i * FST_ENTRY_SIZE;
        const u32 name_offset = read_be32(e) & 0x00FFFFFFu;
        const u64 name_at = (u64)total * FST_ENTRY_SIZE + name_offset;
        if (name_at >= fst_size || !memchr(names + name_offset, 0, fst_size - name_at))
            break;
        char* path = join(dir_path[depth], names + name_offset);
        if (e[0]) {
            depth++;
            dir_end[depth] = read_be32(e + 8);
            dir_path[depth] = path;
        } else {
            add_region((u64)read_be32(e + 4) << 2, read_be32(e + 8), path);
        }
    }
    while (depth > 0)
        free(dir_path[depth--]);
    free(dir_path[0]);
    free(dir_path);
    free(dir_end);
}

bool dvd_init(const char* game_dir) {
    char* sys_dir = join(game_dir, "sys");
    char* files_dir = join(game_dir, "files");
    char* boot_path = sys_dir ? join(sys_dir, "boot.bin") : NULL;
    char* fst_path = sys_dir ? join(sys_dir, "fst.bin") : NULL;

    u32 boot_size = 0;
    u32 fst_size = 0;
    u8* boot = boot_path ? read_file(boot_path, &boot_size) : NULL;
    u8* fst = fst_path ? read_file(fst_path, &fst_size) : NULL;
    const bool ok = files_dir && boot && fst && boot_size >= BOOT_MIN_SIZE && fst_size >= FST_ENTRY_SIZE;
    if (!ok) {
        fprintf(stderr, "error: cannot read sys/boot.bin and sys/fst.bin under %s\n", game_dir);
    } else {
        add_region(0, boot_size, copy_string(boot_path));
        char* bi2 = join(sys_dir, "bi2.bin");
        add_region(DISC_BI2_OFFSET, bi2 ? file_size(bi2) : 0, bi2);
        char* apploader = join(sys_dir, "apploader.img");
        add_region(DISC_APPLOADER_OFFSET, apploader ? file_size(apploader) : 0, apploader);
        char* dol = join(sys_dir, "main.dol");
        add_region((u64)read_be32(boot + BOOT_DOL_OFFSET) << 2, dol ? file_size(dol) : 0, dol);
        add_region((u64)read_be32(boot + BOOT_FST_OFFSET) << 2, fst_size, copy_string(fst_path));
        index_fst(fst, fst_size, files_dir);
        qsort(g_regions, g_region_count, sizeof(*g_regions), region_compare);
        resolve_overlaps();
        printf("disc: %u regions indexed from %s\n", g_region_count, game_dir);
    }
    free(boot);
    free(fst);
    free(boot_path);
    free(fst_path);
    free(files_dir);
    free(sys_dir);
    return ok;
}

/** Returns the index of the first region that starts after the disc offset, or the region count. */
static u32 first_region_after(u64 offset) {
    u32 lo = 0;
    u32 hi = g_region_count;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo) / 2u;
        if (g_regions[mid].offset <= offset)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

/** Copies length bytes from within a region's file into dst. Returns false when the file cannot be read. */
static bool read_region(u32 index, u64 within, u8* dst, u32 length) {
    const DiscRegion* r = &g_regions[index];
    if (index != g_open_region) {
        if (g_open_file)
            fclose(g_open_file);
        g_open_file = fopen(r->path, "rb");
        g_open_region = g_open_file ? index : NO_REGION;
    }
    if (g_log_reads)
        fprintf(stderr, "[dvd] %s +0x%" PRIx64 " len 0x%x\n", r->path, within, length);
    if (!g_open_file || fseeko(g_open_file, (off_t)within, SEEK_SET) != 0 ||
        fread(dst, 1, length, g_open_file) != length) {
        fprintf(stderr, "[dvd] cannot read %s\n", r->path);
        return false;
    }
    return true;
}

bool dvd_read(u64 offset, u8* dst, u32 length) {
    bool ok = true;
    bool any = !length;
    memset(dst, 0, length);
    while (length) {
        const u32 after = first_region_after(offset);
        const DiscRegion* r = after ? &g_regions[after - 1u] : NULL;
        u64 chunk;
        if (r && offset < r->offset + r->size) {
            chunk = r->offset + r->size - offset;
            if (chunk > length)
                chunk = length;
            any = true;
            if (!read_region(after - 1u, offset - r->offset, dst, (u32)chunk)) {
                memset(dst, 0, (size_t)chunk);
                ok = false;
            }
        } else if (after < g_region_count && g_regions[after].offset - offset < length) {
            chunk = g_regions[after].offset - offset;
        } else {
            chunk = length;
        }
        offset += chunk;
        dst += chunk;
        length -= (u32)chunk;
    }
    return ok && any;
}

/** Fills a command block as the library does, marks it finished and queues its callback. */
static void complete_block(CPUState* cpu, u32 block, u32 command, u32 addr, u32 length, u32 offset, u32 callback,
                           bool ok) {
    mem_write32(cpu, block + BLOCK_COMMAND, command);
    mem_write32(cpu, block + BLOCK_ADDR, addr);
    mem_write32(cpu, block + BLOCK_LENGTH, length);
    mem_write32(cpu, block + BLOCK_OFFSET, offset);
    mem_write32(cpu, block + BLOCK_CALLBACK, callback);
    mem_write32(cpu, block + BLOCK_CURR_TRANSFER, ok ? length : 0);
    mem_write32(cpu, block + BLOCK_TRANSFERRED, ok ? length : 0);
    mem_write32(cpu, block + BLOCK_STATE, ok ? DVD_STATE_END : DVD_STATE_FATAL);
    const u32 args[2] = {ok ? length : DVD_STATE_FATAL, block};
    events_post(callback, args, 2);
}

/** DVDReadAbsAsyncPrio(DVDCommandBlock* block, void* addr, s32 length, s32 offset, DVDCBCallback cb, s32 prio). */
static void dvd_read_abs_async_prio(CPUState* cpu) {
    const u32 block = hook_arg(cpu, 0);
    const u32 addr = hook_arg(cpu, 1);
    const u32 length = hook_arg(cpu, 2);
    const u32 offset = hook_arg(cpu, 3);

    bool ok = false;
    u8* dst = guest_range(cpu, addr, length);
    if (dst)
        ok = dvd_read((u64)offset << 2, dst, length);
    else
        fprintf(stderr, "[dvd] read target %08x+%x is outside guest memory\n", addr, length);
    if (g_log_reads)
        fprintf(stderr, "[dvd]   -> %08x\n", addr);
    g_reads++;
    if (ok)
        g_read_bytes += length;
    else
        g_read_misses++;
    complete_block(cpu, block, DVD_COMMAND_READ, addr, length, offset, hook_arg(cpu, 4), ok);
    hook_return(cpu, 1);
}

/** DVDInquiryAsync(DVDCommandBlock* block, DVDDriveInfo* info, DVDCBCallback cb). */
static void dvd_inquiry_async(CPUState* cpu) {
    const u32 block = hook_arg(cpu, 0);
    const u32 info = hook_arg(cpu, 1);
    for (u32 i = 0; i < DVD_INQUIRY_SIZE; i += 4u)
        mem_write32(cpu, info + i, 0);
    mem_write32(cpu, info, DRIVE_REVISION_DEVICE);
    mem_write32(cpu, info + 4u, DRIVE_RELEASE_DATE);
    mem_write32(cpu, info + 8u, DRIVE_VERSION);
    complete_block(cpu, block, DVD_COMMAND_INQUIRY, info, DVD_INQUIRY_SIZE, 0, hook_arg(cpu, 2), true);
    hook_return(cpu, 1);
}

/** DVDLowInit: there is no drive to open. */
static void dvd_low_init(CPUState* cpu) {
    hook_return(cpu, 0);
}

/** __DVDCheckDevice: the disc is always accepted. */
static void dvd_check_device(CPUState* cpu) {
    hook_return(cpu, DVD_DEVICE_OK);
}

/** Records a command the library queued for its own drive state machine. */
static void observe_queue_push(CPUState* cpu) {
    g_queue_total++;
    if (g_queue_count >= QUEUE_RECORD_MAX)
        return;
    QueueRecord* r = &g_queue[g_queue_count++];
    r->command = mem_read32(cpu, hook_arg(cpu, 1) + BLOCK_COMMAND);
    r->caller = cpu->lr;
}

void dvd_hooks_init(const SymMap* map) {
    g_log_reads = getenv("THAWMERE_DVD") != NULL;
    hooks_register(map, "DVDLowInit", dvd_low_init);
    hooks_register(map, "DVDReadAbsAsyncPrio", dvd_read_abs_async_prio);
    hooks_register(map, "DVDInquiryAsync", dvd_inquiry_async);
    hooks_register(map, "__DVDCheckDevice", dvd_check_device);
    hooks_observe(map, "__DVDPushWaitingQueue", observe_queue_push);
}

void dvd_read_totals(u64* reads, u64* bytes) {
    *reads = g_reads;
    *bytes = g_read_bytes;
}

void dvd_report(const SymMap* map) {
    printf("\ndisc reads    : %" PRIu64 " (%" PRIu64 " bytes, %" PRIu64 " failed)\n", g_reads, g_read_bytes,
           g_read_misses);
    if (!g_queue_total)
        return;
    printf("disc commands left to the library's drive queue: %" PRIu64 "\n", g_queue_total);
    for (u32 i = 0; i < g_queue_count; i++) {
        const char* name = sym_map_lookup(map, g_queue[i].caller, NULL);
        printf("  command %u from %08x %s\n", g_queue[i].command, g_queue[i].caller, name ? name : "");
    }
}

void dvd_shutdown(void) {
    if (g_open_file)
        fclose(g_open_file);
    g_open_file = NULL;
    g_open_region = NO_REGION;
    for (u32 i = 0; i < g_region_count; i++)
        free(g_regions[i].path);
    free(g_regions);
    g_regions = NULL;
    g_region_count = 0;
}
