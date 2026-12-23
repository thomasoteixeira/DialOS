#!/usr/bin/env python3
"""Contact sheet of renderer frames: sheet.py out.png a.png b.png ... (4 per row, names under)."""
import sys
from PIL import Image, ImageDraw
out, files = sys.argv[1], sys.argv[2:]
cols = 4
rows = (len(files) + cols - 1) // cols
S = Image.new("RGB", (cols * 370, rows * 385), (48, 48, 48))
d = ImageDraw.Draw(S)
for i, f in enumerate(files):
    x, y = (i % cols) * 370, (i // cols) * 385
    S.paste(Image.open(f), (x, y))
    d.text((x + 4, y + 362), f.split("/")[-1][:-4], fill=(220, 220, 220))
S.save(out)
