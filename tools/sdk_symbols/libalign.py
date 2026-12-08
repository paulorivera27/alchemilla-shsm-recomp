# SPDX-License-Identifier: GPL-3.0-or-later
"""Per-library ordered alignment by cross-decomp size-LCS voting.

The SDK libraries occupy contiguous address ranges in the DOL. Within a library, each decompilation lists
the same functions in nearly the same order with the same sizes, even across SDK build dates (objects may be
locally reordered and a few functions resized). For each library this runs a longest-common-subsequence
alignment of our function sizes against each decomp's ordered sizes, then accepts a name for an address when
the decomps that place a name there agree and no stronger method already named it.
"""
import bisect
import collections

from refmap import is_auto_name


def library_sequences(objects):
    """Groups reference objects into ordered (size, name) sequences per library name (decomp address order)."""
    by_lib = collections.defaultdict(list)
    for obj in sorted(objects, key=lambda o: o.start):
        for off, size, name in obj.funcs:
            by_lib[obj.library()].append((size, name))
    return by_lib


def name_to_library(objects_by_project):
    """Maps each reference function name to its library (first project that defines it)."""
    out = {}
    for objs in objects_by_project.values():
        for obj in objs:
            lib = obj.library()
            for _, _, name in obj.funcs:
                out.setdefault(name, lib)
    return out


def lcs_pairs(our_sizes, ref_sizes):
    """Returns index pairs (i, j) on a longest common subsequence of two size lists."""
    n, m = len(our_sizes), len(ref_sizes)
    if n == 0 or m == 0:
        return []
    dp = [[0] * (m + 1) for _ in range(n + 1)]
    for i in range(n - 1, -1, -1):
        row, nxt = dp[i], dp[i + 1]
        for j in range(m - 1, -1, -1):
            row[j] = nxt[j + 1] + 1 if our_sizes[i] == ref_sizes[j] else (nxt[j] if nxt[j] >= row[j + 1] else row[j + 1])
    pairs = []
    i = j = 0
    while i < n and j < m:
        if our_sizes[i] == ref_sizes[j]:
            pairs.append((i, j))
            i += 1
            j += 1
        elif dp[i + 1][j] >= dp[i][j + 1]:
            i += 1
        else:
            j += 1
    return pairs


def library_regions(analysis, known, name_lib):
    """Returns {library: (lo_addr, hi_addr)} covering each library's contiguous code span.

    Each library's region is grown from its own known functions out towards its neighbours, but is
    clipped so it never reaches a known function of a different library. This lets an unanchored object
    inside the library still be aligned, while preventing a neighbouring library's alignment from
    writing names into this one's address range.
    """
    starts = analysis.ordered()
    addr_lib = []
    for a in starts:
        n = known.get(a)
        if n and n in name_lib:
            addr_lib.append((a, name_lib[n]))
    addr_lib.sort()
    counts = collections.Counter(lib for _, lib in addr_lib)
    addrs = [a for a, _ in addr_lib]
    libs = [l for _, l in addr_lib]
    spans = {}
    for lib in counts:
        if counts[lib] < 2:
            continue
        own = [a for a, l in addr_lib if l == lib]
        lo, hi = own[0], own[-1]
        i_lo = bisect.bisect_left(addrs, lo)
        left = addrs[i_lo - 1] + 4 if i_lo > 0 else lo
        i_hi = bisect.bisect_right(addrs, hi)
        right = addrs[i_hi] - 4 if i_hi < len(addrs) else hi
        spans[lib] = (min(lo, left), max(hi, right))
    return spans


def build(analysis, objects_by_project, known, namer, min_votes=1):
    """Aligns every library by cross-decomp region-wide LCS voting and records agreed names in namer.

    Each library's region (clipped so it excludes other libraries' known functions) is LCS-aligned by
    size against each decomp's ordered function list for that library. A name is accepted at an address
    when the decomps that place a name there agree and no other method already claimed that name.
    """
    starts = analysis.ordered()
    name_lib = name_to_library(objects_by_project)
    regions = library_regions(analysis, known, name_lib)
    seqs_by_project = {p: library_sequences(o) for p, o in objects_by_project.items()}
    name_to_addrs = collections.defaultdict(list)
    for a, n in known.items():
        name_to_addrs[n].append(a)
    report = {}
    for lib, (lo, hi) in regions.items():
        j0 = bisect.bisect_left(starts, lo)
        j1 = bisect.bisect_right(starts, hi)
        our = [(a, analysis.funcs[a]) for a in starts[j0:j1] if name_lib.get(known.get(a)) in (None, lib)]
        our_sizes = [s for _, s in our]
        votes = collections.defaultdict(collections.Counter)
        used_projects = 0
        for proj, seqs in seqs_by_project.items():
            ref = seqs.get(lib)
            if not ref:
                continue
            used_projects += 1
            for i, j in lcs_pairs(our_sizes, [s for s, _ in ref]):
                name = ref[j][1]
                if not is_auto_name(name) and name_lib.get(name) == lib:
                    votes[our[i][0]][name] += 1
        anchor_set = sorted(a for a, _ in our if name_lib.get(known.get(a)) == lib)
        named = 0
        for addr, counter in votes.items():
            if known.get(addr):
                continue
            (name, n), = counter.most_common(1)
            if len(counter) > 1 or n < min_votes or name_to_addrs.get(name):
                continue
            k = bisect.bisect_left(anchor_set, addr)
            near = (k < len(anchor_set) and anchor_set[k] - addr <= 0x40) or (k > 0 and addr - anchor_set[k - 1] <= 0x40)
            confidence = 'high' if n >= 2 else ('medium' if near else 'low')
            if namer.add(addr, analysis.funcs[addr], name, 'order', 'libalign[' + lib + ']', confidence):
                named += 1
        report[lib] = (used_projects, named)
    return report
