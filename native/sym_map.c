// SPDX-License-Identifier: GPL-3.0-or-later
#include "sym_map.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int entry_compare(const void* lhs, const void* rhs) {
    const SymMapEntry* a = (const SymMapEntry*)lhs;
    const SymMapEntry* b = (const SymMapEntry*)rhs;
    if (a->address < b->address)
        return -1;
    if (a->address > b->address)
        return 1;
    return 0;
}

static bool push(SymMap* map, u32 address, u32 size, const char* name) {
    if (map->count == map->capacity) {
        u32 capacity = map->capacity ? map->capacity * 2u : 1024u;
        SymMapEntry* grown = (SymMapEntry*)realloc(map->entries, capacity * sizeof(*grown));
        if (!grown)
            return false;
        map->entries = grown;
        map->capacity = capacity;
    }
    SymMapEntry* e = &map->entries[map->count++];
    e->address = address;
    e->size = size;
    snprintf(e->name, sizeof(e->name), "%s", name);
    return true;
}

bool sym_map_load(SymMap* map, const char* path) {
    memset(map, 0, sizeof(*map));
    return sym_map_append(map, path);
}

bool sym_map_append(SymMap* map, const char* path) {
    FILE* file = fopen(path, "r");
    if (!file)
        return false;
    char line[512];
    while (fgets(line, sizeof(line), file)) {
        if (line[0] == '#' || line[0] == '\n')
            continue;
        unsigned long address = 0;
        unsigned long size = 0;
        char name[96];
        if (sscanf(line, "%lx %lx %95s", &address, &size, name) != 3)
            continue;
        const bool remove = strcmp(name, "-") == 0;
        bool replaced = false;
        for (u32 i = 0; i < map->count; i++) {
            if (map->entries[i].address == (u32)address) {
                if (remove) {
                    map->entries[i] = map->entries[--map->count];
                } else {
                    map->entries[i].size = (u32)size;
                    snprintf(map->entries[i].name, sizeof(map->entries[i].name), "%s", name);
                }
                replaced = true;
                break;
            }
        }
        if (!replaced && !remove)
            push(map, (u32)address, (u32)size, name);
    }
    fclose(file);
    if (map->count)
        qsort(map->entries, map->count, sizeof(*map->entries), entry_compare);
    return true;
}

void sym_map_free(SymMap* map) {
    free(map->entries);
    memset(map, 0, sizeof(*map));
}

const char* sym_map_lookup(const SymMap* map, u32 address, u32* out_offset) {
    if (!map->count)
        return NULL;
    u32 lo = 0;
    u32 hi = map->count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2u;
        if (map->entries[mid].address <= address)
            lo = mid + 1u;
        else
            hi = mid;
    }
    if (lo == 0)
        return NULL;
    const SymMapEntry* e = &map->entries[lo - 1u];
    if (e->size && address >= e->address + e->size)
        return NULL;
    if (out_offset)
        *out_offset = address - e->address;
    return e->name;
}

u32 sym_map_address_of(const SymMap* map, const char* name) {
    for (u32 i = 0; i < map->count; i++) {
        if (strcmp(map->entries[i].name, name) == 0)
            return map->entries[i].address;
    }
    return 0;
}
