# SPDX-License-Identifier: GPL-3.0-or-later
"""Disassembles every text section of a DOL and reports instruction-set coverage and function counts."""
import collections
import json
import struct
import sys
import capstone


def load_dol(path):
    """Returns (text_sections, data_sections, entry) where sections are (vaddr, bytes)."""
    d = open(path, 'rb').read()
    to, do = struct.unpack('>7I', d[0:28]), struct.unpack('>11I', d[28:72])
    ta, da = struct.unpack('>7I', d[72:100]), struct.unpack('>11I', d[100:144])
    ts, ds = struct.unpack('>7I', d[144:172]), struct.unpack('>11I', d[172:216])
    text = [(ta[i], d[to[i]:to[i] + ts[i]]) for i in range(7) if ts[i]]
    data = [(da[i], d[do[i]:do[i] + ds[i]]) for i in range(11) if ds[i]]
    return text, data, struct.unpack('>I', d[224:228])[0]


def main():
    text, _, entry = load_dol(sys.argv[1])
    md = capstone.Cs(capstone.CS_ARCH_PPC, capstone.CS_MODE_32 | capstone.CS_MODE_BIG_ENDIAN | capstone.CS_MODE_PS)
    md.skipdata = False
    mnem = collections.Counter()
    unknown = collections.Counter()
    bl_targets = set()
    total = 0
    for base, code in text:
        for off in range(0, len(code), 4):
            word = code[off:off + 4]
            addr = base + off
            total += 1
            ins = next(md.disasm(word, addr), None)
            if ins is None:
                unknown['%02d' % (struct.unpack('>I', word)[0] >> 26)] += 1
                continue
            mnem[ins.mnemonic] += 1
            if ins.mnemonic == 'bl':
                bl_targets.add(int(ins.op_str, 16))
    ps = {k: v for k, v in mnem.items() if k.startswith('ps') or k.startswith('psq')}
    report = {
        'entry': hex(entry),
        'instruction_words': total,
        'decoded': total - sum(unknown.values()),
        'undecoded_by_primary_opcode': dict(unknown.most_common()),
        'distinct_mnemonics': len(mnem),
        'direct_call_targets(bl)': len(bl_targets),
        'paired_single_instructions': sum(ps.values()),
        'paired_single_mnemonics': dict(sorted(ps.items(), key=lambda x: -x[1])),
        'top_mnemonics': dict(mnem.most_common(40)),
        'all_mnemonics': dict(sorted(mnem.items())),
    }
    print(json.dumps(report, indent=1))


if __name__ == '__main__':
    main()
