# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads decomp-toolkit (dtk) symbol maps from decompilation projects as name/size/order references."""
import bisect
import os
import re

SYMBOL_RE = re.compile(r'^(\S+)\s*=\s*\.text:0x([0-9A-Fa-f]+);\s*//(.*)$')
SIZE_RE = re.compile(r'size:0x([0-9A-Fa-f]+)')
TEXT_RE = re.compile(r'^\s+\.text\s+start:0x([0-9A-Fa-f]+)\s+end:0x([0-9A-Fa-f]+)')
LIBRARY_RE = re.compile(r'revolution/|RVL_SDK/|/rvl/|^rvl/|homebutton|nw4hbm|HBM[A-Za-z]*\.cpp|PowerPC_EABI_Support|MSL_C|Runtime/', re.I)
AUTO_NAME_RE = re.compile(r'^(fn|func|lbl|sub|zz)_[0-9A-Fa-f]{8}')


class RefObject:
    """One object file of a reference project: its path and ordered (offset, size, name) functions."""

    def __init__(self, project, path, start, end):
        self.project = project
        self.path = path
        self.start = start
        self.end = end
        self.funcs = []

    def library(self):
        """Short library name, e.g. 'dvd' for RVL_SDK/src/revolution/dvd/dvdfs.c."""
        parts = self.path.split('/')
        if 'revolution' in parts:
            i = parts.index('revolution')
            if i + 1 < len(parts) - 1:
                return parts[i + 1]
        if len(parts) >= 2:
            return parts[-2]
        return parts[0]


def is_auto_name(name):
    """True for tool-generated placeholder names that carry no meaning."""
    return bool(AUTO_NAME_RE.match(name)) or name.startswith('@')


def load_project(config_dir, label=None):
    """Loads splits.txt and symbols.txt from a dtk config directory; returns library RefObjects."""
    label = label or config_dir
    objects = []
    current = None
    with open(os.path.join(config_dir, 'splits.txt')) as f:
        for line in f:
            if line and not line[0].isspace() and line.rstrip().endswith(':') and not line.startswith('Sections'):
                current = line.rstrip()[:-1]
                continue
            m = TEXT_RE.match(line)
            if m and current and LIBRARY_RE.search(current):
                objects.append(RefObject(label, current, int(m.group(1), 16), int(m.group(2), 16)))
    objects.sort(key=lambda o: o.start)
    starts = [o.start for o in objects]
    with open(os.path.join(config_dir, 'symbols.txt')) as f:
        for line in f:
            m = SYMBOL_RE.match(line)
            if not m or 'type:function' not in m.group(3):
                continue
            addr = int(m.group(2), 16)
            sm = SIZE_RE.search(m.group(3))
            if not sm:
                continue
            i = bisect.bisect_right(starts, addr) - 1
            if i < 0 or addr >= objects[i].end:
                continue
            obj = objects[i]
            obj.funcs.append((addr - obj.start, int(sm.group(1), 16), m.group(1)))
    for o in objects:
        o.funcs.sort()
    return [o for o in objects if o.funcs]
