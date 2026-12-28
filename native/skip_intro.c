// SPDX-License-Identifier: GPL-3.0-or-later
#include "skip_intro.h"

#include <stdio.h>
#include <string.h>

#define MEM1_BASE 0x80000000u
#define MEM1_SIZE 0x01800000u
#define WORDS_MAX 64u

typedef struct Word {
    u32 address;
    u32 expected;
    u32 value;
} Word;

/** Returns where the word at address is in main memory. */
static u8* memory_at(CPUState* cpu, u32 address) {
    return cpu->ram + (address - MEM1_BASE);
}

/** Reads one line without its comment; returns 1 for a word, 0 for a blank line and -1 for anything else. */
static int parse_line(const char* line, Word* word) {
    char rest[2];
    if (line[strspn(line, " \t\r\n")] == '\0')
        return 0;
    return sscanf(line, "%8x %8x %8x %1s", &word->address, &word->expected, &word->value, rest) == 3 ? 1 : -1;
}

/** Returns why the word cannot be changed, or NULL. */
static const char* word_problem(CPUState* cpu, const Word* word) {
    if (word->address % 4u || word->address < MEM1_BASE || word->address >= MEM1_BASE + MEM1_SIZE)
        return "gives no valid address";
    return read_be32(memory_at(cpu, word->address)) == word->expected ? NULL : "does not fit this game";
}

/** Reads and checks all lines of file. Returns the number of words, or 0 with the reason in error. */
static u32 read_words(CPUState* cpu, FILE* file, Word* words, char* error, size_t error_size) {
    char line[256];
    u32 count = 0;
    for (u32 number = 1; fgets(line, sizeof(line), file); number++) {
        const bool whole = strchr(line, '\n') || feof(file);
        line[strcspn(line, "#")] = '\0';
        Word word;
        const int found = whole ? parse_line(line, &word) : -1;
        if (found == 0)
            continue;
        const char* problem = !whole               ? "is too long"
                              : found < 0          ? "does not parse"
                              : count == WORDS_MAX ? "is one too many"
                                                   : word_problem(cpu, &word);
        if (problem) {
            snprintf(error, error_size, "line %u %s", number, problem);
            return 0;
        }
        words[count++] = word;
    }
    if (count == 0)
        snprintf(error, error_size, "it lists nothing");
    return count;
}

bool skip_intro_apply(CPUState* cpu, const char* path, char* error, size_t error_size) {
    FILE* file = fopen(path, "r");
    if (!file) {
        snprintf(error, error_size, "it cannot be opened");
        return false;
    }
    Word words[WORDS_MAX];
    const u32 count = read_words(cpu, file, words, error, error_size);
    fclose(file);
    for (u32 i = 0; i < count; i++)
        write_be32(memory_at(cpu, words[i].address), words[i].value);
    return count != 0;
}
