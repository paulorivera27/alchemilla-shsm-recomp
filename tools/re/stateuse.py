# SPDX-License-Identifier: GPL-3.0-or-later
"""List every access to a state block reached through a pointer word in the r2 small-data area:
stateuse.py main.dol map[,map] pointer_offset block_size

pointer_offset is the signed r2-relative offset of the word that holds the block's address. Each lwz of that word
starts a linear forward scan to the end of the function (the next map symbol or stwu r1 prologue). The register that
got the pointer is followed through mr, addi and add (an add of an untracked register marks the result as indexed); d-form loads and stores through it are reported with the block
offset and width. Indexed accesses, stores of the pointer itself and any other use (an argument to a call, an add)
are reported as 'indexed', 'escape-store' and 'escape' with the offset the register held, so the coverage gaps are
visible. A bl, bctrl or bclrl ends tracking of the volatile registers (r0, r3-r12); a tracked argument register at
such a call is reported as an escape into the callee. Float loads do not end tracking of a general register; lmw ends
it for every register it loads. Branches are not followed, so a register can stay tracked on a path where it is not
(a false reader, never a missed one), and a pointer reloaded through some other register is missed.

Direct references to the block (lis followed by addi/ori/a d-form access in the next 16 instructions that lands inside
[block, block + block_size)) are reported as 'direct'; the block address is the pointer word's initial value.

Output: one tab-separated line per access: function start, function name ('?' if unnamed), access address, kind
(r, w; r+i and w+i through a register that had an index added, so the offset is
the array's base; indexed, escape, escape-store, direct), block offset, width in bytes (0 when unknown), and for escapes the
callee name when there is one."""
import struct
import sys

if len(sys.argv) < 5:
    sys.exit('usage: stateuse.py main.dol map[,map] pointer_offset block_size')
d = open(sys.argv[1], 'rb').read()
names = {}
for mp in sys.argv[2].split(','):
    for line in open(mp):
        if line.startswith('#') or not line.strip():
            continue
        p = line.split()
        if len(p) >= 3:
            names[int(p[0], 16)] = p[2]
ptr_off = int(sys.argv[3], 16) & 0xFFFF
block_size = int(sys.argv[4], 16)
offs = struct.unpack('>18I', d[0:72])
addrs = struct.unpack('>18I', d[72:144])
sizes = struct.unpack('>18I', d[144:216])
TEXT = [(o, a, s) for o, a, s in zip(offs[:7], addrs[:7], sizes[:7]) if s]

LOADS = {32: 4, 33: 4, 34: 1, 35: 1, 40: 2, 41: 2, 42: 2, 43: 2, 46: 0, 48: 4, 49: 4, 50: 8, 51: 8}
STORES = {36: 4, 37: 4, 38: 1, 39: 1, 44: 2, 45: 2, 47: 0, 52: 4, 53: 4, 54: 8, 55: 8}
UPDATE = {33, 35, 41, 43, 49, 51, 37, 39, 45, 53, 55}
PSQ = {56: 'r', 57: 'r', 60: 'w', 61: 'w'}
VOLATILE = {0} | set(range(3, 13))


def v2o(v):
    for o, a, s in zip(offs, addrs, sizes):
        if s and a <= v < a + s:
            return o + v - a
    return None


def word(v):
    o = v2o(v)
    return None if o is None or o + 4 > len(d) else struct.unpack('>I', d[o:o + 4])[0]


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


def find_r2():
    """Returns the r2 value set by the first lis r2 / ori-or-addi r2 pair in the text sections."""
    for o, a, s in TEXT:
        for i in range(0, s - 4, 4):
            w = struct.unpack('>I', d[o + i:o + i + 4])[0]
            if w >> 16 == 0x3C40:
                for j in range(1, 4):
                    n = struct.unpack('>I', d[o + i + 4 * j:o + i + 4 * j + 4])[0]
                    if n >> 16 == 0x6042:
                        return ((w & 0xFFFF) << 16) | (n & 0xFFFF)
                    if n >> 16 == 0x3842:
                        return (((w & 0xFFFF) << 16) + s16(n & 0xFFFF)) & 0xFFFFFFFF
    return None


starts = set(a for a in names if word(a) is not None)
for o, a, s in TEXT:
    for i in range(0, s, 4):
        w = struct.unpack('>I', d[o + i:o + i + 4])[0]
        if w >> 16 == 0x9421:
            starts.add(a + i)
starts = sorted(starts)


def func_of(addr):
    lo, hi = 0, len(starts)
    while lo < hi:
        mid = (lo + hi) // 2
        if starts[mid] <= addr:
            lo = mid + 1
        else:
            hi = mid
    return starts[lo - 1] if lo else None


def func_end(addr):
    lo, hi = 0, len(starts)
    while lo < hi:
        mid = (lo + hi) // 2
        if starts[mid] <= addr:
            lo = mid + 1
        else:
            hi = mid
    return starts[lo] if lo < len(starts) else addr + 0x4000


out = []


def emit(at, kind, off, width, extra=''):
    f = func_of(at)
    out.append((f or 0, names.get(f, '?'), at, kind, off, width, extra))


indexed = {}


def scan(start, reg):
    track = {reg: 0}
    indexed.clear()
    end = min(func_end(start), start + 0x4000)
    pc = start + 4
    while pc < end and track:
        w = word(pc)
        if w is None:
            break
        op = w >> 26
        rt, ra, rb = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        handled = False
        if op in LOADS and ra in track:
            emit(pc, 'r+i' if indexed.get(ra) else 'r', track[ra] + s16(w & 0xFFFF), LOADS[op])
            handled = True
            if op in UPDATE:
                track[ra] += s16(w & 0xFFFF)
        elif op in STORES and (ra in track or rt in track):
            if rt in track and op not in (47,) and op < 52:
                emit(pc, 'escape-store', track[rt], 0)
            if ra in track:
                emit(pc, 'w+i' if indexed.get(ra) else 'w', track[ra] + s16(w & 0xFFFF), STORES[op])
                if op in UPDATE:
                    track[ra] += s16(w & 0xFFFF)
            handled = True
        elif op in PSQ and ra in track:
            disp = w & 0xFFF
            disp = disp - 0x1000 if disp & 0x800 else disp
            emit(pc, PSQ[op] + ('+i' if indexed.get(ra) else ''), track[ra] + disp, 8)
            handled = True
        elif op == 14 and ra in track:
            new = track[ra] + s16(w & 0xFFFF)
            indexed[rt] = indexed.get(ra, False)
            track[rt] = new
            pc += 4
            continue
        elif op == 31 and (w >> 1) & 0x3FF == 444 and rt == rb and rt in track:
            track[ra] = track[rt]
            indexed[ra] = indexed.get(rt, False)
            pc += 4
            continue
        elif op == 31 and (w >> 1) & 0x3FF == 266 and (ra in track) != (rb in track):
            base = ra if ra in track else rb
            track[rt] = track[base]
            indexed[rt] = True
            pc += 4
            continue
        elif (op == 18 or (op == 19 and (w >> 1) & 0x3FF in (16, 528))) and w & 1:
            if op == 18:
                callee = (pc + ((w & 0x3FFFFFC) - (0x4000000 if w & 0x2000000 else 0))) & 0xFFFFFFFF
                target = names.get(callee, f'{callee:08x}')
            else:
                target = 'indirect call'
            for r in sorted(track):
                if 3 <= r <= 10:
                    emit(pc, 'escape', track[r], 0, target)
            for r in VOLATILE:
                track.pop(r, None)
            pc += 4
            continue
        elif op == 31:
            xo = (w >> 1) & 0x3FF
            if ra in track or rb in track:
                emit(pc, 'indexed' if xo in (23, 55, 87, 119, 279, 311, 343, 375, 535, 567, 599, 631, 151, 183, 215,
                                             247, 407, 439, 663, 695, 727, 759, 983) else 'escape',
                     track.get(ra, track.get(rb, 0)), 0)
                handled = True
            elif rt in track and xo not in (339, 371, 19, 83):
                emit(pc, 'escape', track[rt], 0)
                handled = True
        if not handled:
            for r in list(track):
                uses = False
                if op in (7, 8, 10, 11, 12, 13, 15) and ra == r:
                    uses = True
                elif op in (20, 21, 23, 24, 25, 26, 27, 28, 29) and rt == r:
                    uses = True
                if uses:
                    emit(pc, 'escape', track[r], 0)
        dst = None
        if op == 46:
            for r in range(rt, 32):
                track.pop(r, None)
        elif op in (14, 15, 7, 8, 12, 13) or (op in LOADS and op < 48):
            dst = rt
        elif op in (20, 21, 23, 24, 25, 26, 27, 28, 29):
            dst = ra
        elif op == 31:
            xo = (w >> 1) & 0x3FF
            if xo in (28, 60, 124, 284, 316, 412, 444, 476, 24, 536, 792, 824, 26, 922, 954):
                dst = ra
            elif xo not in (151, 183, 215, 247, 407, 439, 150, 662, 918, 663, 695, 727, 759, 983, 0, 32, 467, 144,
                            146, 86, 54, 470, 1014, 982, 278, 246, 598, 854, 535, 567, 599, 631):
                dst = rt
        if dst is not None and dst in track and not (op in UPDATE and dst == ra):
            del track[dst]
        pc += 4


r2 = find_r2()
block = word((r2 + s16(ptr_off)) & 0xFFFFFFFF) if r2 is not None else None
print(f'# r2 {r2:#010x} pointer word {(r2 + s16(ptr_off)) & 0xFFFFFFFF:#010x} block {block:#010x}'
      if block is not None else '# r2 or the pointer word not found')
for o, a, s in TEXT:
    for i in range(0, s, 4):
        w = struct.unpack('>I', d[o + i:o + i + 4])[0]
        op, rt, ra = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        if ra == 2 and (w & 0xFFFF) == ptr_off:
            if op == 32:
                scan(a + i, rt)
            else:
                emit(a + i, 'escape', 0, 0, 'pointer word access other than lwz')
        if block is not None and w >> 16 & 0xFC1F == 0x3C00:
            hi = (w & 0xFFFF) << 16
            for j in range(1, 17):
                n = word(a + i + 4 * j)
                if n is None:
                    break
                nop, nra = n >> 26, (n >> 16) & 31
                if nra != rt:
                    continue
                val = (hi + s16(n & 0xFFFF)) & 0xFFFFFFFF if nop != 24 else hi | (n & 0xFFFF)
                if nop in (14, 24) or nop in LOADS or nop in STORES:
                    if block <= val < block + block_size:
                        emit(a + i, 'direct', val - block, 0)
                    break
for f, name, at, kind, off, width, extra in sorted(out, key=lambda e: (e[4], e[2])):
    print(f'{f:08x}\t{name}\t{at:08x}\t{kind}\t{off:#x}\t{width}\t{extra}')
