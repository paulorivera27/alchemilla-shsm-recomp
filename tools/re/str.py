# SPDX-License-Identifier: GPL-3.0-or-later
"""Print C strings at DOL virtual addresses: str.py main.dol addr..."""
import struct, sys
d = open(sys.argv[1], 'rb').read()
offs = struct.unpack('>18I', d[0:72]); addrs = struct.unpack('>18I', d[72:144]); sizes = struct.unpack('>18I', d[144:216])
for a in sys.argv[2:]:
    v = int(a, 16)
    for o, b, s in zip(offs, addrs, sizes):
        if s and b <= v < b + s:
            p = o + v - b; print(hex(v), d[p:d.index(b'\0', p)].decode('latin1')); break
