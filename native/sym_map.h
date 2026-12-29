// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_SYM_MAP_H
#define ALCHEMILLA_SYM_MAP_H

#include "core/cpu.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SymMapEntry {
    u32 address;
    u32 size;
    char name[96];
} SymMapEntry;

typedef struct SymMap {
    SymMapEntry* entries;
    u32 count;
    u32 capacity;
} SymMap;

/** Loads a DolRecomp symbol map sorted by address. Returns false if the file cannot be opened. */
bool sym_map_load(SymMap* map, const char* path);

/**
 * Adds the entries of another map file to map and re-sorts it; an entry at an address already in the
 * map replaces it, and an entry named "-" removes it. Returns false if the file cannot be opened.
 */
bool sym_map_append(SymMap* map, const char* path);

void sym_map_free(SymMap* map);

/** Returns the name of the function containing address, or NULL, writing its offset to out_offset. */
const char* sym_map_lookup(const SymMap* map, u32 address, u32* out_offset);

/** Returns the address of the named function, or 0 when unknown. */
u32 sym_map_address_of(const SymMap* map, const char* name);

#ifdef __cplusplus
}
#endif

#endif
