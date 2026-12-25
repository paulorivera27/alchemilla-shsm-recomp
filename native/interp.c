// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from the fallback interpreter of the chainbound project at 081d55b (same author, GPL-3.0-or-later).
#include "interp.h"

#include "locked_cache.h"
#include "state_io.h"
#include "timers.h"

#include <stdio.h>

#define SPR_COUNT 1024u
#define SPR_DEC 22u
#define SPR_PVR 287u
#define PVR_BROADWAY 0x00087102u

#define CR_LT 8u
#define CR_GT 4u
#define CR_EQ 2u
#define CR_SO 1u
#define XER_SO 0x80000000u
#define XER_CA 0x20000000u

#define CACHE_LINE 32u
#define REPORT_MAX 32u

static u32 g_spr[SPR_COUNT];
static u64 g_unhandled;
static u32 g_reported;

u32 interp_spr_read(CPUState* cpu, u16 spr, u32 cia) {
    (void)cia;
    u32 dma = 0;
    if (locked_cache_spr_read(spr, &dma))
        return dma;
    if (spr == SPR_PVR)
        return PVR_BROADWAY;
    if (spr == SPR_DEC)
        return timers_dec_read(cpu);
    return spr < SPR_COUNT ? g_spr[spr] : 0;
}

void interp_spr_write(CPUState* cpu, u16 spr, u32 value, u32 cia) {
    (void)cia;
    if (locked_cache_spr_write(cpu, spr, value))
        return;
    if (spr == SPR_DEC)
        timers_dec_write(cpu, value);
    if (spr < SPR_COUNT)
        g_spr[spr] = value;
}

void interp_cache_control(CPUState* cpu, u8 operation, u32 ea, u32 cia) {
    (void)cpu;
    (void)operation;
    (void)ea;
    (void)cia;
}

u64 interp_unhandled(void) {
    return g_unhandled;
}

/** Counts an instruction that was skipped, printing the first few. */
static void unhandled(u32 raw, u32 cia) {
    g_unhandled++;
    if (g_reported < REPORT_MAX) {
        g_reported++;
        fprintf(stderr, "[interp] unhandled instruction %08x at %08x\n", raw, cia);
    }
}

/** Writes a 4-bit condition field. */
static void set_cr_field(CPUState* cpu, u32 field, u32 bits) {
    const u32 shift = 4u * (7u - field);
    cpu->cr = (cpu->cr & ~(0xFu << shift)) | (bits << shift);
}

/** Sets a condition field from a signed comparison. */
static void compare_signed(CPUState* cpu, u32 field, s32 a, s32 b) {
    u32 bits = a < b ? CR_LT : a > b ? CR_GT : CR_EQ;
    if (cpu->xer & XER_SO)
        bits |= CR_SO;
    set_cr_field(cpu, field, bits);
}

/** Sets a condition field from an unsigned comparison. */
static void compare_unsigned(CPUState* cpu, u32 field, u32 a, u32 b) {
    u32 bits = a < b ? CR_LT : a > b ? CR_GT : CR_EQ;
    if (cpu->xer & XER_SO)
        bits |= CR_SO;
    set_cr_field(cpu, field, bits);
}

/** Sets or clears the carry bit. */
static void set_carry(CPUState* cpu, bool carry) {
    cpu->xer = carry ? cpu->xer | XER_CA : cpu->xer & ~XER_CA;
}

/** Returns the rotate mask with ones from bit mb through bit me (big-endian bit numbers), wrapping. */
static u32 rotate_mask(u32 mb, u32 me) {
    const u32 begin = 0xFFFFFFFFu >> mb;
    const u32 end = 0xFFFFFFFFu << (31u - me);
    return mb <= me ? begin & end : begin | end;
}

static u32 rotl(u32 value, u32 n) {
    n &= 31u;
    return n ? (value << n) | (value >> (32u - n)) : value;
}

/** Evaluates the BO/BI condition of a conditional branch, decrementing CTR when BO asks for it. */
static bool branch_taken(CPUState* cpu, u32 bo, u32 bi) {
    bool ctr_ok = true;
    if (!(bo & 4u)) {
        cpu->ctr--;
        ctr_ok = (cpu->ctr != 0) != ((bo & 2u) != 0);
    }
    const bool bit = (cpu->cr >> (31u - bi)) & 1u;
    const bool cond_ok = (bo & 16u) || bit == ((bo & 8u) != 0);
    return ctr_ok && cond_ok;
}

/** Integer loads and stores with a 16-bit displacement, primary opcodes 32-47. */
static void load_store(CPUState* cpu, u32 primary, u32 rd, u32 ra, s32 d) {
    const bool update = (primary & 1u) && primary < 46u;
    const u32 ea = ((ra || update) ? cpu->gpr[ra] : 0u) + (u32)d;
    switch (primary & ~1u) {
    case 32:
        cpu->gpr[rd] = mem_read32(cpu, ea);
        break;
    case 34:
        cpu->gpr[rd] = mem_read8(cpu, ea);
        break;
    case 36:
        mem_write32(cpu, ea, cpu->gpr[rd]);
        break;
    case 38:
        mem_write8(cpu, ea, (u8)cpu->gpr[rd]);
        break;
    case 40:
        cpu->gpr[rd] = mem_read16(cpu, ea);
        break;
    case 42:
        cpu->gpr[rd] = (u32)(s32)(s16)mem_read16(cpu, ea);
        break;
    case 44:
        mem_write16(cpu, ea, (u16)cpu->gpr[rd]);
        break;
    case 46:
        for (u32 r = rd, at = ea; r < 32u; r++, at += 4u) {
            if (primary == 46u)
                cpu->gpr[r] = mem_read32(cpu, at);
            else
                mem_write32(cpu, at, cpu->gpr[r]);
        }
        return;
    }
    if (update)
        cpu->gpr[ra] = ea;
}

/** Primary opcode 31. Returns false when the extended opcode is not implemented. */
static bool extended(CPUState* cpu, u32 raw, u32 cia) {
    const u32 rd = (raw >> 21) & 0x1Fu;
    const u32 ra = (raw >> 16) & 0x1Fu;
    const u32 rb = (raw >> 11) & 0x1Fu;
    const u32 xo = (raw >> 1) & 0x3FFu;
    const bool rc = raw & 1u;
    const u32 spr = ra | (rb << 5);
    const u32 ea = (ra ? cpu->gpr[ra] : 0u) + cpu->gpr[rb];
    const u32 a = cpu->gpr[ra];
    const u32 b = cpu->gpr[rb];
    const u32 s = cpu->gpr[rd];
    u32 result = 0;
    bool to_ra = false;
    bool to_rd = false;

    switch (xo) {
    case 0:
        compare_signed(cpu, rd >> 2, (s32)a, (s32)b);
        return true;
    case 32:
        compare_unsigned(cpu, rd >> 2, a, b);
        return true;
    case 19:
        cpu->gpr[rd] = cpu->cr;
        return true;
    case 83:
        cpu->gpr[rd] = cpu->msr;
        return true;
    case 146:
        cpu->msr = s;
        return true;
    case 144: {
        const u32 crm = (raw >> 12) & 0xFFu;
        u32 mask = 0;
        for (u32 i = 0; i < 8u; i++)
            if (crm & (1u << i))
                mask |= 0xFu << (i * 4u);
        cpu->cr = (cpu->cr & ~mask) | (s & mask);
        return true;
    }
    case 339:
        cpu->gpr[rd] = ppc_mfspr(cpu, (u16)spr, cia);
        return true;
    case 467:
        ppc_mtspr(cpu, (u16)spr, s, cia);
        return true;
    case 371:
        cpu->gpr[rd] = ppc_mftb(cpu, (u16)spr, cia);
        return true;
    case 210:
        cpu->sr[ra & 15u] = s;
        return true;
    case 595:
        cpu->gpr[rd] = cpu->sr[ra & 15u];
        return true;
    case 54:
    case 86:
    case 246:
    case 278:
    case 470:
    case 758:
    case 982:
    case 598:
    case 854:
    case 566:
    case 306:
        return true;
    case 512:
        set_cr_field(cpu, rd >> 2, cpu->xer >> 28);
        cpu->xer &= 0x0FFFFFFFu;
        return true;
    case 1014:
        for (u32 i = 0; i < CACHE_LINE; i++)
            mem_write8(cpu, (ea & ~(CACHE_LINE - 1u)) + i, 0);
        return true;
    case 23:
        cpu->gpr[rd] = mem_read32(cpu, ea);
        return true;
    case 55:
        cpu->gpr[rd] = mem_read32(cpu, a + b);
        cpu->gpr[ra] = a + b;
        return true;
    case 87:
        cpu->gpr[rd] = mem_read8(cpu, ea);
        return true;
    case 279:
        cpu->gpr[rd] = mem_read16(cpu, ea);
        return true;
    case 151:
        mem_write32(cpu, ea, s);
        return true;
    case 183:
        mem_write32(cpu, a + b, s);
        cpu->gpr[ra] = a + b;
        return true;
    case 215:
        mem_write8(cpu, ea, (u8)s);
        return true;
    case 407:
        mem_write16(cpu, ea, (u16)s);
        return true;
    case 266:
        result = a + b;
        to_rd = true;
        break;
    case 40:
        result = b - a;
        to_rd = true;
        break;
    case 8:
        result = b - a;
        set_carry(cpu, b >= a);
        to_rd = true;
        break;
    case 10:
        result = a + b;
        set_carry(cpu, result < a);
        to_rd = true;
        break;
    case 104:
        result = 0u - a;
        to_rd = true;
        break;
    case 235:
        result = a * b;
        to_rd = true;
        break;
    case 459:
        result = b ? a / b : 0u;
        to_rd = true;
        break;
    case 491:
        result = (b && !(a == 0x80000000u && b == 0xFFFFFFFFu)) ? (u32)((s32)a / (s32)b) : 0u;
        to_rd = true;
        break;
    case 28:
        result = s & b;
        to_ra = true;
        break;
    case 60:
        result = s & ~b;
        to_ra = true;
        break;
    case 444:
        result = s | b;
        to_ra = true;
        break;
    case 412:
        result = s | ~b;
        to_ra = true;
        break;
    case 316:
        result = s ^ b;
        to_ra = true;
        break;
    case 124:
        result = ~(s | b);
        to_ra = true;
        break;
    case 476:
        result = ~(s & b);
        to_ra = true;
        break;
    case 284:
        result = ~(s ^ b);
        to_ra = true;
        break;
    case 24:
        result = (b & 0x20u) ? 0u : s << (b & 0x1Fu);
        to_ra = true;
        break;
    case 536:
        result = (b & 0x20u) ? 0u : s >> (b & 0x1Fu);
        to_ra = true;
        break;
    case 792:
    case 824: {
        const u32 n = xo == 824 ? rb : (b & 0x3Fu);
        if (n > 31u) {
            result = (s32)s < 0 ? 0xFFFFFFFFu : 0u;
            set_carry(cpu, (s32)s < 0);
        } else {
            result = (u32)((s32)s >> n);
            set_carry(cpu, (s32)s < 0 && n && (s << (32u - n)) != 0);
        }
        to_ra = true;
        break;
    }
    case 26:
        result = s ? (u32)__builtin_clz(s) : 32u;
        to_ra = true;
        break;
    case 954:
        result = (u32)(s32)(s8)s;
        to_ra = true;
        break;
    case 922:
        result = (u32)(s32)(s16)s;
        to_ra = true;
        break;
    default:
        return false;
    }
    if (to_rd)
        cpu->gpr[rd] = result;
    if (to_ra)
        cpu->gpr[ra] = result;
    if (rc)
        compare_signed(cpu, 0, (s32)result, 0);
    return true;
}

void interp_instruction(CPUState* cpu, u32 raw, u32 cia) {
    const u32 primary = raw >> 26;
    const u32 rd = (raw >> 21) & 0x1Fu;
    const u32 ra = (raw >> 16) & 0x1Fu;
    const u32 rb = (raw >> 11) & 0x1Fu;
    const u32 uimm = raw & 0xFFFFu;
    const s32 simm = (s32)(s16)uimm;
    const u32 a = cpu->gpr[ra];
    const u32 s = cpu->gpr[rd];
    u32 next = cia + 4u;

    cpu->pc = cia;
    if (primary >= 32u && primary <= 47u) {
        load_store(cpu, primary, rd, ra, simm);
        cpu->pc = next;
        return;
    }
    switch (primary) {
    case 7:
        cpu->gpr[rd] = (u32)((s32)a * simm);
        break;
    case 8:
        cpu->gpr[rd] = (u32)simm - a;
        set_carry(cpu, (u32)simm >= a);
        break;
    case 10:
        compare_unsigned(cpu, rd >> 2, a, uimm);
        break;
    case 11:
        compare_signed(cpu, rd >> 2, (s32)a, simm);
        break;
    case 12:
    case 13:
        cpu->gpr[rd] = a + (u32)simm;
        set_carry(cpu, cpu->gpr[rd] < a);
        if (primary == 13u)
            compare_signed(cpu, 0, (s32)cpu->gpr[rd], 0);
        break;
    case 14:
        cpu->gpr[rd] = (ra ? a : 0u) + (u32)simm;
        break;
    case 15:
        cpu->gpr[rd] = (ra ? a : 0u) + (uimm << 16);
        break;
    case 16: {
        const u32 target = (raw & 2u ? 0u : cia) + (u32)(s32)(s16)(raw & 0xFFFCu);
        const bool taken = branch_taken(cpu, rd, ra);
        if (raw & 1u)
            cpu->lr = cia + 4u;
        if (taken)
            next = target;
        break;
    }
    case 17:
        ppc_system_call_exception(cpu, cia);
        return;
    case 18: {
        u32 offset = raw & 0x03FFFFFCu;
        if (offset & 0x02000000u)
            offset |= 0xFC000000u;
        if (raw & 1u)
            cpu->lr = cia + 4u;
        next = (raw & 2u ? 0u : cia) + offset;
        break;
    }
    case 19: {
        const u32 xo = (raw >> 1) & 0x3FFu;
        if (xo == 50u) {
            ppc_rfi(cpu, cia);
            return;
        }
        if (xo == 16u || xo == 528u) {
            const u32 target = (xo == 16u ? cpu->lr : cpu->ctr) & ~3u;
            const bool taken = branch_taken(cpu, xo == 16u ? rd : rd | 4u, ra);
            if (raw & 1u)
                cpu->lr = cia + 4u;
            if (taken)
                next = target;
        } else if (xo != 150u) {
            unhandled(raw, cia);
        }
        break;
    }
    case 20: {
        const u32 mask = rotate_mask((raw >> 6) & 0x1Fu, (raw >> 1) & 0x1Fu);
        cpu->gpr[ra] = (rotl(s, rb) & mask) | (a & ~mask);
        if (raw & 1u)
            compare_signed(cpu, 0, (s32)cpu->gpr[ra], 0);
        break;
    }
    case 21:
    case 23: {
        const u32 n = primary == 21u ? rb : cpu->gpr[rb];
        cpu->gpr[ra] = rotl(s, n) & rotate_mask((raw >> 6) & 0x1Fu, (raw >> 1) & 0x1Fu);
        if (raw & 1u)
            compare_signed(cpu, 0, (s32)cpu->gpr[ra], 0);
        break;
    }
    case 24:
        cpu->gpr[ra] = s | uimm;
        break;
    case 25:
        cpu->gpr[ra] = s | (uimm << 16);
        break;
    case 26:
        cpu->gpr[ra] = s ^ uimm;
        break;
    case 27:
        cpu->gpr[ra] = s ^ (uimm << 16);
        break;
    case 28:
        cpu->gpr[ra] = s & uimm;
        compare_signed(cpu, 0, (s32)cpu->gpr[ra], 0);
        break;
    case 29:
        cpu->gpr[ra] = s & (uimm << 16);
        compare_signed(cpu, 0, (s32)cpu->gpr[ra], 0);
        break;
    case 31:
        if (!extended(cpu, raw, cia))
            unhandled(raw, cia);
        break;
    default:
        unhandled(raw, cia);
        break;
    }
    if (cpu->pc == cia)
        cpu->pc = next;
}

void interp_state(StateIo* io) {
    state_begin(io, "spr", 1);
    STATE_VALUE(io, g_spr);
    state_end(io);
}
