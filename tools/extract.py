# SPDX-License-Identifier: GPL-3.0-or-later
"""Inspects an RVZ Wii image and optionally extracts its game partition filesystem."""
import argparse
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.realpath(__file__))
sys.path.insert(0, HERE)
from rvz import RVZ

PRIVATE = os.path.join(os.path.dirname(HERE), 'private')


def inside(base, name):
    """Returns the real path of name under base, refusing one that is not strictly inside it."""
    root = os.path.realpath(base)
    path = os.path.realpath(os.path.join(root, name))
    if path == root or os.path.commonpath([root, path]) != root:
        raise ValueError('refusing to write %r outside %s' % (name, base))
    return path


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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', help='RVZ image to read')
    parser.add_argument('out', help='output directory, inside the repository\'s private/')
    parser.add_argument('--all', action='store_true', help='also extract the files of the game partition')
    args = parser.parse_args()
    try:
        out = inside(PRIVATE, os.path.abspath(args.out))
        with RVZ(args.image) as r:
            extract(r, out, args.all)
    except (OSError, ValueError) as e:
        sys.exit('extract.py: %s' % e)


def extract(r, out, full):
    """Writes the system files of every partition under out, and with full the game partition's files."""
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
        pdir = inside(out, f'p{pi}_{gid}')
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
        game = inside(out, f"p{pi}_{report['partitions'][pi]['id']}")
        pdir = os.path.join(game, 'files')
        with open(os.path.join(game, 'sys', 'fst.bin'), 'rb') as fh:
            fst = fh.read()
        for path, off, size in parse_fst(fst):
            dst = inside(pdir, path)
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
