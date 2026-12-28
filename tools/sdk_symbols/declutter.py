# SPDX-License-Identifier: GPL-3.0-or-later
"""Removes misplaced names: library placements far from their cluster, and names given to two addresses.

A library with no real anchors in the DOL can be aligned onto game code whose functions happen to have the same sizes.
The functions of a library must therefore fall in that library's dominant address cluster.
"""
import collections

_CONF_RANK = {'high': 0, 'medium': 1, 'low': 2}
_METHOD_RANK = {'layout': 0, 'layout-resized': 1, 'order': 2}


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
    the largest run (by count) are removed. Libraries with a single cluster are untouched.
    """
    by_lib = collections.defaultdict(list)
    for addr, e in namer.entries.items():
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
