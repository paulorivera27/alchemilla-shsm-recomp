# SPDX-License-Identifier: GPL-3.0-or-later
"""Places reference object files onto the DOL by layout (function offsets and sizes) and names functions."""
import bisect
import collections

from refmap import is_auto_name


class Placement:
    """A reference object matched at a base address in our DOL, with per-function results."""

    def __init__(self, obj, base, votes):
        self.obj = obj
        self.base = base
        self.votes = votes
        self.named = {}
        self.missing = []


class Namer:
    """Collects names for addresses with evidence and resolves conflicts by evidence strength."""

    STRENGTH = {'layout': 4, 'layout-resized': 3, 'order': 2, 'dsy': 1, 'anchor': 3, 'callgraph': 2}

    def __init__(self):
        self.entries = {}
        self.conflicts = []

    def add(self, addr, size, name, method, source, confidence=None):
        """Records a name for addr; keeps the strongest claim and logs disagreements."""
        cur = self.entries.get(addr)
        claim = {'size': size, 'name': name, 'method': method, 'source': source, 'also': [],
                 'confidence': confidence or ('high' if method in ('dsy', 'layout', 'layout-resized') else 'medium')}
        if cur is None:
            self.entries[addr] = claim
            return True
        if cur['name'] == name:
            if source not in cur['also'] and source != cur['source']:
                cur['also'].append(source)
            return False
        if self.STRENGTH[method] > self.STRENGTH[cur['method']]:
            self.conflicts.append((addr, cur['name'], cur['source'], name, source))
            claim['also'] = []
            self.entries[addr] = claim
            return True
        self.conflicts.append((addr, name, source, cur['name'], cur['source']))
        return False

    def by_name(self):
        """Returns {name: [addresses]}."""
        out = collections.defaultdict(list)
        for a, e in self.entries.items():
            out[e['name']].append(a)
        return out


def place_objects(analysis, objects, min_votes=2, rare_limit=64):
    """Finds base addresses for each reference object by voting on (offset, size) agreements.

    Each function of size S at offset O votes for base = F - O for every function F in our DOL of
    size S. Sizes shared by more than rare_limit functions don't vote. The winning base must collect
    at least min_votes votes and more than half of the object's functions that could vote.
    Objects that drifted between SDK builds are placed piecewise: the remaining functions vote again.
    """
    by_size = collections.defaultdict(list)
    for a, s in analysis.funcs.items():
        by_size[s].append(a)
    placements = []
    for obj in objects:
        remaining = list(range(len(obj.funcs)))
        for _ in range(4):
            votes = collections.Counter()
            voters = 0
            for i in remaining:
                off, size, _ = obj.funcs[i]
                cands = by_size.get(size, ())
                if not cands or len(cands) > rare_limit:
                    continue
                voters += 1
                for f in cands:
                    votes[f - off] += 1
            if not votes:
                break
            base, n = votes.most_common(1)[0]
            if n < min_votes or (n * 2 <= voters and n < 4):
                break
            p = Placement(obj, base, n)
            used = []
            for i in remaining:
                off, size, name = obj.funcs[i]
                a = base + off
                if analysis.funcs.get(a) == size:
                    p.named[a] = (i, 'layout')
                    used.append(i)
            placements.append(p)
            remaining = [i for i in remaining if i not in used]
            if not remaining:
                break
    return placements


def order_fill(analysis, placements_by_obj):
    """Names unmatched functions that sit between two matched neighbours of the same object.

    When k reference functions lie between two matched ones and exactly k of our functions lie
    between the matched addresses, they pair up in order ('order', or 'layout-resized' when the
    start offset still agrees). When our side has fewer, the extra reference functions are reported
    as not linked (the linker strips unreferenced functions), but only if every kept size matches.
    """
    starts = analysis.ordered()
    results = []
    for obj, plist in placements_by_obj.items():
        matched = {}
        for p in plist:
            for a, (i, _) in p.named.items():
                matched[i] = a
        if not matched:
            continue
        idx = sorted(matched)
        missing = []
        extra = {}
        bounds = [(-1, None)] + [(i, matched[i]) for i in idx] + [(len(obj.funcs), None)]
        for (i0, a0), (i1, a1) in zip(bounds, bounds[1:]):
            gap = list(range(i0 + 1, i1))
            if not gap:
                continue
            if a0 is None and a1 is None:
                continue
            if a0 is not None and a1 is not None:
                j0 = bisect.bisect_left(starts, a0) + 1
                j1 = bisect.bisect_left(starts, a1)
                ours = starts[j0:j1]
            elif a0 is None:
                first_off = obj.funcs[gap[0]][0]
                lo = a1 - (obj.funcs[i1][0] - first_off) - 0x40
                j1 = bisect.bisect_left(starts, a1)
                j0 = max(bisect.bisect_left(starts, lo), j1 - len(gap))
                ours = starts[j0:j1]
            else:
                j0 = bisect.bisect_left(starts, a0) + 1
                ours = starts[j0:j0 + len(gap)]
                limit = a0 + (obj.funcs[gap[-1]][0] - obj.funcs[i0][0]) + obj.funcs[gap[-1]][1] + 0x40
                ours = [a for a in ours if a < limit]
            if len(ours) == len(gap):
                for i, a in zip(gap, ours):
                    off, size, name = obj.funcs[i]
                    exp = None
                    if a0 is not None:
                        exp = a0 + (off - obj.funcs[i0][0])
                    extra[a] = (i, 'layout-resized' if exp == a else 'order')
            elif a0 is not None and a1 is not None and len(ours) < len(gap):
                sizes = [analysis.funcs[a] for a in ours]
                ref_sizes = [obj.funcs[i][1] for i in gap]
                k = 0
                kept = []
                for i, rs in zip(gap, ref_sizes):
                    if k < len(sizes) and sizes[k] == rs:
                        kept.append((i, ours[k]))
                        k += 1
                    else:
                        missing.append(i)
                if k == len(sizes):
                    for i, a in kept:
                        extra[a] = (i, 'order')
                else:
                    missing = [m for m in missing if m not in gap]
        results.append((obj, matched, extra, missing))
    return results


def name_from_placements(analysis, objects, namer, project_label, trusted=None, min_match=4):
    """Runs placement and order fill for one reference project and records names in namer.

    An object's names are only recorded if the placement is strong enough to rule out a coincidental
    base: at least min_match functions matched geometrically, or at least two matched with one of them
    corroborated by a trusted anchor (a DSY-confirmed address). This prevents a small object from
    seeding a whole library onto coincidentally sized game code.
    """
    trusted = trusted or set()
    placements = place_objects(analysis, objects)
    by_obj = collections.defaultdict(list)
    for p in placements:
        by_obj[p.obj].append(p)
    report = []
    for obj, matched, extra, missing in order_fill(analysis, by_obj):
        corroborated = any(a in trusted for a in matched.values())
        if len(matched) < min_match and not (len(matched) >= 2 and corroborated):
            continue
        for i, a in matched.items():
            off, size, name = obj.funcs[i]
            if not is_auto_name(name):
                namer.add(a, analysis.funcs[a], name, 'layout', project_label + ':' + obj.path)
        for a, (i, method) in extra.items():
            off, size, name = obj.funcs[i]
            if not is_auto_name(name):
                namer.add(a, analysis.funcs[a], name, method, project_label + ':' + obj.path)
        report.append((obj, matched, extra, missing))
    return report
