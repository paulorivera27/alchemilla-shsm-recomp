// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"
#include "hooks.h"
#include "sym_map.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_INIT_DSP 0x80100000u
#define FAKE_QUIT 0x80100100u
#define FAKE_FRAME_SLOT 0x80200100u
#define FAKE_POST_SLOT 0x80200104u
#define FAKE_DMA_SLOT 0x80200108u
#define FAKE_BEFORE 0x802000FCu
#define FAKE_AFTER 0x8020010Cu
#define FAKE_CALLER 0x80100400u
#define FAKE_STACK 0x80300000u
#define SENTINEL 0x12345678u

static int g_failures;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

static void add(SymMap* map, u32 address, const char* name) {
    SymMapEntry* e = &map->entries[map->count++];
    e->address = address;
    e->size = 4;
    snprintf(e->name, sizeof(e->name), "%s", name);
}

/** Calls the function at address with r3 set to a sentinel, returns whether a replacement handled the call. */
static bool call(CPUState* cpu, u32 address) {
    cpu->lr = FAKE_CALLER;
    cpu->gpr[1] = FAKE_STACK;
    cpu->gpr[3] = SENTINEL;
    return hooks_dispatch(cpu, address);
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    SymMap map = {0};
    map.capacity = 8;
    map.entries = (SymMapEntry*)calloc(map.capacity, sizeof(SymMapEntry));
    add(&map, FAKE_INIT_DSP, "__AXOutInitDSP");
    add(&map, FAKE_QUIT, "__AXOutQuit");
    add(&map, FAKE_FRAME_SLOT, "ax_frame_callback");
    add(&map, FAKE_POST_SLOT, "ax_post_frame_slot");
    add(&map, FAKE_DMA_SLOT, "ax_dma_callback");
    hooks_init(&map);
    audio_hooks_init(&map);
    mem_write32(&cpu, FAKE_FRAME_SLOT, SENTINEL);
    mem_write32(&cpu, FAKE_POST_SLOT, SENTINEL);
    mem_write32(&cpu, FAKE_DMA_SLOT, SENTINEL);
    mem_write32(&cpu, FAKE_BEFORE, SENTINEL);
    mem_write32(&cpu, FAKE_AFTER, SENTINEL);

    check(call(&cpu, FAKE_INIT_DSP), "__AXOutInitDSP is replaced");
    check(cpu.pc == FAKE_CALLER && cpu.gpr[3] == 0, "__AXOutInitDSP returns 0 to the caller");
    check(mem_read32(&cpu, FAKE_FRAME_SLOT) == SENTINEL && mem_read32(&cpu, FAKE_POST_SLOT) == SENTINEL &&
              mem_read32(&cpu, FAKE_DMA_SLOT) == SENTINEL,
          "__AXOutInitDSP leaves the callback slots alone");

    check(call(&cpu, FAKE_QUIT), "__AXOutQuit is replaced");
    check(cpu.pc == FAKE_CALLER && cpu.gpr[3] == 0, "__AXOutQuit returns 0 to the caller");
    check(mem_read32(&cpu, FAKE_FRAME_SLOT) == 0, "__AXOutQuit clears the frame callback slot");
    check(mem_read32(&cpu, FAKE_POST_SLOT) == 0, "__AXOutQuit clears the second slot");
    check(mem_read32(&cpu, FAKE_DMA_SLOT) == 0, "__AXOutQuit clears the AI DMA callback slot");
    check(mem_read32(&cpu, FAKE_BEFORE) == SENTINEL && mem_read32(&cpu, FAKE_AFTER) == SENTINEL,
          "__AXOutQuit touches no neighbouring word");

    static const char* const slot_names[] = {"ax_frame_callback", "ax_post_frame_slot", "ax_dma_callback"};
    static const u32 slot_addresses[] = {FAKE_FRAME_SLOT, FAKE_POST_SLOT, FAKE_DMA_SLOT};
    for (u32 missing = 0; missing < 3u; missing++) {
        SymMap bare = {0};
        bare.capacity = 8;
        bare.entries = (SymMapEntry*)calloc(bare.capacity, sizeof(SymMapEntry));
        add(&bare, FAKE_QUIT, "__AXOutQuit");
        add(&bare, FAKE_INIT_DSP, "__AXOutInitDSP");
        for (u32 i = 0; i < 3u; i++)
            if (i != missing)
                add(&bare, slot_addresses[i], slot_names[i]);
        hooks_init(&bare);
        audio_hooks_init(&bare);
        check(call(&cpu, FAKE_INIT_DSP), "__AXOutInitDSP is replaced even when a slot name is missing");
        check(!call(&cpu, FAKE_QUIT), "__AXOutQuit is not replaced when any one slot name is missing from the map");
        free(bare.entries);
    }

    free(map.entries);
    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("audio stand-in test: all checks passed\n");
    return 0;
}
