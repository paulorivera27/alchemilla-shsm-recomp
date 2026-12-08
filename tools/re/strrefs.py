# SPDX-License-Identifier: GPL-3.0-or-later
"""C strings referenced by lis/addi pairs or r13/r2-relative addi in [lo,hi): strrefs.py main.dol lo hi r13 r2

r13 and r2 are the small-data base addresses of the game (hex); read them from the game, never hardcode them."""
import struct, sys
d = open(sys.argv[1], 'rb').read()
offs = struct.unpack('>18I', d[0:72]); addrs = struct.unpack('>18I', d[72:144]); sizes = struct.unpack('>18I', d[144:216])
def v2o(v):
    for o, a, s in zip(offs, addrs, sizes):
        if s and a <= v < a + s: return o + v - a
def cstr(v):
    o = v2o(v)
    if o is None: return None
    e = d.find(b'\0', o, o + 120)
    s = d[o:e] if e > o else b''
    if len(s) >= 4 and all(32 <= c < 127 for c in s): return s.decode()
lo, hi = int(sys.argv[2], 16), int(sys.argv[3], 16)
R13, R2 = int(sys.argv[4], 16), int(sys.argv[5], 16)
his, seen = {}, set()
for v in range(lo, hi, 4):
    o = v2o(v)
    if o is None: continue
    w = struct.unpack('>I', d[o:o+4])[0]
    op, rd, ra, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
    simm = imm - 0x10000 if imm & 0x8000 else imm
    t = None
    if op == 15 and ra == 0: his[rd] = imm << 16
    elif op == 14 and ra in his: t = (his[ra] + simm) & 0xFFFFFFFF
    elif op == 14 and ra in (13, 2): t = ((R13 if ra == 13 else R2) + simm) & 0xFFFFFFFF
    if t is not None:
        s = cstr(t)
        if s and s not in seen: seen.add(s); print(f'{v:08x} {s}')
