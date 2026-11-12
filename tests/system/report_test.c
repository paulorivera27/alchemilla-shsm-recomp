// SPDX-License-Identifier: GPL-3.0-or-later
#include "hooks.h"
#include "system.h"

#include <stdio.h>
#include <string.h>

#define FORMAT_ADDRESS 0x80100000u
#define STRING_ADDRESS 0x80100800u
#define STACK_ADDRESS 0x80300000u
#define TEXT_MAX 256u

static int g_failures;

static void check(bool condition, const char* what) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        g_failures++;
    }
}

/** Writes a NUL-terminated string into guest memory. */
static void put_string(CPUState* cpu, u32 address, const char* text) {
    do {
        mem_write8(cpu, address++, (u8)*text);
    } while (*text++);
}

/** Formats the string at the format address with the arguments already placed in cpu, and compares the result. */
static void expect(CPUState* cpu, const char* format, const char* want, const char* what) {
    char text[TEXT_MAX];
    put_string(cpu, FORMAT_ADDRESS, format);
    const size_t length = system_format_report(cpu, FORMAT_ADDRESS, text, sizeof(text));
    check(length == strlen(text), "the returned length is the length of the string");
    if (strcmp(text, want) != 0)
        fprintf(stderr, "  got \"%s\", want \"%s\"\n", text, want);
    check(strcmp(text, want) == 0, what);
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;
    cpu.gpr[1] = STACK_ADDRESS;

    cpu.gpr[4] = 42;
    expect(&cpu, "n=%d", "n=42", "a plain integer");
    cpu.gpr[4] = 0xBEEF;
    cpu.gpr[5] = 0xBEEF;
    cpu.gpr[6] = 0xBEEF;
    expect(&cpu, "%x|%lx|%hx", "beef|beef|beef", "length modifiers on 32-bit values are ignored");

    cpu.gpr[4] = 1;
    cpu.gpr[5] = 2;
    expect(&cpu, "%d %d", "1 2", "two integers take consecutive registers");

    cpu.gpr[4] = 7;
    cpu.gpr[5] = 8;
    cpu.gpr[6] = 0x99;
    cpu.gpr[7] = 0x00000001u;
    cpu.gpr[8] = 0x00000002u;
    expect(&cpu, "%d %d %lld", "7 8 4294967298", "a 64-bit value at an odd register index skips a register");

    cpu.gpr[4] = 0x99;
    cpu.gpr[5] = 0x00000001u;
    cpu.gpr[6] = 0x00000002u;
    cpu.gpr[7] = 5;
    expect(&cpu, "%lld %d", "4294967298 5", "a 64-bit first argument uses r5 and r6 and the next integer r7");

    cpu.gpr[4] = 0;
    cpu.gpr[5] = 0xFFFFFFFFu;
    cpu.gpr[6] = 0xFFFFFFFEu;
    expect(&cpu, "%lld", "-2", "a negative 64-bit value keeps its sign");
    cpu.gpr[5] = 0xABu;
    cpu.gpr[6] = 0xCDu;
    expect(&cpu, "%llx", "ab000000cd", "a 64-bit hexadecimal value");
    cpu.gpr[5] = 0x0u;
    cpu.gpr[6] = 0x55u;
    expect(&cpu, "%08llX|", "00000055|", "width and flags survive the 64-bit rewrite");

    cpu.gpr[4] = 1;
    cpu.gpr[5] = 2;
    cpu.gpr[6] = 3;
    cpu.gpr[7] = 4;
    cpu.gpr[8] = 5;
    cpu.gpr[9] = 6;
    cpu.gpr[10] = 7;
    mem_write32(&cpu, STACK_ADDRESS + 8u, 0x00000001u);
    mem_write32(&cpu, STACK_ADDRESS + 12u, 0x00000000u);
    expect(&cpu, "%d%d%d%d%d%d%d%lld", "12345674294967296", "a 64-bit value on the stack is read from an 8-byte slot");

    cpu.gpr[4] = 1;
    cpu.gpr[5] = 2;
    cpu.gpr[6] = 3;
    cpu.gpr[7] = 4;
    cpu.gpr[8] = 5;
    cpu.gpr[9] = 6;
    cpu.gpr[10] = 0x99;
    mem_write32(&cpu, STACK_ADDRESS + 8u, 0x00000001u);
    mem_write32(&cpu, STACK_ADDRESS + 12u, 0x00000002u);
    mem_write32(&cpu, STACK_ADDRESS + 16u, 8);
    expect(&cpu, "%d%d%d%d%d%d%lld %d", "1234564294967298 8",
           "a 64-bit value at register index 7 skips r10 and takes the stack slot, the next integer follows it");

    cpu.gpr[4] = 1;
    cpu.gpr[5] = 2;
    cpu.gpr[6] = 3;
    cpu.gpr[7] = 4;
    cpu.gpr[8] = 5;
    cpu.gpr[9] = 6;
    cpu.gpr[10] = 7;
    mem_write32(&cpu, STACK_ADDRESS + 8u, 8);
    mem_write32(&cpu, STACK_ADDRESS + 12u, 0x99);
    mem_write32(&cpu, STACK_ADDRESS + 16u, 0x00000003u);
    mem_write32(&cpu, STACK_ADDRESS + 20u, 0x00000004u);
    expect(&cpu, "%d%d%d%d%d%d%d%d%lld", "1234567812884901892",
           "a 64-bit value at stack index 9 skips to the 8-byte slot");

    cpu.gpr[4] = 0xFFFFFFFFu;
    cpu.gpr[5] = 0xFFFFFFFFu;
    cpu.gpr[6] = 0x1FFu;
    cpu.gpr[7] = 0xFFFFu;
    expect(&cpu, "%hd|%hx|%hhx|%hu", "-1|ffff|ff|65535", "h and hh narrow the value as the guest printf does");

    cpu.gpr[4] = 0;
    cpu.gpr[5] = 'A';
    expect(&cpu, "[%c]", "[", "a zero character argument ends the text there");
    expect(&cpu, "%n|%hhn|%*d|%1$d|%Lf|%zd|%12345d|%q", "%n|%hhn|%*d|%1$d|%Lf|%zd|%12345d|%q",
           "specifications outside the allowed set are written as literal text");

    put_string(&cpu, STRING_ADDRESS, "hi");
    cpu.gpr[4] = STRING_ADDRESS;
    expect(&cpu, "[%s]", "[hi]", "a string argument is read from guest memory");
    expect(&cpu, "100%%", "100%", "a literal percent");

    expect(&cpu, "%llllllllllllllllllllllllllllllllllllllllllllld", "%llllllllllllllllllllllllllllllllllllllllllllld",
           "a specification with a very long run of modifiers is cut and written as literal text");
    {
        char small[8];
        memset(small, 'x', sizeof(small));
        put_string(&cpu, FORMAT_ADDRESS, "abcdefghijkl");
        const size_t length = system_format_report(&cpu, FORMAT_ADDRESS, small, sizeof(small));
        check(length == 7 && strcmp(small, "abcdefg") == 0, "output is cut to the buffer and terminated");
        char none[4] = {'x', 'x', 'x', 'x'};
        check(system_format_report(&cpu, FORMAT_ADDRESS, none, 0) == 0 && none[0] == 'x',
              "a zero-size buffer is not touched");
        char one[1] = {'x'};
        check(system_format_report(&cpu, FORMAT_ADDRESS, one, 1) == 0 && one[0] == 0,
              "a one-byte buffer holds the terminator");
    }

    cpu_free(&cpu);
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("report test: all checks passed\n");
    return 0;
}
