// SPDX-License-Identifier: GPL-3.0-or-later
#include "interp.h"
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CIA 0x80001000u
#define BASE 0x80002000u
#define SPR_XER 1u
#define SPR_LR 8u
#define SPR_CTR 9u
#define SPR_DEC 22u
#define SPR_PVR 287u
#define SPR_HID0 1008u
#define SPR_DMAU 922u
#define SPR_COUNT 1024u
#define TBL 268u
#define TBU 269u
#define CR_FIELD_0_LT 0x80000000u
#define CR_FIELD_0_GT 0x40000000u
#define CR_FIELD_0_EQ 0x20000000u
#define CR_FIELD_0_SO 0x10000000u
#define XER_SO 0x80000000u
#define XER_CA 0x20000000u

/** Encodes a D-form instruction. */
static u32 d_form(u32 primary, u32 rd, u32 ra, u32 imm) {
    return (primary << 26) | (rd << 21) | (ra << 16) | (imm & 0xFFFFu);
}

/** Encodes a primary opcode 31 instruction. */
static u32 x_form(u32 xo, u32 rd, u32 ra, u32 rb, u32 rc) {
    return (31u << 26) | (rd << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc;
}

/** Encodes a move to or from a special-purpose register, whose number is split across two fields. */
static u32 spr_form(u32 xo, u32 reg, u32 spr) {
    return x_form(xo, reg, spr & 31u, spr >> 5, 0);
}

/** Encodes a rotate instruction with a 5-bit shift or register field. */
static u32 rot_form(u32 primary, u32 rs, u32 ra, u32 sh, u32 mb, u32 me, u32 rc) {
    return (primary << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1) | rc;
}

/** Encodes an unconditional branch. */
static u32 b_form(s32 offset, bool absolute, bool link) {
    return (18u << 26) | ((u32)offset & 0x03FFFFFCu) | (absolute ? 2u : 0u) | (link ? 1u : 0u);
}

/** Encodes a conditional branch. */
static u32 bc_form(u32 bo, u32 bi, s32 offset, bool link) {
    return (16u << 26) | (bo << 21) | (bi << 16) | ((u32)offset & 0xFFFCu) | (link ? 1u : 0u);
}

/** Encodes a branch to the link or count register. */
static u32 bcr_form(u32 xo, u32 bo, u32 bi, bool link) {
    return (19u << 26) | (bo << 21) | (bi << 16) | (xo << 1) | (link ? 1u : 0u);
}

static u32 g_external_address;

/** Records the address of a read that falls outside RAM. */
static u64 record_external_read(CPUState* cpu, u32 ea, u8 size) {
    (void)cpu;
    (void)size;
    g_external_address = ea;
    return 0;
}

/** Executes one instruction at CIA and returns the next program counter. */
static u32 step(CPUState* cpu, u32 raw) {
    interp_instruction(cpu, raw, CIA);
    return cpu->pc;
}

/** Tests the immediate arithmetic and logical forms. */
static void test_immediates(CPUState* cpu) {
    cpu->gpr[0] = 0x1234u;
    cpu->gpr[4] = 10;
    check(step(cpu, d_form(14, 3, 0, 5)) == CIA + 4u && cpu->gpr[3] == 5u, "I1 addi with a zero base register loads");
    step(cpu, d_form(14, 3, 4, (u32)-1));
    check(cpu->gpr[3] == 9u, "I2 addi adds a negative immediate");
    step(cpu, d_form(15, 3, 0, 0x1234));
    check(cpu->gpr[3] == 0x12340000u, "I3 addis with a zero base register shifts the immediate");
    step(cpu, d_form(15, 3, 4, 1));
    check(cpu->gpr[3] == 0x1000Au, "I4 addis adds the shifted immediate");

    cpu->gpr[3] = 0x0000F00Fu;
    step(cpu, d_form(24, 3, 5, 0x00FF));
    check(cpu->gpr[5] == 0x0000F0FFu, "I5 ori writes the destination named by the second register field");
    step(cpu, d_form(25, 3, 5, 0x00FF));
    check(cpu->gpr[5] == 0x00FFF00Fu, "I6 oris shifts the immediate");
    step(cpu, d_form(26, 3, 5, 0xFFFF));
    check(cpu->gpr[5] == 0x00000FF0u, "I7 xori");
    step(cpu, d_form(27, 3, 5, 0xFFFF));
    check(cpu->gpr[5] == 0xFFFFF00Fu, "I8 xoris shifts the immediate");
    cpu->cr = 0;
    step(cpu, d_form(28, 3, 5, 0x0F00));
    check(cpu->gpr[5] == 0u && (cpu->cr & 0xF0000000u) == CR_FIELD_0_EQ, "I9 andi. records a zero result as equal");
    step(cpu, d_form(28, 3, 5, 0x000F));
    check(cpu->gpr[5] == 0xFu && (cpu->cr & 0xF0000000u) == CR_FIELD_0_GT, "I10 andi. records a positive result");
    cpu->gpr[3] = 0xF0000000u;
    step(cpu, d_form(29, 3, 5, 0x8000));
    check(cpu->gpr[5] == 0x80000000u && (cpu->cr & 0xF0000000u) == CR_FIELD_0_LT,
          "I11 andis. records a negative result");

    cpu->gpr[4] = 0xFFFFFFFFu;
    cpu->xer = 0;
    step(cpu, d_form(12, 3, 4, 1));
    check(cpu->gpr[3] == 0u && (cpu->xer & XER_CA), "I12 addic sets the carry on wrap");
    step(cpu, d_form(12, 3, 4, 0));
    check(cpu->gpr[3] == 0xFFFFFFFFu && !(cpu->xer & XER_CA), "I13 addic clears the carry without wrap");
    cpu->cr = 0;
    step(cpu, d_form(13, 3, 4, 1));
    check((cpu->cr & 0xF0000000u) == CR_FIELD_0_EQ, "I14 addic. also records the result");

    cpu->gpr[4] = 3;
    step(cpu, d_form(8, 3, 4, 5));
    check(cpu->gpr[3] == 2u && (cpu->xer & XER_CA), "I15 subfic subtracts from the immediate with carry");
    cpu->gpr[4] = 9;
    step(cpu, d_form(8, 3, 4, 5));
    check(cpu->gpr[3] == (u32)-4 && !(cpu->xer & XER_CA), "I16 subfic clears the carry on borrow");
    cpu->gpr[4] = 7;
    step(cpu, d_form(7, 3, 4, (u32)-3));
    check(cpu->gpr[3] == (u32)-21, "I17 mulli multiplies by a signed immediate");
}

/** Tests comparisons and the condition register moves. */
static void test_compare(CPUState* cpu) {
    cpu->cr = 0;
    cpu->xer = 0;
    cpu->gpr[4] = (u32)-2;
    step(cpu, d_form(11, 4, 4, 5));
    check(cpu->cr == 0x08000000u, "C1 cmpi sets less-than in the named field");
    step(cpu, d_form(10, 0, 4, 5));
    check((cpu->cr & 0xF0000000u) == CR_FIELD_0_GT, "C2 cmpli compares unsigned");
    cpu->gpr[4] = 5;
    step(cpu, d_form(11, 28, 4, 5));
    check((cpu->cr & 0xFu) == 2u, "C3 cmpi sets equal in field 7");
    cpu->xer = XER_SO;
    step(cpu, d_form(11, 0, 4, 5));
    check((cpu->cr & 0xF0000000u) == (CR_FIELD_0_EQ | CR_FIELD_0_SO), "C4 the summary overflow bit is copied in");
    cpu->xer = 0;
    cpu->gpr[4] = 1;
    cpu->gpr[5] = 2;
    step(cpu, x_form(0, 0, 4, 5, 0));
    check((cpu->cr & 0xF0000000u) == CR_FIELD_0_LT, "C5 cmp compares two registers");
    cpu->gpr[4] = 0xFFFFFFFFu;
    step(cpu, x_form(32, 0, 4, 5, 0));
    check((cpu->cr & 0xF0000000u) == CR_FIELD_0_GT, "C6 cmpl compares them unsigned");

    cpu->cr = 0x12345678u;
    step(cpu, x_form(19, 6, 0, 0, 0));
    check(cpu->gpr[6] == 0x12345678u, "C7 mfcr reads the whole register");
    cpu->gpr[6] = 0xFFFFFFFFu;
    interp_instruction(cpu, x_form(144, 6, 0, 0, 0) | (0x81u << 12), CIA);
    check(cpu->cr == 0xF234567Fu, "C8 mtcrf replaces only the selected fields");
    cpu->xer = 0xA0000007u;
    cpu->cr = 0;
    step(cpu, x_form(512, 4, 0, 0, 0));
    check(cpu->cr == 0x0A000000u && cpu->xer == 7u, "C9 mcrxr moves the top XER bits into a field and clears them");
}

/** Tests the register-to-register arithmetic and logical forms. */
static void test_alu(CPUState* cpu) {
    cpu->xer = 0;
    cpu->cr = 0;
    cpu->gpr[4] = 7;
    cpu->gpr[5] = 5;
    step(cpu, x_form(266, 3, 4, 5, 0));
    check(cpu->gpr[3] == 12u, "A1 add");
    step(cpu, x_form(40, 3, 4, 5, 0));
    check(cpu->gpr[3] == (u32)-2, "A2 subf subtracts the first operand from the second");
    step(cpu, x_form(8, 3, 4, 5, 0));
    check(cpu->gpr[3] == (u32)-2 && !(cpu->xer & XER_CA), "A3 subfc clears the carry on borrow");
    step(cpu, x_form(8, 3, 5, 4, 0));
    check(cpu->gpr[3] == 2u && (cpu->xer & XER_CA), "A4 subfc sets the carry without borrow");
    cpu->gpr[4] = 0xFFFFFFFFu;
    cpu->gpr[5] = 1;
    step(cpu, x_form(10, 3, 4, 5, 0));
    check(cpu->gpr[3] == 0u && (cpu->xer & XER_CA), "A5 addc sets the carry on wrap");
    cpu->gpr[4] = 5;
    step(cpu, x_form(104, 3, 4, 0, 0));
    check(cpu->gpr[3] == (u32)-5, "A6 neg");
    cpu->gpr[4] = 6;
    cpu->gpr[5] = 7;
    step(cpu, x_form(235, 3, 4, 5, 0));
    check(cpu->gpr[3] == 42u, "A7 mullw");
    cpu->gpr[4] = 100;
    cpu->gpr[5] = 7;
    step(cpu, x_form(459, 3, 4, 5, 0));
    check(cpu->gpr[3] == 14u, "A8 divwu");
    cpu->gpr[5] = 0;
    step(cpu, x_form(459, 3, 4, 5, 0));
    check(cpu->gpr[3] == 0u, "A9 divwu by zero gives zero");
    cpu->gpr[4] = (u32)-100;
    cpu->gpr[5] = 7;
    step(cpu, x_form(491, 3, 4, 5, 0));
    check(cpu->gpr[3] == (u32)-14, "A10 divw truncates toward zero");
    cpu->gpr[4] = 0x80000000u;
    cpu->gpr[5] = 0xFFFFFFFFu;
    step(cpu, x_form(491, 3, 4, 5, 0));
    check(cpu->gpr[3] == 0u, "A11 divw of the most negative value by minus one gives zero");

    cpu->gpr[3] = 0xFF00FF00u;
    cpu->gpr[5] = 0x0FF00FF0u;
    step(cpu, x_form(28, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0x0F000F00u, "A12 and");
    step(cpu, x_form(60, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0xF000F000u, "A13 andc");
    step(cpu, x_form(444, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0xFFF0FFF0u, "A14 or");
    step(cpu, x_form(412, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0xFF0FFF0Fu, "A15 orc");
    step(cpu, x_form(316, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0xF0F0F0F0u, "A16 xor");
    step(cpu, x_form(124, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0x000F000Fu, "A17 nor");
    step(cpu, x_form(476, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0xF0FFF0FFu, "A18 nand");
    step(cpu, x_form(284, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0x0F0F0F0Fu, "A19 eqv");

    cpu->gpr[3] = 0x80000001u;
    cpu->gpr[5] = 4;
    step(cpu, x_form(24, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0x00000010u, "A20 slw shifts left");
    step(cpu, x_form(536, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0x08000000u, "A21 srw shifts right logically");
    cpu->gpr[5] = 32;
    step(cpu, x_form(24, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0u, "A22 slw by 32 gives zero");
    step(cpu, x_form(536, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0u, "A23 srw by 32 gives zero");

    cpu->gpr[3] = 0xFFFFFFF1u;
    cpu->gpr[5] = 4;
    step(cpu, x_form(792, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0xFFFFFFFFu && (cpu->xer & XER_CA), "A24 sraw sets the carry when set bits are shifted out");
    cpu->gpr[3] = 0xFFFFFFF0u;
    step(cpu, x_form(792, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0xFFFFFFFFu && !(cpu->xer & XER_CA),
          "A25 sraw clears the carry when only zeros are shifted out");
    cpu->gpr[5] = 40;
    step(cpu, x_form(792, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0xFFFFFFFFu && (cpu->xer & XER_CA),
          "A26 sraw by more than 31 of a negative value fills with ones");
    cpu->gpr[3] = 0x40u;
    step(cpu, x_form(792, 3, 4, 5, 0));
    check(cpu->gpr[4] == 0u && !(cpu->xer & XER_CA), "A27 sraw by more than 31 of a positive value gives zero");
    cpu->gpr[3] = 0x80000010u;
    step(cpu, x_form(824, 3, 4, 3, 0));
    check(cpu->gpr[4] == 0xF0000002u && (cpu->xer & XER_CA) == 0u, "A28 srawi shifts by the immediate field");
    cpu->gpr[3] = 0x80000011u;
    step(cpu, x_form(824, 3, 4, 3, 0));
    check((cpu->xer & XER_CA) != 0u, "A29 srawi sets the carry for shifted-out ones");

    cpu->gpr[3] = 0;
    step(cpu, x_form(26, 3, 4, 0, 0));
    check(cpu->gpr[4] == 32u, "A30 cntlzw of zero is 32");
    cpu->gpr[3] = 1;
    step(cpu, x_form(26, 3, 4, 0, 0));
    check(cpu->gpr[4] == 31u, "A31 cntlzw counts leading zeros");
    cpu->gpr[3] = 0x1280u;
    step(cpu, x_form(954, 3, 4, 0, 0));
    check(cpu->gpr[4] == 0xFFFFFF80u, "A32 extsb extends from the low byte");
    cpu->gpr[3] = 0x18000u;
    step(cpu, x_form(922, 3, 4, 0, 0));
    check(cpu->gpr[4] == 0xFFFF8000u, "A33 extsh extends from the low halfword");

    cpu->cr = 0;
    cpu->gpr[4] = 1;
    cpu->gpr[5] = (u32)-1;
    step(cpu, x_form(266, 3, 4, 5, 1));
    check(cpu->gpr[3] == 0u && (cpu->cr & 0xF0000000u) == CR_FIELD_0_EQ, "A34 add. records a zero result");
    cpu->gpr[5] = (u32)-5;
    step(cpu, x_form(266, 3, 4, 5, 1));
    check((cpu->cr & 0xF0000000u) == CR_FIELD_0_LT, "A35 add. records a negative result");
    cpu->xer = XER_SO;
    cpu->gpr[5] = 5;
    step(cpu, x_form(266, 3, 4, 5, 1));
    check((cpu->cr & 0xF0000000u) == (CR_FIELD_0_GT | CR_FIELD_0_SO), "A36 add. copies the summary overflow bit");
    cpu->xer = 0;
    cpu->cr = 0;
    step(cpu, x_form(266, 3, 4, 5, 0));
    check(cpu->cr == 0u, "A37 add without the record bit leaves the condition register alone");
}

/** Tests the rotate instructions. */
static void test_rotate(CPUState* cpu) {
    cpu->cr = 0;
    cpu->gpr[3] = 0x12345678u;
    step(cpu, rot_form(21, 3, 4, 8, 0, 23, 0));
    check(cpu->gpr[4] == 0x34567800u, "O1 rlwinm shifts left");
    step(cpu, rot_form(21, 3, 4, 24, 8, 31, 0));
    check(cpu->gpr[4] == 0x00123456u, "O2 rlwinm shifts right");
    step(cpu, rot_form(21, 3, 4, 0, 28, 3, 0));
    check(cpu->gpr[4] == 0x10000008u, "O3 a mask whose start is past its end wraps");
    step(cpu, rot_form(21, 3, 4, 4, 0, 31, 1));
    check(cpu->gpr[4] == 0x23456781u && (cpu->cr & 0xF0000000u) == CR_FIELD_0_GT, "O4 rlwinm. records the result");

    cpu->gpr[3] = 0xFFu;
    cpu->gpr[4] = 0xAAAAAAAAu;
    step(cpu, rot_form(20, 3, 4, 8, 16, 23, 0));
    check(cpu->gpr[4] == 0xAAAAFFAAu, "O5 rlwimi inserts under the mask and keeps the rest");

    cpu->gpr[3] = 0x80000001u;
    cpu->gpr[5] = 33;
    step(cpu, rot_form(23, 3, 4, 5, 0, 31, 0));
    check(cpu->gpr[4] == 0x00000003u, "O6 rlwnm rotates by the low five bits of the register");
}

/** Tests the branches. */
static void test_branches(CPUState* cpu) {
    cpu->lr = 0;
    check(step(cpu, b_form(0x20, false, false)) == CIA + 0x20u && cpu->lr == 0u, "J1 a relative branch");
    check(step(cpu, b_form(-8, false, false)) == CIA - 8u, "J2 a backward branch");
    check(step(cpu, b_form(0x2000, true, false)) == 0x2000u, "J3 an absolute branch ignores the address");
    check(step(cpu, b_form(0x40, false, true)) == CIA + 0x40u && cpu->lr == CIA + 4u,
          "J4 a branch with link saves the return");

    cpu->cr = 0x20000000u;
    check(step(cpu, bc_form(12, 2, 0x10, false)) == CIA + 0x10u, "J5 branch if the condition bit is set");
    check(step(cpu, bc_form(4, 2, 0x10, false)) == CIA + 4u, "J6 branch if clear does not take a set bit");
    check(step(cpu, bc_form(4, 3, 0x10, false)) == CIA + 0x10u, "J7 branch if clear takes a clear bit");
    check(step(cpu, bc_form(20, 0, 0x10, false)) == CIA + 0x10u, "J8 branch always");
    check(step(cpu, bc_form(12, 2, (s32)-0x10, false)) == CIA - 0x10u, "J9 a conditional backward branch");
    cpu->lr = 0;
    check(step(cpu, bc_form(4, 2, 0x10, true)) == CIA + 4u && cpu->lr == CIA + 4u,
          "J10 a branch with link saves the return even when not taken");

    cpu->ctr = 2;
    check(step(cpu, bc_form(16, 0, 0x10, false)) == CIA + 0x10u && cpu->ctr == 1u,
          "J11 decrement and branch while the count is not zero");
    check(step(cpu, bc_form(16, 0, 0x10, false)) == CIA + 4u && cpu->ctr == 0u,
          "J12 the branch is not taken when the count reaches zero");
    cpu->ctr = 1;
    check(step(cpu, bc_form(18, 0, 0x10, false)) == CIA + 0x10u && cpu->ctr == 0u,
          "J13 decrement and branch when the count reaches zero");

    cpu->lr = 0x80003003u;
    check(step(cpu, bcr_form(16, 20, 0, false)) == 0x80003000u, "J14 branch to the link register clears the low bits");
    check(step(cpu, bcr_form(16, 20, 0, true)) == 0x80003000u && cpu->lr == CIA + 4u,
          "J15 branch to the link register with link uses the old value");
    cpu->ctr = 0x80004000u;
    check(step(cpu, bcr_form(528, 20, 0, false)) == 0x80004000u, "J16 branch to the count register");
    check(step(cpu, bcr_form(528, 12, 2, false)) == 0x80004000u && cpu->ctr == 0x80004000u,
          "J17 a conditional branch to the count register does not decrement it");
    check(step(cpu, bcr_form(528, 4, 2, false)) == CIA + 4u, "J18 it falls through when the condition fails");
}

/** Tests loads, stores and the indexed forms. */
static void test_memory(CPUState* cpu) {
    cpu->gpr[4] = BASE;
    cpu->gpr[3] = 0x80A1B2C3u;
    step(cpu, d_form(36, 3, 4, 8));
    check(mem_read32(cpu, BASE + 8u) == 0x80A1B2C3u && mem_read8(cpu, BASE + 8u) == 0x80u, "M1 stw stores big-endian");
    step(cpu, d_form(32, 5, 4, 8));
    check(cpu->gpr[5] == 0x80A1B2C3u, "M2 lwz loads it back");
    step(cpu, d_form(34, 5, 4, 9));
    check(cpu->gpr[5] == 0xA1u, "M3 lbz zero-extends");
    step(cpu, d_form(40, 5, 4, 8));
    check(cpu->gpr[5] == 0x80A1u, "M4 lhz zero-extends");
    step(cpu, d_form(42, 5, 4, 8));
    check(cpu->gpr[5] == 0xFFFF80A1u, "M5 lha sign-extends");
    step(cpu, d_form(38, 3, 4, 16));
    check(mem_read32(cpu, BASE + 16u) == 0xC3000000u, "M6 stb stores the low byte");
    step(cpu, d_form(44, 3, 4, 20));
    check(mem_read16(cpu, BASE + 20u) == 0xB2C3u, "M7 sth stores the low halfword");

    cpu->gpr[4] = BASE;
    step(cpu, d_form(33, 5, 4, 8));
    check(cpu->gpr[5] == 0x80A1B2C3u && cpu->gpr[4] == BASE + 8u, "M8 lwzu updates the base register");
    step(cpu, d_form(37, 3, 4, 8));
    check(cpu->gpr[4] == BASE + 16u && mem_read32(cpu, BASE + 16u) == 0x80A1B2C3u, "M9 stwu updates the base register");

    cpu->gpr[0] = BASE;
    cpu->external_read = record_external_read;
    g_external_address = 0;
    step(cpu, d_form(32, 5, 0, 0x100));
    cpu->external_read = NULL;
    check(g_external_address == 0x100u, "M10 a zero base register means zero, not register 0");

    mem_write32(cpu, BASE + 0x40u, 0xA0A1A2A3u);
    mem_write32(cpu, BASE + 0x44u, 0xB0B1B2B3u);
    mem_write32(cpu, BASE + 0x48u, 0xC0C1C2C3u);
    cpu->gpr[4] = BASE;
    step(cpu, d_form(46, 29, 4, 0x40));
    check(cpu->gpr[29] == 0xA0A1A2A3u && cpu->gpr[30] == 0xB0B1B2B3u && cpu->gpr[31] == 0xC0C1C2C3u,
          "M11 lmw loads up to register 31");
    cpu->gpr[29] = 1;
    cpu->gpr[30] = 2;
    cpu->gpr[31] = 3;
    step(cpu, d_form(47, 29, 4, 0x60));
    check(mem_read32(cpu, BASE + 0x60u) == 1u && mem_read32(cpu, BASE + 0x64u) == 2u &&
              mem_read32(cpu, BASE + 0x68u) == 3u && mem_read32(cpu, BASE + 0x6Cu) == 0u,
          "M12 stmw stores up to register 31");

    cpu->gpr[4] = BASE;
    cpu->gpr[5] = 0x80;
    cpu->gpr[3] = 0xCAFEBABEu;
    step(cpu, x_form(151, 3, 4, 5, 0));
    check(mem_read32(cpu, BASE + 0x80u) == 0xCAFEBABEu, "M13 stwx adds the two registers");
    step(cpu, x_form(23, 6, 4, 5, 0));
    check(cpu->gpr[6] == 0xCAFEBABEu, "M14 lwzx");
    step(cpu, x_form(87, 6, 4, 5, 0));
    check(cpu->gpr[6] == 0xCAu, "M15 lbzx");
    step(cpu, x_form(279, 6, 4, 5, 0));
    check(cpu->gpr[6] == 0xCAFEu, "M16 lhzx");
    step(cpu, x_form(215, 3, 4, 5, 0));
    check(mem_read8(cpu, BASE + 0x80u) == 0xBEu, "M17 stbx");
    step(cpu, x_form(407, 3, 4, 5, 0));
    check(mem_read16(cpu, BASE + 0x80u) == 0xBABEu, "M18 sthx");
    step(cpu, x_form(55, 6, 4, 5, 0));
    check(cpu->gpr[4] == BASE + 0x80u && cpu->gpr[6] == mem_read32(cpu, BASE + 0x80u),
          "M19 lwzux loads and updates the base register");
    cpu->gpr[4] = BASE;
    step(cpu, x_form(183, 3, 4, 5, 0));
    check(cpu->gpr[4] == BASE + 0x80u && mem_read32(cpu, BASE + 0x80u) == 0xCAFEBABEu,
          "M20 stwux updates the base register");

    for (u32 i = 0; i < 96; i++)
        mem_write8(cpu, BASE + 0x200u + i, 0xFF);
    cpu->gpr[4] = BASE + 0x200u;
    cpu->gpr[5] = 0x2F;
    step(cpu, x_form(1014, 0, 4, 5, 0));
    check(mem_read8(cpu, BASE + 0x21Fu) == 0xFFu && mem_read8(cpu, BASE + 0x220u) == 0u &&
              mem_read8(cpu, BASE + 0x23Fu) == 0u && mem_read8(cpu, BASE + 0x240u) == 0xFFu,
          "M21 dcbz clears the aligned 32-byte block holding the address");
}

/** Tests the special-purpose and segment registers. */
static void test_special(CPUState* cpu) {
    cpu->spr_read = interp_spr_read;
    cpu->spr_write = interp_spr_write;

    cpu->gpr[3] = 0xDEADBEE0u;
    step(cpu, spr_form(467, 3, SPR_LR));
    check(cpu->lr == 0xDEADBEE0u, "S1 mtspr writes the link register");
    step(cpu, spr_form(339, 4, SPR_LR));
    check(cpu->gpr[4] == 0xDEADBEE0u, "S2 mfspr reads it back");
    cpu->gpr[3] = 77;
    step(cpu, spr_form(467, 3, SPR_CTR));
    step(cpu, spr_form(339, 4, SPR_CTR));
    check(cpu->ctr == 77u && cpu->gpr[4] == 77u, "S3 the count register moves both ways");
    cpu->gpr[3] = XER_CA;
    step(cpu, spr_form(467, 3, SPR_XER));
    check(cpu->xer == XER_CA, "S4 the fixed-point exception register is written");

    cpu->gpr[3] = 0x00001032u;
    step(cpu, spr_form(467, 3, SPR_HID0));
    cpu->gpr[4] = 0;
    step(cpu, spr_form(339, 4, SPR_HID0));
    check(cpu->gpr[4] == 0x00001032u, "S5 other registers are kept for the guest");
    check(interp_spr_read(cpu, SPR_COUNT - 1u, CIA) == 0u, "S6 the last stored register starts at zero");
    interp_spr_write(cpu, SPR_COUNT - 1u, 9, CIA);
    check(interp_spr_read(cpu, SPR_COUNT - 1u, CIA) == 9u, "S7 and holds a value");
    interp_spr_write(cpu, SPR_COUNT, 9, CIA);
    check(interp_spr_read(cpu, SPR_COUNT, CIA) == 0u, "S8 a register number past the table is ignored");
    check(interp_spr_read(cpu, 60000u, CIA) == 0u, "S9 a large register number reads zero");

    check(interp_spr_read(cpu, SPR_PVR, CIA) == 0x00087102u,
          "S10 the processor version register reads as the console CPU");
    check(step(cpu, spr_form(339, 5, SPR_PVR)) == CIA + 4u && cpu->gpr[5] == 0x00087102u, "S11 and through mfspr");

    interp_spr_write(cpu, SPR_DMAU, 0x00001000u, CIA);
    check(interp_spr_read(cpu, SPR_DMAU, CIA) == 0x00001000u, "S12 a locked cache register is handled by that module");

    cpu->timebase = 1000;
    interp_spr_write(cpu, SPR_DEC, 500, CIA);
    check(interp_spr_read(cpu, SPR_DEC, CIA) == 500u, "S13 the decrementer reads what was written");
    cpu->timebase = 1100;
    check(interp_spr_read(cpu, SPR_DEC, CIA) == 400u, "S14 it counts down with the timebase");

    cpu->timebase = 0x100000005ull;
    step(cpu, spr_form(371, 4, TBL));
    check(cpu->gpr[4] == 5u, "S15 mftb reads the low timebase");
    step(cpu, spr_form(371, 4, TBU));
    check(cpu->gpr[4] == 1u, "S16 mftb reads the high timebase");

    cpu->gpr[3] = 0x1234u;
    step(cpu, x_form(146, 3, 0, 0, 0));
    check(cpu->msr == 0x1234u, "S17 mtmsr writes the machine state register");
    step(cpu, x_form(83, 4, 0, 0, 0));
    check(cpu->gpr[4] == 0x1234u, "S18 mfmsr reads it");
    cpu->msr = 0;

    cpu->gpr[3] = 0xAB;
    step(cpu, x_form(210, 3, 21, 0, 0));
    check(cpu->sr[5] == 0xABu, "S19 mtsr writes the segment register named by the low four bits");
    step(cpu, x_form(595, 4, 5, 0, 0));
    check(cpu->gpr[4] == 0xABu, "S20 mfsr reads it");
}

/** Tests instructions that exist only to be ignored, and the ones that cannot be decoded. */
static void test_ignored_and_unhandled(CPUState* cpu) {
    const u32 ignored[] = {54, 86, 246, 278, 470, 758, 982, 598, 854, 566, 306};
    const u64 count = interp_unhandled();
    cpu->gpr[3] = 0x1111u;
    cpu->gpr[4] = BASE;
    const u32 before = cpu->gpr[3];
    bool all = true;
    for (u32 i = 0; i < sizeof(ignored) / sizeof(ignored[0]); i++)
        all = step(cpu, x_form(ignored[i], 0, 3, 4, 0)) == CIA + 4u && all;
    check(all && cpu->gpr[3] == before && cpu->gpr[4] == BASE,
          "U1 cache and synchronisation forms only advance the pc");
    check(interp_unhandled() == count, "U2 they are not counted as unhandled");

    check(step(cpu, bcr_form(150, 0, 0, false)) == CIA + 4u && interp_unhandled() == count, "U3 isync is accepted");

    check(step(cpu, 4u << 26) == CIA + 4u && interp_unhandled() == count + 1u,
          "U4 an unknown primary opcode is counted and skipped");
    check(step(cpu, x_form(999, 0, 0, 0, 0)) == CIA + 4u && interp_unhandled() == count + 2u,
          "U5 an unknown extended opcode is counted and skipped");
    check(step(cpu, bcr_form(257, 0, 0, false)) == CIA + 4u && interp_unhandled() == count + 3u,
          "U6 an unknown branch-group opcode is counted and skipped");

    cpu->gpr[3] = 0x77u;
    mem_write32(cpu, BASE + 0x300u, 0x12345678u);
    interp_cache_control(cpu, 0, BASE + 0x300u, CIA);
    check(mem_read32(cpu, BASE + 0x300u) == 0x12345678u && cpu->gpr[3] == 0x77u && interp_unhandled() == count + 3u,
          "U7 cache maintenance changes nothing");
}

/** Tests the system call and the return from interrupt. */
static void test_exceptions(CPUState* cpu) {
    cpu->srr0 = 0;
    step(cpu, (17u << 26) | 2u);
    check(cpu->srr0 == CIA + 4u && cpu->pc != CIA + 4u, "E1 sc saves the next address and leaves for the vector");
    cpu->srr0 = 0x80004003u;
    cpu->srr1 = 0;
    check(step(cpu, bcr_form(50, 0, 0, false)) == 0x80004000u,
          "E2 rfi resumes at the saved address with the low bits clear");
}

int main(void) {
    CPUState cpu;
    if (!cpu_init(&cpu))
        return 2;

    test_immediates(&cpu);
    test_compare(&cpu);
    test_alu(&cpu);
    test_rotate(&cpu);
    test_branches(&cpu);
    test_memory(&cpu);
    test_special(&cpu);
    test_ignored_and_unhandled(&cpu);
    test_exceptions(&cpu);

    cpu_free(&cpu);
    return test_finish("interp test: all checks passed");
}
