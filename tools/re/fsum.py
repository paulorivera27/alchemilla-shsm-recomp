# SPDX-License-Identifier: GPL-3.0-or-later
"""Summarise functions of a DOL: fsum.py main.dol map[,map] addr...
For each address prints the function's size (up to the first blr followed by padding or a new prologue), the direct
calls with their map names, referenced C strings (lis/addi pairs) and the r13-relative offsets it reads and writes."""
import struct, sys
d = open(sys.argv[1], 'rb').read()
names = {}
for mp in sys.argv[2].split(','):
    for line in open(mp):
        if line.startswith('#') or not line.strip(): continue
        p = line.split()
        if len(p) >= 3: names[int(p[0], 16)] = p[2]
offs = struct.unpack('>18I', d[0:72]); addrs = struct.unpack('>18I', d[72:144]); sizes = struct.unpack('>18I', d[144:216])
def v2o(v):
    for o, a, s in zip(offs, addrs, sizes):
        if s and a <= v < a + s: return o + v - a
def word(v):
    o = v2o(v)
    return None if o is None else struct.unpack('>I', d[o:o + 4])[0]
def cstr(v):
    o = v2o(v)
    if o is None: return None
    e = d.find(b'\0', o, o + 80)
    s = d[o:e] if e > o else b''
    return s.decode() if len(s) >= 3 and all(32 <= c < 127 for c in s) else None
def s16(x): return x - 0x10000 if x & 0x8000 else x
for arg in sys.argv[3:]:
    start = int(arg, 16); pc = start; calls = []; strs = []; sda_r = set(); sda_w = set(); his = {}; far = start
    while True:
        w = word(pc)
        if w is None: break
        op = w >> 26
        if op == 18 and w & 1:
            off = w & 0x03FFFFFC
            if off & 0x02000000: off -= 0x04000000
            calls.append(pc + off)
        elif op == 18 or op == 16:
            off = (w & 0x03FFFFFC) if op == 18 else (w & 0xFFFC)
            if op == 18 and off & 0x02000000: off -= 0x04000000
            if op == 16 and off & 0x8000: off -= 0x10000
            far = max(far, pc + off)
        elif op == 15 and ((w >> 16) & 31) == 0:
            his[(w >> 21) & 31] = (w & 0xFFFF) << 16
        elif op == 14 and ((w >> 16) & 31) in his:
            s = cstr((his[(w >> 16) & 31] + s16(w & 0xFFFF)) & 0xFFFFFFFF)
            if s: strs.append(s)
        if op in (32, 33, 34, 35, 40, 41, 42, 43, 36, 37, 38, 39, 44, 45) and ((w >> 16) & 31) == 13:
            (sda_w if op in (36, 37, 38, 39, 44, 45) else sda_r).add(s16(w & 0xFFFF))
        if w == 0x4E800020 and pc >= far: break
        pc += 4
    size = pc + 4 - start
    print(f'{start:08x} size {size:#x} {names.get(start, "")}')
    print('  calls:', ' '.join(names.get(c, f'{c:08x}') for c in calls))
    if strs: print('  strings:', strs)
    print('  r13 reads:', ' '.join(f'{o:#x}' for o in sorted(sda_r)), '| writes:', ' '.join(f'{o:#x}' for o in sorted(sda_w)))
