# SPDX-License-Identifier: GPL-3.0-or-later
"""High-precision slot fill: name an unnamed function when a decomp brackets it uniquely by size.

For each still-unnamed reference function, find its nearest already-named neighbours in the decomp's own
function order. If those neighbours are named in our DOL and the address range between them holds exactly one
unnamed function of the reference's size, that function is almost certainly the reference function.
"""
import bisect
import collections

from refmap import is_auto_name


def classify_name(analysis, known, projects_seqs, name_lib, addr_by_name, name):
    """Returns (status, addr_or_None, detail) for a reference name not yet located.

    status is 'fill' (addr is a unique unnamed slot), 'stripped' (no slot exists between neighbours,
    so the linker dropped it), or 'ambiguous'.
    """
    starts = analysis.ordered()
    lib = name_lib.get(name)
    best = ('ambiguous', None, '')
    for proj, seqs in projects_seqs.items():
        seq = seqs.get(lib)
        if not seq:
            continue
        positions = [j for j, (s, n) in enumerate(seq) if n == name]
        if not positions:
            continue
        j = positions[0]
        size = seq[j][0]
        left = right = None
        for k in range(j - 1, -1, -1):
            if seq[k][1] in addr_by_name:
                left = seq[k][1]
                break
        for k in range(j + 1, len(seq)):
            if seq[k][1] in addr_by_name:
                right = seq[k][1]
                break
        if left is None or right is None:
            continue
        la = min(addr_by_name[left])
        ra = min(addr_by_name[right])
        if la >= ra:
            continue
        i0 = bisect.bisect_right(starts, la)
        i1 = bisect.bisect_left(starts, ra)
        between = starts[i0:i1]
        unnamed = [f for f in between if f not in known]
        size_match = [f for f in unnamed if analysis.funcs[f] == size]
        if len(between) == 0:
            return ('stripped', None, '%s: no slot between %s..%s' % (proj, left, right))
        if len(size_match) == 1:
            return ('fill', size_match[0], '%s: unique slot between %s..%s' % (proj, left, right))
        if not unnamed and best[0] == 'ambiguous':
            best = ('stripped', None, '%s: slots all named between %s..%s' % (proj, left, right))
    return best


def run(analysis, projects, namer, table_names=None, rounds=3):
    """Iteratively fills unique slots for every reference name until no more can be placed.

    Returns a classification dict for the requested table_names (status/addr/detail).
    """
    import libalign
    name_lib = libalign.name_to_library(projects)
    projects_seqs = {p: libalign.library_sequences(o) for p, o in projects.items()}
    all_names = set()
    for seqs in projects_seqs.values():
        for seq in seqs.values():
            for _, n in seq:
                if not is_auto_name(n):
                    all_names.add(n)
    for _ in range(rounds):
        known = {addr: e['name'] for addr, e in namer.entries.items()}
        addr_by_name = collections.defaultdict(list)
        for addr, n in known.items():
            addr_by_name[n].append(addr)
        progressed = False
        for name in sorted(all_names):
            if name in addr_by_name:
                continue
            status, addr, detail = classify_name(analysis, known, projects_seqs, name_lib, addr_by_name, name)
            if status == 'fill' and addr not in known:
                if namer.add(addr, analysis.funcs[addr], name, 'order', 'slotfill:' + detail.split(':')[0], 'high'):
                    progressed = True
        if not progressed:
            break
    known = {addr: e['name'] for addr, e in namer.entries.items()}
    addr_by_name = collections.defaultdict(list)
    for addr, n in known.items():
        addr_by_name[n].append(addr)
    report = {}
    if table_names:
        for name in table_names:
            if name in addr_by_name:
                report[name] = ('found', min(addr_by_name[name]), '')
            else:
                report[name] = classify_name(analysis, known, projects_seqs, name_lib, addr_by_name, name)
    return report
