// SPDX-License-Identifier: GPL-3.0-or-later
#include "sym_map.h"
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MANY 1500u

/** Writes text to path; counts a failure when the file cannot be written. */
static void write_file(const char* path, const char* text) {
    FILE* file = fopen(path, "w");
    if (!file) {
        test_fail("the map file can be written");
        return;
    }
    fputs(text, file);
    fclose(file);
}

/** Returns true when the entries are in strictly ascending address order. */
static bool sorted(const SymMap* map) {
    for (u32 i = 1; i < map->count; i++)
        if (map->entries[i - 1u].address >= map->entries[i].address)
            return false;
    return true;
}

/** Tests loading: ordering, skipped lines, duplicates, name limit and a missing file. */
static void test_load(const char* path) {
    SymMap map;
    write_file(path, "# comment\n"
                     "\n"
                     "00002000 20 beta\n"
                     "00001000 40 alpha\n"
                     "00003000 gamma\n"
                     "zzzz 10 broken\n"
                     "  # indented comment\n"
                     "00004000 8\n"
                     "00005000 10 delta");
    check(sym_map_load(&map, path), "L1 an existing file loads");
    check(map.count == 3, "L2 comments, blank, short, non-hex and nameless lines are skipped");
    check(sorted(&map), "L3 entries are sorted by address");
    check(map.count == 3 && map.entries[0].address == 0x1000u && map.entries[0].size == 0x40u &&
              strcmp(map.entries[0].name, "alpha") == 0,
          "L4 address, size and name are read as hex, hex and text");
    check(sym_map_address_of(&map, "delta") == 0x5000u, "L5 a last line without a newline is read");
    sym_map_free(&map);
    check(map.entries == NULL && map.count == 0 && map.capacity == 0, "L6 free leaves an empty map");

    write_file(path, "00001000 10 first\n00001000 20 second\n");
    check(sym_map_load(&map, path) && map.count == 1 && strcmp(map.entries[0].name, "second") == 0 &&
              map.entries[0].size == 0x20u,
          "L7 a repeated address keeps the later line");
    sym_map_free(&map);

    char longname[260];
    memset(longname, 'n', sizeof(longname));
    longname[sizeof(longname) - 1u] = '\0';
    char text[400];
    snprintf(text, sizeof(text), "00001000 10 %s\n00002000 10 next\n", longname);
    write_file(path, text);
    check(sym_map_load(&map, path) && map.count == 2 && strlen(map.entries[0].name) == 95u &&
              strcmp(map.entries[1].name, "next") == 0,
          "L8 a name is cut to the entry buffer and the next line still reads");
    sym_map_free(&map);

    write_file(path, "");
    check(sym_map_load(&map, path) && map.count == 0 && map.entries == NULL, "L9 an empty file gives an empty map");
    check(sym_map_lookup(&map, 0x1000u, NULL) == NULL && sym_map_address_of(&map, "x") == 0,
          "L10 an empty map finds nothing");
    sym_map_free(&map);

    SymMap stale = {0};
    stale.count = 7;
    check(!sym_map_load(&stale, "/nonexistent-thawmere-dir/missing.map"), "L11 a missing file fails");
    check(stale.count == 0 && stale.entries == NULL, "L12 a failed load still starts from an empty map");
}

/** Tests appending: replacement, removal, new entries and the failed open. */
static void test_append(const char* path) {
    SymMap map;
    write_file(path, "00001000 10 one\n00002000 10 two\n00003000 10 three\n");
    check(sym_map_load(&map, path), "A0 base map loads");

    write_file(path, "00002000 30 two_renamed\n00004000 10 four\n");
    check(sym_map_append(&map, path) && map.count == 4, "A1 append adds new entries and replaces by address");
    check(sym_map_address_of(&map, "two") == 0 && sym_map_address_of(&map, "two_renamed") == 0x2000u &&
              map.entries[1].size == 0x30u,
          "A2 a replaced entry takes the new name and size");

    write_file(path, "00001000 0 -\n00009000 0 -\n");
    check(sym_map_append(&map, path) && map.count == 3, "A3 a dash removes an entry and ignores an unknown address");
    check(sym_map_address_of(&map, "one") == 0 && sorted(&map), "A4 the removed name is gone and the order holds");

    write_file(path, "0000a000 10 late\n00000500 10 early\n");
    check(sym_map_append(&map, path) && sorted(&map) && map.entries[0].address == 0x500u,
          "A5 appended entries are sorted into place");

    const u32 before = map.count;
    check(!sym_map_append(&map, "/nonexistent-thawmere-dir/missing.map") && map.count == before,
          "A6 a missing file fails and leaves the map unchanged");
    sym_map_free(&map);
}

/** Tests lookup by address and by name. */
static void test_lookup(const char* path) {
    SymMap map;
    write_file(path, "00001000 40 alpha\n00002000 0 open\n00003000 10 gamma\n");
    check(sym_map_load(&map, path), "K0 map loads");
    u32 off = 99;

    check(sym_map_lookup(&map, 0x0FFFu, &off) == NULL, "K1 an address below the first entry has no name");
    check(strcmp(sym_map_lookup(&map, 0x1000u, &off), "alpha") == 0 && off == 0, "K2 the first byte is offset zero");
    check(strcmp(sym_map_lookup(&map, 0x103Fu, &off), "alpha") == 0 && off == 0x3Fu, "K3 the last byte has its offset");
    check(sym_map_lookup(&map, 0x1040u, &off) == NULL, "K4 the end of a sized entry is outside it");
    check(strcmp(sym_map_lookup(&map, 0x2FFFu, &off), "open") == 0 && off == 0xFFFu,
          "K5 an entry of size zero runs to the next entry");
    check(strcmp(sym_map_lookup(&map, 0x3005u, NULL), "gamma") == 0, "K6 a null offset is accepted");
    check(sym_map_lookup(&map, 0x3010u, NULL) == NULL, "K7 past the last sized entry has no name");
    check(sym_map_address_of(&map, "gamma") == 0x3000u && sym_map_address_of(&map, "missing") == 0,
          "K8 address_of finds a name and returns zero for an unknown one");
    check(sym_map_address_of(&map, "alph") == 0, "K9 address_of needs the whole name");
    sym_map_free(&map);
}

/** Tests a map larger than the first allocation. */
static void test_many(const char* path) {
    FILE* file = fopen(path, "w");
    check(file != NULL, "M0 the map file can be written");
    if (!file)
        return;
    for (u32 i = MANY; i > 0; i--)
        fprintf(file, "%08x 10 fn%u\n", 0x10000u + i * 0x20u, i);
    fclose(file);
    SymMap map;
    check(sym_map_load(&map, path) && map.count == MANY, "M1 more entries than the first allocation all load");
    check(sorted(&map) && sym_map_address_of(&map, "fn1") == 0x10020u &&
              sym_map_address_of(&map, "fn1500") == 0x10000u + MANY * 0x20u,
          "M2 they are sorted and findable");
    sym_map_free(&map);
}

int main(void) {
    const char* tmp = getenv("TMPDIR");
    char root[512];
    snprintf(root, sizeof(root), "%s/thawmere-sym-map-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(root)) {
        fprintf(stderr, "FAIL: no temporary directory\n");
        return 1;
    }
    char path[600];
    snprintf(path, sizeof(path), "%s/test.map", root);

    test_load(path);
    test_append(path);
    test_lookup(path);
    test_many(path);

    unlink(path);
    if (rmdir(root) != 0)
        check(false, "the temporary directory is left empty");
    return test_finish("sym map test: all checks passed");
}
