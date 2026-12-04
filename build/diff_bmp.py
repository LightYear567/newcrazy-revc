#!/usr/bin/env python3
"""Pixel diff between two 24-bit BMPs, optionally inside a rectangle.

    python build/diff_bmp.py A.bmp B.bmp [x0 y0 x1 y1] [threshold]

Prints how many pixels differ and the bounding box of the differences. Used to
answer "is the character actually animating between two captures" without any
image library: the frames come from the same locked camera, so anything that
moves inside her silhouette is her pose.
"""
import struct
import sys


def load(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:2] != b"BM":
        raise SystemExit(path + ": not a BMP")
    off = struct.unpack_from("<I", data, 10)[0]
    w, h = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    if bpp != 24:
        raise SystemExit(path + ": expected 24bpp, got %d" % bpp)
    flip = h < 0
    h = abs(h)
    stride = (w*3 + 3) & ~3
    return data, off, w, h, stride, flip


def pixel(data, off, w, h, stride, flip, x, y):
    row = (h - 1 - y) if flip else y
    p = off + row*stride + x*3
    return data[p], data[p+1], data[p+2]


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    a = load(sys.argv[1])
    b = load(sys.argv[2])
    if a[2:4] != b[2:4]:
        raise SystemExit("size mismatch")
    w, h = a[2], a[3]
    x0, y0, x1, y1 = 0, 0, w, h
    if len(sys.argv) >= 7:
        x0, y0, x1, y1 = [int(v) for v in sys.argv[3:7]]
    thr = int(sys.argv[7]) if len(sys.argv) >= 8 else 8
    n = 0
    mnx, mny, mxx, mxy = w, h, -1, -1
    for y in range(max(0, y0), min(h, y1)):
        for x in range(max(0, x0), min(w, x1)):
            pa = pixel(*a, x, y)
            pb = pixel(*b, x, y)
            if abs(pa[0]-pb[0]) > thr or abs(pa[1]-pb[1]) > thr or abs(pa[2]-pb[2]) > thr:
                n += 1
                if x < mnx: mnx = x
                if x > mxx: mxx = x
                if y < mny: mny = y
                if y > mxy: mxy = y
    total = (x1-x0)*(y1-y0)
    print("changed=%d / %d (%.2f%%) bbox=(%d %d)..(%d %d)"
          % (n, total, 100.0*n/max(1, total), mnx, mny, mxx, mxy))
    return 0


if __name__ == "__main__":
    sys.exit(main())
