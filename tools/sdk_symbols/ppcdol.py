# SPDX-License-Identifier: GPL-3.0-or-later
"""DOL loading, a minimal Gekko/Broadway decoder and static analysis (functions, call graph, data references)."""
import bisect
import struct


class Dol:
    """A loaded DOL: text and data sections mapped by virtual address."""

    def __init__(self, path):
        raw = open(path, 'rb').read()
        offsets = struct.unpack('>18I', raw[0:72])
        addrs = struct.unpack('>18I', raw[72:144])
        sizes = struct.unpack('>18I', raw[144:216])
        self.bss_addr, self.bss_size, self.entry = struct.unpack('>III', raw[216:228])
        self.sections = []
        for i in range(18):
            if sizes[i]:
                kind = 'text' if i < 7 else 'data'
                self.sections.append((addrs[i], addrs[i] + sizes[i], kind, raw[offsets[i]:offsets[i] + sizes[i]]))
        self.sections.sort()
        self.text = [s for s in self.sections if s[2] == 'text']
        self._starts = [s[0] for s in self.sections]

    def section_of(self, addr):
        """Returns the section tuple containing addr, or None."""
        i = bisect.bisect_right(self._starts, addr) - 1
        if i >= 0 and self.sections[i][0] <= addr < self.sections[i][1]:
            return self.sections[i]
        return None

    def is_text(self, addr):
        """True when addr lies in a text section."""
        s = self.section_of(addr)
        return s is not None and s[2] == 'text'

    def word(self, addr):
        """Reads a big-endian u32 at addr, or None when unmapped."""
        s = self.section_of(addr)
        if s is None or addr + 4 > s[1]:
            return None
        o = addr - s[0]
        return struct.unpack_from('>I', s[3], o)[0]

    def cstring(self, addr, limit=256):
        """Returns the printable NUL-terminated string at addr (at least 3 chars), or None."""
        s = self.section_of(addr)
        if s is None:
            return None
        o = addr - s[0]
        end = s[3].find(b'\0', o, o + limit)
        if end < 0 or end - o < 3:
            return None
        text = s[3][o:end]
        if any(c < 0x20 and c not in (9, 10, 13) or c > 0x7E for c in text):
            return None
        return text.decode('ascii')


def simm16(v):
    """Sign-extends a 16-bit immediate."""
    v &= 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


def branch_target(insn, addr):
    """Returns (kind, target) for b/bl/bc forms, else None. kind is 'b', 'bl', 'bc' or 'bcl'."""
    op = insn >> 26
    if op == 18:
        li = insn & 0x03FFFFFC
        if li & 0x02000000:
            li -= 0x04000000
        target = (li if insn & 2 else addr + li) & 0xFFFFFFFF
        return ('bl' if insn & 1 else 'b', target)
    if op == 16:
        bd = insn & 0xFFFC
        if bd & 0x8000:
            bd -= 0x10000
        target = (bd if insn & 2 else addr + bd) & 0xFFFFFFFF
        return ('bcl' if insn & 1 else 'bc', target)
    return None


def is_blr(insn):
    """True for an unconditional blr."""
    return insn == 0x4E800020


def is_bctr(insn):
    """True for an unconditional bctr."""
    return insn == 0x4E800420


def is_rfi(insn):
    """True for rfi."""
    return insn == 0x4C000064


def is_cond_return(insn):
    """True for conditional bclr/bcctr (does not end the function)."""
    return (insn >> 26) == 19 and ((insn >> 1) & 0x3FF) in (16, 528) and (insn & 0x03E00000) != 0x02800000


def writes_rd(op):
    """True when a primary opcode writes the register in the rD field."""
    return op in (7, 8, 12, 13, 14, 31, 32, 33, 34, 35, 40, 41, 42, 43, 46)


def find_sda_bases(dol):
    """Finds r2 and r13 base values from the lis/ori (or lis/addi) pairs in __init_registers."""
    bases = {}
    for start, end, _, data in dol.text:
        hi = {}
        for o in range(0, len(data), 4):
            insn = struct.unpack_from('>I', data, o)[0]
            op = insn >> 26
            rd = (insn >> 21) & 31
            ra = (insn >> 16) & 31
            if op == 15 and ra == 0 and rd in (2, 13):
                hi[rd] = (insn & 0xFFFF) << 16
            elif op in (24, 14) and rd in (2, 13) and ra == rd and rd in hi:
                lo = insn & 0xFFFF if op == 24 else simm16(insn)
                bases.setdefault(rd, (hi[rd] + lo) & 0xFFFFFFFF)
            if 2 in bases and 13 in bases:
                return bases
    return bases


class Analysis:
    """Function boundaries, bl call graph and per-function data references for a DOL."""

    def __init__(self, dol):
        self.dol = dol
        self.sda = find_sda_bases(dol)
        self.funcs = {}
        self.calls = {}
        self.refs = {}
        self._discover()
        self._starts = sorted(self.funcs)
        self.callers = {}
        for f, targets in self.calls.items():
            for t in targets:
                self.callers.setdefault(t, set()).add(f)

    def _text_words(self):
        for start, end, _, data in self.dol.text:
            for o in range(0, len(data), 4):
                yield start + o, struct.unpack_from('>I', data, o)[0]

    def _jump_table_targets(self, addr):
        """Recovers mwcc switch tables: lis/addi table, cmplwi bound, lwzx, mtctr, bctr."""
        regs = {}
        bound = None
        for back in range(1, 24):
            a = addr - back * 4
            insn = self.dol.word(a)
            if insn is None:
                break
            op = insn >> 26
            if op == 10 and bound is None:
                bound = insn & 0xFFFF
        lo_hi = {}
        table = None
        for back in range(24, 0, -1):
            a = addr - back * 4
            insn = self.dol.word(a)
            if insn is None:
                continue
            op = insn >> 26
            rd = (insn >> 21) & 31
            ra = (insn >> 16) & 31
            if op == 15 and ra == 0:
                lo_hi[rd] = (insn & 0xFFFF) << 16
            elif op == 14 and ra in lo_hi:
                regs[rd] = (lo_hi[ra] + simm16(insn)) & 0xFFFFFFFF
                table = regs[rd]
        if table is None or bound is None or bound > 512:
            return []
        out = []
        for i in range(bound + 1):
            t = self.dol.word(table + i * 4)
            if t is None or not self.dol.is_text(t) or t & 3:
                break
            out.append(t)
        return out

    def _walk(self, start, seeds_limit):
        """Walks one function from start; returns (end, call targets, data refs, tail-call targets)."""
        farthest = start
        addr = start
        calls = set()
        tails = set()
        refs = set()
        lis = {}
        while True:
            insn = self.dol.word(addr)
            if insn is None or not self.dol.is_text(addr) or addr >= seeds_limit:
                return addr, calls, refs, tails
            op = insn >> 26
            rd = (insn >> 21) & 31
            ra = (insn >> 16) & 31
            if op == 15 and ra == 0:
                lis[rd] = (insn & 0xFFFF) << 16
            elif op in (14, 24) and lis.get(ra) is not None:
                v = (lis[ra] + (simm16(insn) if op == 14 else insn & 0xFFFF)) & 0xFFFFFFFF
                refs.add(v)
                if op == 14:
                    lis[rd] = None
            elif 32 <= op <= 55 and lis.get(ra) is not None:
                refs.add((lis[ra] + simm16(insn)) & 0xFFFFFFFF)
            elif (op == 14 or 32 <= op <= 55) and ra in self.sda and ra in (2, 13):
                refs.add((self.sda[ra] + simm16(insn)) & 0xFFFFFFFF)
            if rd in lis and op != 15 and not (op in (14, 24) and ra == rd) and writes_rd(op):
                lis.pop(rd, None)
            bt = branch_target(insn, addr)
            if bt:
                kind, target = bt
                if kind in ('bl', 'bcl'):
                    if self.dol.is_text(target) and target != addr + 4:
                        calls.add(target)
                elif kind == 'bc':
                    if target > farthest:
                        farthest = target
                elif kind == 'b':
                    if start <= target <= max(farthest, addr) or (target > addr and target - addr < 0x80 and target <= seeds_limit):
                        if target > farthest:
                            farthest = target
                    else:
                        if self.dol.is_text(target):
                            tails.add(target)
                        if addr >= farthest:
                            return addr + 4, calls, refs, tails
            elif is_blr(insn) or is_rfi(insn):
                if addr >= farthest:
                    return addr + 4, calls, refs, tails
            elif is_bctr(insn):
                for t in self._jump_table_targets(addr):
                    if t > farthest:
                        farthest = t
                if addr >= farthest:
                    return addr + 4, calls, refs, tails
            addr += 4

    def _discover(self):
        """Seeds from entry, bl targets and text pointers in data, then fills gaps between functions."""
        seeds = {self.dol.entry}
        for addr, insn in self._text_words():
            bt = branch_target(insn, addr)
            if bt and bt[0] == 'bl' and self.dol.is_text(bt[1]) and bt[1] != addr + 4:
                seeds.add(bt[1])
        for start, end, kind, data in self.dol.sections:
            if kind != 'data':
                continue
            for o in range(0, len(data) - 3, 4):
                v = struct.unpack_from('>I', data, o)[0]
                if v & 3 == 0 and self.dol.is_text(v):
                    prev = self.dol.word(v - 4)
                    if prev is None or is_blr(prev) or prev == 0 or is_rfi(prev) or is_bctr(prev) or \
                            (branch_target(prev, v - 4) or ('',))[0] == 'b':
                        seeds.add(v)
        for start, end, _, _ in self.dol.text:
            seeds.add(start)
        self.seeds = set(seeds)
        pending = sorted(seeds)
        done = set()
        while pending:
            ordered = sorted(set(pending) - done)
            pending = []
            starts = sorted(set(self.funcs) | set(ordered))
            for s in ordered:
                if s in done:
                    continue
                done.add(s)
                i = bisect.bisect_right(starts, s)
                nxt = starts[i] if i < len(starts) else 0xFFFFFFFF
                sec = self.dol.section_of(s)
                limit = min(nxt, sec[1])
                end, calls, refs, tails = self._walk(s, limit)
                if end <= s:
                    continue
                self.funcs[s] = end - s
                self.calls[s] = calls
                self.refs[s] = refs
                for t in calls | tails:
                    if t not in done:
                        pending.append(t)
                gap = end
                while gap < sec[1] and self.dol.word(gap) == 0:
                    gap += 4
                if gap < sec[1] and gap not in done and gap not in self.funcs:
                    nb = bisect.bisect_left(starts, gap)
                    if nb >= len(starts) or starts[nb] != gap:
                        pending.append(gap)
        starts = sorted(self.funcs)
        for i, s in enumerate(starts):
            if i + 1 < len(starts) and s + self.funcs[s] > starts[i + 1]:
                self.funcs[s] = starts[i + 1] - s

    def func_at(self, addr):
        """Returns the start of the function containing addr, or None."""
        i = bisect.bisect_right(self._starts, addr) - 1
        if i >= 0 and addr < self._starts[i] + self.funcs[self._starts[i]]:
            return self._starts[i]
        return None

    def ordered(self):
        """Function starts in address order."""
        return self._starts

    def strings(self, func):
        """Strings referenced by a function."""
        out = []
        for r in sorted(self.refs.get(func, ())):
            s = self.dol.cstring(r)
            if s:
                out.append((r, s))
        return out
