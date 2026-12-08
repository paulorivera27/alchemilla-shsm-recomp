# SPDX-License-Identifier: GPL-3.0-or-later
"""Find stores to / loads from an r13-relative SDA offset: sdastore.py main.dol offset(hex, signed) [store|load|both]"""
import struct, sys
d = open(sys.argv[1], 'rb').read()
off = int(sys.argv[2], 16) & 0xFFFF
mode = sys.argv[3] if len(sys.argv) > 3 else 'store'
offs = struct.unpack('>7I', d[0:28]); addrs = struct.unpack('>7I', d[72:100]); sizes = struct.unpack('>7I', d[144:172])
ops = {'store': (36, 37, 44, 38), 'load': (32, 33, 40, 34)}
want = ops['store'] + ops['load'] if mode == 'both' else ops[mode]
for o, a, s in zip(offs, addrs, sizes):
    for i in range(0, s, 4):
        w = struct.unpack('>I', d[o + i:o + i + 4])[0]
        if (w >> 26) in want and ((w >> 16) & 31) == 13 and (w & 0xFFFF) == off:
            print(f'{a + i:08x} {w:08x} op{w >> 26}')
