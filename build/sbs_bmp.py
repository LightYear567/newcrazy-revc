#!/usr/bin/env python3
"""Compose two BMP captures side by side, cropped to the same rectangle.

Screenshots of the character need an A/B: the camera in -chartest never frames
her the same way twice, so comparing two PNGs by eye across runs is hopeless.
This puts the same pixel window of both runs in one image, with a separator.

Usage:
    python build/sbs_bmp.py A.bmp B.bmp OUT.png x0 y0 x1 y1 [scale]
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from crop_bmp import read_bmp, write_png	# noqa: E402

GAP = 6


def main():
    if len(sys.argv) < 8:
        print(__doc__)
        return 2
    a_path, b_path, out = sys.argv[1], sys.argv[2], sys.argv[3]
    x0, y0, x1, y1 = (int(v) for v in sys.argv[4:8])
    scale = max(1, int(sys.argv[8])) if len(sys.argv) > 8 else 1

    wa, ha, ra = read_bmp(a_path)
    wb, hb, rb = read_bmp(b_path)
    x1 = min(x1, wa, wb)
    y1 = min(y1, ha, hb)
    cw, ch = x1 - x0, y1 - y0

    w = cw * scale * 2 + GAP
    h = ch * scale
    rows = []
    for y in range(ch):
        ra_row = ra[y0 + y]
        rb_row = rb[y0 + y]
        row = bytearray()
        for i, src_row in enumerate((ra_row, rb_row)):
            for x in range(cw):
                px = src_row[(x0 + x) * 3:(x0 + x) * 3 + 3]
                for _ in range(scale):
                    row.extend(px)
            if i == 0:
                row.extend(b"\xff\xff\xff" * GAP)
        line = bytes(row)
        for _ in range(scale):
            rows.append(line)
    write_png(out, w, h, rows)
    print("%s %dx%d -> %s" % (os.path.basename(a_path), w, h, out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
