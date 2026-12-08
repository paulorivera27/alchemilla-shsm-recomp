# SPDX-License-Identifier: GPL-3.0-or-later
"""Disassemble a virtual address range of a DOL: dis.py main.dol map start end"""
import struct, sys, capstone
d = open(sys.argv[1], 'rb').read()
names = {}
for line in open(sys.argv[2]):
    if line.startswith('#') or not line.strip(): continue
    a, s, n = line.split()[:3]; names[int(a, 16)] = n
offs = struct.unpack('>18I', d[0:72]); addrs = struct.unpack('>18I', d[72:144]); sizes = struct.unpack('>18I', d[144:216])
def v2o(v):
    for o, a, s in zip(offs, addrs, sizes):
        if s and a <= v < a + s: return o + v - a
    return None
start, end = int(sys.argv[3], 16), int(sys.argv[4], 16)
md = capstone.Cs(capstone.CS_ARCH_PPC, capstone.CS_MODE_32 | capstone.CS_MODE_BIG_ENDIAN | capstone.CS_MODE_PS)
md.skipdata = True
o = v2o(start)
for i in md.disasm(d[o:o + end - start], start):
    lab = names.get(i.address)
    if lab: print(f'\n{lab}:')
    tgt = ''
    if i.mnemonic == '.byte':
        w = int.from_bytes(i.bytes, 'big')
        if (w >> 26) == 63 and ((w >> 1) & 0x3FF) == 32:
            print(f'  {i.address:08x}  fcmpo    cr{(w >> 23) & 7}, f{(w >> 16) & 31}, f{(w >> 11) & 31}')
            continue
    if i.mnemonic in ('bl', 'b') and i.op_str.startswith('0x'):
        t = int(i.op_str, 16); tgt = '  ; ' + names.get(t, '')
    print(f'  {i.address:08x}  {i.mnemonic:8s} {i.op_str}{tgt}')
