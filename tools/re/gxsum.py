# SPDX-License-Identifier: GPL-3.0-or-later
"""Summarise graphics functions of a DOL: gxsum.py main.dol map[,map] addr...

For each address prints the function's size (as fsum.py finds it), its direct calls with map names, the argument
registers it reads before writing them, the writes to the write-gather pipe in program order, and the stores
through pointers loaded from r2-relative words.

Pipe writes are decoded where the value is a constant tracked through li/lis/ori/oris/addi (calls to register-save
helpers, whose first instruction stores through r11, keep the argument registers): a command byte (BP 0x61, CP 0x08,
XF 0x10) followed by its register or address. A BP register id is also taken from an oris that sets the top byte,
or from an rlwimi of a tracked constant into the top byte; other inserts show as '?'. Only d-form stores with
displacement -0x8000 from a register holding the pipe address 0xCC010000 count as pipe writes: other bases and
indexed stores are not seen.

The scan is linear: branches are not followed, so values that depend on a path show as '?'. Argument registers are
those read before any write on the linear path, so a register only written on a skipped branch can still be
missed. A b to a named function is a tail call and does not extend the scan. A BP word taken from a state word
([sda]+off) is shown as 'via <base><+/-off>'; its register id is learned from stores into that word of a value whose top
byte is known (a constant or an rlwimi of one) anywhere in the functions given, and then shown as
'<id> (via <base><+/-off>)'."""
import re
import struct
import sys

if len(sys.argv) < 4:
    sys.exit('usage: gxsum.py main.dol map[,map] addr...')
d = open(sys.argv[1], 'rb').read()
names = {}
for mp in sys.argv[2].split(','):
    for line in open(mp):
        if line.startswith('#') or not line.strip():
            continue
        p = line.split()
        if len(p) >= 3:
            names[int(p[0], 16)] = p[2]
offs = struct.unpack('>18I', d[0:72])
addrs = struct.unpack('>18I', d[72:144])
sizes = struct.unpack('>18I', d[144:216])
PIPE = 0xCC010000
LOGICAL = {28, 60, 124, 284, 316, 412, 444, 476, 24, 536, 792, 824, 26, 922, 954}


def via_text(key):
    """Formats a state word key (base, offset) as the base followed by the signed offset."""
    return f'{key[0]:#x}{key[1]:+#x}'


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


X_UPDATE = {55, 119, 311, 375, 183, 247, 439, 567, 631, 695, 759}
X_STORE = {151, 183, 215, 247, 407, 439, 150, 662, 918}
X_FLOAD = {535, 567, 599, 631}
X_FSTORE = {663, 695, 727, 759, 983}
X_CACHE = {86, 54, 470, 1014, 982, 278, 246, 598, 854}
X_ONE_SOURCE = {26, 922, 954, 824}


def dest(w):
    """Returns the general register an instruction writes, or None."""
    op = w >> 26
    rt, ra = (w >> 21) & 31, (w >> 16) & 31
    if op in (14, 15, 7, 8, 12, 13) or op in (32, 33, 34, 35, 40, 41, 42, 43, 46):
        return rt
    if op in (20, 21, 23, 24, 25, 26, 27, 28, 29):
        return ra
    if op == 31:
        xo = (w >> 1) & 0x3FF
        if xo in LOGICAL:
            return ra
        if xo in X_STORE or xo in X_FSTORE or xo in X_FLOAD or xo in X_CACHE or xo in (0, 32, 467, 144, 146):
            return None
        return rt
    return None


def reads(w):
    """Returns the general and float registers an instruction reads."""
    op = w >> 26
    rt, ra, rb = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
    g, f = set(), set()
    if op in (14, 15):
        if ra:
            g.add(ra)
    elif op in (20, 21, 23, 24, 25, 26, 27, 28, 29):
        g.add(rt)
        if op == 20:
            g.add(ra)
        elif op == 23:
            g.add(rb)
    elif op in (10, 11, 7, 8, 12, 13):
        g.add(ra)
    elif op in (32, 33, 34, 35, 40, 41, 42, 43, 46, 48, 49, 50, 51):
        if ra:
            g.add(ra)
    elif op in (36, 37, 38, 39, 44, 45, 47):
        g.add(rt)
        if ra:
            g.add(ra)
    elif op in (52, 53, 54, 55):
        if ra:
            g.add(ra)
        f.add(rt)
    elif op == 31:
        xo = (w >> 1) & 0x3FF
        if xo in (339, 371, 19, 83):
            pass
        elif xo in (467, 144, 146):
            g.add(rt)
        elif xo in LOGICAL:
            g.add(rt)
            if xo not in X_ONE_SOURCE:
                g.add(rb)
        elif xo in X_STORE:
            g.update((rt, rb))
            if ra:
                g.add(ra)
        elif xo in X_FSTORE:
            g.add(rb)
            if ra:
                g.add(ra)
            f.add(rt)
        else:
            g.add(rb)
            if ra:
                g.add(ra)
    elif op in (59, 63):
        f.update((ra, rb, (w >> 6) & 31))
    return g, f


def is_mr(w):
    """True for or rA, rS, rS (mr)."""
    return w >> 26 == 31 and (w >> 1) & 0x3FF == 444 and (w >> 21) & 31 == (w >> 11) & 31


def rotl(v, n):
    return ((v << n) | (v >> (32 - n))) & 0xFFFFFFFF if n else v


def summarise(start):
    pc = start
    far = start
    const, top, sda, src = {}, {}, {}, {}
    calls, pipe, stores = [], [], []
    written_g, written_f, args_g, args_f = set(), set(), set(), set()
    pending = None
    while True:
        w = word(pc)
        if w is None:
            break
        op = w >> 26
        rt, ra = (w >> 21) & 31, (w >> 16) & 31
        g, f = reads(w)
        args_g |= {r for r in g if 3 <= r <= 10 and r not in written_g}
        args_f |= {r for r in f if 1 <= r <= 8 and r not in written_f}
        if op == 18 and w & 1:
            off = w & 0x03FFFFFC
            if off & 0x02000000:
                off -= 0x04000000
            target = off & 0xFFFFFFFF if w & 2 else pc + off
            calls.append(target)
            first = word(target) or 0
            if first >> 26 == 36 and (first >> 16) & 31 == 11:
                pc += 4
                continue
            for r in [0] + list(range(3, 13)):
                const.pop(r, None)
                top.pop(r, None)
                sda.pop(r, None)
                src.pop(r, None)
            pending = None
            written_g |= set(range(3, 13))
            written_f |= set(range(1, 14))
        elif op in (16, 18):
            off = (w & 0x03FFFFFC) if op == 18 else (w & 0xFFFC)
            if op == 18 and off & 0x02000000:
                off -= 0x04000000
            if op == 16 and off & 0x8000:
                off -= 0x10000
            if not (op == 18 and (pc + off) in names):
                far = max(far, pc + off)
        if op in (36, 38, 44, 52, 54) and const.get(ra) == PIPE and s16(w & 0xFFFF) == -0x8000:
            kind = {36: 'w', 38: 'b', 44: 'h', 52: 'f32', 54: 'f64'}[op]
            value = const.get(rt) if op in (36, 38, 44) else None
            if kind == 'b' and value is not None and pending is None:
                cmd = value & 0xFF
                pending = {0x61: 'BP', 0x08: 'CP', 0x10: 'XF'}.get(cmd)
                pipe.append(pending or f'cmd {cmd:02x}')
                if pending == 'CP':
                    pending = 'CPREG'
            elif pending == 'CPREG' and kind == 'b':
                pipe[-1] += f' {value:02x}' if value is not None else ' ?'
                pending = 'CPVAL'
            elif pending == 'BP' and kind == 'w':
                bp = (value >> 24) if value is not None else top.get(rt)
                if bp is not None:
                    pipe[-1] += f' {bp:02x}'
                elif rt in src:
                    pipe[-1] += ' via ' + via_text(src[rt])
                else:
                    pipe[-1] += ' ?'
                pending = None
            elif pending == 'XF' and kind == 'w':
                if value is not None:
                    pipe[-1] += f' {value & 0xFFFF:04x} x{(value >> 16) + 1}'
                else:
                    pipe[-1] += ' ?'
                pending = None
            elif pending == 'CPVAL':
                pending = None
            else:
                pipe.append(f'data {kind}')
        elif op in (36, 37, 38, 39, 44, 45, 52, 53, 54, 55) and ra in sda:
            stores.append(f'[{sda[ra]:#x}]+{s16(w & 0xFFFF):#x}')
            if op == 36 and rt in top:
                TOPS.setdefault((sda[ra], s16(w & 0xFFFF)), set()).add(top[rt])
        r = dest(w)
        if r is not None and is_mr(w):
            for table in (const, top, sda, src):
                if rt in table:
                    table[r] = table[rt]
                else:
                    table.pop(r, None)
            written_g.add(r)
            pc += 4
            continue
        if r is not None:
            nv, nt = None, None
            if op == 14:
                nv = (s16(w & 0xFFFF) + (const[ra] if ra else 0)) & 0xFFFFFFFF if (ra == 0 or ra in const) else None
            elif op == 15:
                nv = ((w & 0xFFFF) << 16) + (const[ra] if ra else 0) & 0xFFFFFFFF if (ra == 0 or ra in const) else None
            elif op == 24 and rt in const:
                nv = const[rt] | (w & 0xFFFF)
            elif op == 25:
                if rt in const:
                    nv = const[rt] | ((w & 0xFFFF) << 16)
                elif (w & 0xFF) == 0 and (w & 0xFF00):
                    nt = (w >> 8) & 0xFF
            elif op == 20 and ((w >> 6) & 31) > 7:
                nt = top.get(ra)
            elif op == 20 and ((w >> 6) & 31) == 0 and ((w >> 1) & 31) >= 7 and rt in const:
                nt = rotl(const[rt], (w >> 11) & 31) >> 24
            elif op == 24 and rt in top:
                nt = top[rt]
            elif op == 32 and ra in sda:
                keep = (sda[ra], s16(w & 0xFFFF))
                const.pop(r, None)
                top.pop(r, None)
                sda.pop(r, None)
                src[r] = keep
                written_g.add(r)
                pc += 4
                continue
            elif op == 32 and ra == 2:
                src.pop(r, None)
                sda[r] = s16(w & 0xFFFF)
                written_g.add(r)
                const.pop(r, None)
                top.pop(r, None)
                pc += 4
                continue
            keep_src = src.get(r) if (op == 20 and ((w >> 6) & 31) > 7) or (op == 24 and rt == r) else None
            if op == 24 and rt in src and rt != r:
                keep_src = src[rt]
            const.pop(r, None)
            top.pop(r, None)
            sda.pop(r, None)
            src.pop(r, None)
            if keep_src is not None:
                src[r] = keep_src
            if nv is not None:
                const[r] = nv
                if nv >> 24:
                    top[r] = nv >> 24
            if nt is not None:
                top[r] = nt
            written_g.add(r)
        if op in (48, 49, 50, 51, 59, 63) or (op == 31 and ((w >> 1) & 0x3FF) in X_FLOAD):
            written_f.add(rt)
        if (op in (33, 35, 37, 39, 41, 43, 45, 49, 51, 53, 55) or (op == 31 and ((w >> 1) & 0x3FF) in X_UPDATE)) and ra:
            for table in (const, top, sda, src):
                table.pop(ra, None)
            written_g.add(ra)
        if w == 0x4E800020 and pc >= far:
            break
        pc += 4
    return pc + 4 - start, calls, pipe, stores, args_g, args_f


TOPS = {}
results = [(int(a, 16), summarise(int(a, 16))) for a in sys.argv[3:]]


def known(text):
    for key, tops in TOPS.items():
        tag = re.compile(re.escape(' via ' + via_text(key)) + r'(?![0-9a-fx])')
        if len(tops) == 1:
            text = tag.sub(f' {next(iter(tops)):02x} (via {via_text(key)})', text)
    return text


for start, (size, calls, pipe, stores, args_g, args_f) in results:
    pipe = [known(p) for p in pipe]
    print(f'{start:08x} size {size:#x} {names.get(start, "")}')
    print('  args:', ' '.join(f'r{r}' for r in sorted(args_g)), ' '.join(f'f{r}' for r in sorted(args_f)))
    print('  calls:', ' '.join(names.get(c, f'{c:08x}') for c in calls))
    print('  pipe:', ', '.join(pipe) if pipe else '-')
    print('  state stores:', ' '.join(sorted(set(stores))) if stores else '-')
