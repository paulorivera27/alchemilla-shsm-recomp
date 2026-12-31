// SPDX-License-Identifier: GPL-3.0-or-later
#include "skip_intro.h"

#include <stdio.h>
#include <string.h>

#define MEM1_BASE 0x80000000u
#define MEM1_SIZE 0x01800000u
#define WORDS_MAX 64u

typedef struct Word {
    u32 address;
    u32 value;
} Word;

typedef enum { LINE_BAD, LINE_BLANK, LINE_CHECK, LINE_WORD } LineKind;

/** Returns where the word at address is in main memory. */
static u8* memory_at(CPUState* cpu, u32 address) {
    return cpu->ram + (address - MEM1_BASE);
}

/** Reads one line without its comment to word or, for the checksum line, to checksum. */
static LineKind parse_line(const char* line, Word* word, u64* checksum) {
    char rest[2];
    unsigned long long digits;
    if (line[strspn(line, " \t\r\n")] == '\0')
        return LINE_BLANK;
    if (sscanf(line, " check %16llx %1s", &digits, rest) == 1) {
        *checksum = digits;
        return LINE_CHECK;
    }
    return sscanf(line, "%8x%*[ \t]%8x %1s", &word->address, &word->value, rest) == 2 ? LINE_WORD : LINE_BAD;
}

/** Returns true for the address of a word in main memory. */
static bool is_word_address(u32 address) {
    return address % 4u == 0 && address >= MEM1_BASE && address < MEM1_BASE + MEM1_SIZE;
}

/** Returns the 64-bit FNV-1a checksum of the bytes that the words hold in memory. */
static u64 checksum_of(CPUState* cpu, const Word* words, u32 count) {
    u64 sum = 0xcbf29ce484222325u;
    for (u32 i = 0; i < count; i++) {
        const u8* bytes = memory_at(cpu, words[i].address);
        for (u32 b = 0; b < 4u; b++)
            sum = (sum ^ bytes[b]) * 0x100000001b3u;
    }
    return sum;
}

/** Reads and checks all lines of file. Returns the number of words, or 0 with the reason in error. */
static u32 read_words(CPUState* cpu, FILE* file, Word* words, char* error, size_t error_size) {
    char line[256];
    u32 count = 0;
    u32 checks = 0;
    u64 checksum = 0;
    for (u32 number = 1; fgets(line, sizeof(line), file); number++) {
        const bool whole = strchr(line, '\n') || feof(file);
        line[strcspn(line, "#")] = '\0';
        Word word;
        const LineKind kind = whole ? parse_line(line, &word, &checksum) : LINE_BAD;
        if (kind == LINE_BLANK)
            continue;
        const char* problem = NULL;
        if (!whole)
            problem = "is too long";
        else if (kind == LINE_BAD)
            problem = "does not parse";
        else if (kind == LINE_CHECK)
            problem = checks++ ? "is a second checksum" : NULL;
        else if (count == WORDS_MAX)
            problem = "is one too many";
        else if (!is_word_address(word.address))
            problem = "gives no valid address";
        if (problem) {
            snprintf(error, error_size, "line %u %s", number, problem);
            return 0;
        }
        if (kind == LINE_WORD)
            words[count++] = word;
    }
    const char* problem = count == 0                                   ? "it lists nothing"
                          : checks == 0                                ? "it has no checksum"
                          : checksum_of(cpu, words, count) != checksum ? "it does not fit this game"
                                                                       : NULL;
    if (problem)
        snprintf(error, error_size, "%s", problem);
    return problem ? 0 : count;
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
