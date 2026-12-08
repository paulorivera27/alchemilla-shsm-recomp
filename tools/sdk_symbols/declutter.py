# SPDX-License-Identifier: GPL-3.0-or-later
"""Removes misplaced names: demangled-C++ DSY collisions and library placements far from their cluster.

Two failure modes produce wrong names: a Dolphin signature can collide with an unrelated game function
(giving it a C++ game-class name), and a library with no real anchors in our DOL can be LCS-placed onto
coincidentally sized game code. Both are caught here: C++ signature names are dropped, and a library's
functions must fall in that library's dominant address cluster.
"""
import collections

CPP_CHARS = set('<>(),:` ')


def is_cpp_signature(name):
    """True for a demangled C++ name (templates, scopes, parameter lists) — not a plain SDK C function."""
    if any(c in CPP_CHARS for c in name):
        return not name.startswith(('homebutton', 'nw4hbm', 'std::'))
    return False


def drop_dsy_collisions(hits, analysis):
    """Filters raw DSY hits to plain-C, unique-name, exact-size matches, dropping C++ collisions."""
    by_name = collections.defaultdict(set)
    for addr, (size, name) in hits.items():
        by_name[name.split('\t')[0].strip()].add(addr)
    out = {}
    for addr, (size, name) in hits.items():
        clean = name.split('\t')[0].strip()
        if analysis.funcs.get(addr) != size:
            continue
        if len(by_name[clean]) != 1:
            continue
        if is_cpp_signature(clean):
            continue
        out[addr] = (size, clean)
    return out


_CONF_RANK = {'high': 0, 'medium': 1, 'low': 2}
_METHOD_RANK = {'dsy': 0, 'layout': 1, 'layout-resized': 2, 'order': 3}


def dedup_names(namer):
    """Keeps one address per name (strongest confidence then method), so name-keyed hooks stay unambiguous."""
    by_name = collections.defaultdict(list)
    for addr, e in namer.entries.items():
        by_name[e['name']].append(addr)
    removed = []
    for name, addrs in by_name.items():
        if len(addrs) < 2:
            continue
        addrs.sort(key=lambda a: (_CONF_RANK.get(namer.entries[a]['confidence'], 9),
                                  _METHOD_RANK.get(namer.entries[a]['method'], 9), a))
        for a in addrs[1:]:
            namer.entries.pop(a, None)
            removed.append(a)
    return removed


def cluster_filter(namer, name_lib, window=0x30000):
    """Removes layout/order entries whose address is outside their library's dominant cluster.

    For each library, the function addresses are grouped into runs no wider than `window`; entries not in
    the largest run (by count) are removed. dsy entries and libraries with a single cluster are untouched.
    """
    by_lib = collections.defaultdict(list)
    for addr, e in namer.entries.items():
        if e['method'] == 'dsy':
            continue
        lib = name_lib.get(e['name'])
        if lib:
            by_lib[lib].append(addr)
    removed = []
    for lib, addrs in by_lib.items():
        addrs.sort()
        clusters = [[addrs[0]]]
        for a in addrs[1:]:
            if a - clusters[-1][-1] <= window:
                clusters[-1].append(a)
            else:
                clusters.append([a])
        if len(clusters) < 2:
            continue
        main = max(clusters, key=len)
        for cl in clusters:
            if cl is main:
                continue
            if len(cl) * 3 <= len(main):
                removed.extend(cl)
    for addr in removed:
        namer.entries.pop(addr, None)
    return removed
