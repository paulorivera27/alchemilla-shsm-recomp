# SPDX-License-Identifier: GPL-3.0-or-later
"""Prints the section table of a GameCube/Wii DOL executable."""
import struct, sys, hashlib
d = open(sys.argv[1], 'rb').read()
to, do = struct.unpack('>7I', d[0:28]), struct.unpack('>11I', d[28:72])
ta, da = struct.unpack('>7I', d[72:100]), struct.unpack('>11I', d[100:144])
ts, ds = struct.unpack('>7I', d[144:172]), struct.unpack('>11I', d[172:216])
bss, bsz, entry = struct.unpack('>III', d[216:228])
print('main.dol size %d bytes  sha1 %s' % (len(d), hashlib.sha1(d).hexdigest()))
for kind, o, a, s in [('text', to, ta, ts), ('data', do, da, ds)]:
    for i in range(len(o)):
        if s[i]: print(f'  .{kind}{i}  file {o[i]:#08x}  vaddr {a[i]:#010x}-{a[i]+s[i]:#010x}  {s[i]:>9} B')
print(f'  .bss    vaddr {bss:#010x}  {bsz} B')
print(f'entry point {entry:#010x}')
