# SPDX-License-Identifier: GPL-3.0-or-later
"""Labelled contact sheet of PNGs: sheet.py out.png cols width in1.png in2.png ..."""
import sys
from PIL import Image, ImageDraw
out, cols, width = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
ims = [Image.open(p).convert('RGB') for p in sys.argv[4:]]
h = int(width * ims[0].height / ims[0].width)
rows = (len(ims) + cols - 1) // cols
sheet = Image.new('RGB', (cols * width, rows * (h + 18)), 'black')
d = ImageDraw.Draw(sheet)
for i, (im, p) in enumerate(zip(ims, sys.argv[4:])):
    x, y = (i % cols) * width, (i // cols) * (h + 18)
    sheet.paste(im.resize((width, h)), (x, y + 18))
    d.text((x + 4, y + 3), p.rsplit('/', 1)[-1], fill='yellow')
sheet.save(out)
