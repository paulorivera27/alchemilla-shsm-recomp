# SPDX-License-Identifier: GPL-3.0-or-later
"""Exact comparison of screenshots: imgdiff.py refdir outdir name... (prints identical, or the differing pixel count and box)"""
import sys
from PIL import Image, ImageChops
ref, out = sys.argv[1], sys.argv[2]
bad = 0
for n in sys.argv[3:]:
    a = Image.open(f'{ref}/{n}').convert('RGB'); b = Image.open(f'{out}/{n}').convert('RGB')
    if a.size != b.size:
        print(f'{n}: size {a.size} vs {b.size}'); bad += 1; continue
    d = ImageChops.difference(a, b)
    box = d.getbbox()
    if box is None:
        print(f'{n}: identical')
    else:
        count = sum(1 for p in d.getdata() if p != (0, 0, 0))
        print(f'{n}: {count} pixels differ in {box}'); bad += 1
sys.exit(1 if bad else 0)
