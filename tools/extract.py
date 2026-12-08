# SPDX-License-Identifier: GPL-3.0-or-later
"""Inspects an RVZ Wii image and optionally extracts its game partition filesystem."""
import os
import struct
import sys
import json
from rvz import RVZ


def parse_fst(fst):
    """Yields (path, offset, size) for every file in a Wii FST."""
    total = struct.unpack('>I', fst[8:12])[0]
    names = total * 12

    def name(o):
        return fst[names + o:fst.index(b'\0', names + o)].decode('shift_jis', 'replace')

    stack = [('', total)]
    i = 1
    while i < total:
        while stack and i >= stack[-1][1]:
            stack.pop()
        w0, a, b = struct.unpack('>III', fst[i * 12:i * 12 + 12])
        nm = name(w0 & 0xFFFFFF)
        parent = stack[-1][0] if stack else ''
        if w0 >> 24:
            stack.append((parent + nm + '/', b))
        else:
            yield parent + nm, a << 2, b
        i += 1


def main():
    img, out = sys.argv[1], sys.argv[2]
    full = '--all' in sys.argv
    r = RVZ(img)
    report = {'partitions': []}
    for pi, p in enumerate(r.partitions):
        read = r.partition_reader(pi)
        boot = read(0, 0x440)
        gid = boot[:6].decode('ascii', 'replace')
        dol_off, fst_off, fst_size = [struct.unpack('>I', boot[x:x + 4])[0] << 2 for x in (0x420, 0x424, 0x428)]
        print(f'partition {pi}: id={gid} title={boot[0x20:0x60].split(bytes(1))[0].decode()!r} dol@{dol_off:#x} fst@{fst_off:#x} ({fst_size} B)')
        fst = read(fst_off, fst_size)
        files = list(parse_fst(fst))
        report['partitions'].append({'index': pi, 'id': gid, 'dol_offset': dol_off, 'files': len(files),
                                     'bytes': sum(s for _, _, s in files)})
        pdir = os.path.join(out, f'p{pi}_{gid}')
        os.makedirs(os.path.join(pdir, 'sys'), exist_ok=True)
        with open(os.path.join(pdir, 'sys', 'boot.bin'), 'wb') as fh:
            fh.write(boot)
        with open(os.path.join(pdir, 'sys', 'fst.bin'), 'wb') as fh:
            fh.write(fst)
        dh = read(dol_off, 0x100)
        text = struct.unpack('>7I', dh[0x00:0x1C]), struct.unpack('>7I', dh[0x90:0xAC])
        data = struct.unpack('>11I', dh[0x1C:0x48]), struct.unpack('>11I', dh[0xAC:0xD8])
        dol_size = max([o + s for o, s in zip(text[0], text[1])] + [o + s for o, s in zip(data[0], data[1])])
        with open(os.path.join(pdir, 'sys', 'main.dol'), 'wb') as fh:
            fh.write(read(dol_off, dol_size))
        with open(os.path.join(pdir, 'filelist.txt'), 'w') as fh:
            for path, off, size in files:
                fh.write(f'{off:#012x} {size:>12} {path}\n')
        if full or pi == 0:
            continue
        print(f'  {len(files)} files listed; pass --all to extract them')
    if full:
        pi = len(r.partitions) - 1
        read = r.partition_reader(pi)
        pdir = os.path.join(out, f"p{pi}_{report['partitions'][pi]['id']}", 'files')
        fst = open(os.path.join(out, f"p{pi}_{report['partitions'][pi]['id']}", 'sys', 'fst.bin'), 'rb').read()
        for path, off, size in parse_fst(fst):
            dst = os.path.join(pdir, path)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with open(dst, 'wb') as fh:
                pos = 0
                while pos < size:
                    n = min(0x400000, size - pos)
                    fh.write(read(off + pos, n))
                    pos += n
    report['junk_bytes_zero_filled'] = r.junk_bytes_seen
    print(json.dumps(report, indent=1))


if __name__ == '__main__':
    main()
