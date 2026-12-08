# SPDX-License-Identifier: GPL-3.0-or-later
"""Direct calls (bl) into [lo,hi) from code outside it, grouped by target, with caller function starts:
xcalls.py main.dol map[,map] lo hi [exclude_lo-exclude_hi,...]"""
import struct, sys, collections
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
    return None if o is None else struct.unpack('>I', d[o:o+4])[0]
lo, hi = int(sys.argv[3], 16), int(sys.argv[4], 16)
excl = [(lo, hi)]
for r in (sys.argv[5].split(',') if len(sys.argv) > 5 else []):
    a, b = r.split('-'); excl.append((int(a, 16), int(b, 16)))
def fstart(addr):
    v = addr
    while v > addr - 0x8000:
        w = word(v)
        if w is not None and (w >> 16) == 0x9421: return v
        v -= 4
    return addr
calls = collections.defaultdict(list)
for k in range(7):
    o, a, s = offs[k], addrs[k], sizes[k]
    if not s: continue
    for i in range(0, s, 4):
        w = struct.unpack('>I', d[o+i:o+i+4])[0]
        if (w >> 26) == 18 and (w & 1) == 1:
            li = w & 0x03FFFFFC
            if li & 0x02000000: li -= 0x04000000
            t = ((0 if w & 2 else a + i) + li) & 0xFFFFFFFF
            src = a + i
            if lo <= t < hi and not any(x <= src < y for x, y in excl):
                calls[t].append(src)
for t in sorted(calls):
    fs = sorted({fstart(c) for c in calls[t]})
    print(f'{t:08X} {names.get(t, "?"):32s} {len(calls[t]):3d} sites  callers: ' +
          ' '.join(f'{f:08X}' + (f'({names[f]})' if f in names else '') for f in fs))
