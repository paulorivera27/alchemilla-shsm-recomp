// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ALCHEMILLA_TEST_SYM_H
#define ALCHEMILLA_TEST_SYM_H

#include "sym_map.h"

#include <stdio.h>

/** Appends an entry to a symbol map whose entries array the test allocated. */
static inline void test_sym_add(SymMap* map, u32 address, u32 size, const char* name) {
    SymMapEntry* e = &map->entries[map->count++];
    e->address = address;
    e->size = size;
    snprintf(e->name, sizeof(e->name), "%s", name);
}

#endif
