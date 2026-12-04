#!/usr/bin/env python3
"""Dump the skin weights of the vertices around the front centre of the skirt.

The front drape hangs on the midline, so the interesting question is only which
bones its vertices point at and how the left/right split runs. Reads TCM2
directly; no Blender needed.

Usage:
    python build/inspect_sash.py [x_max] [y_lo] [y_hi]
"""
import os
import struct
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PATH = os.path.join(ROOT, "data", "toonchar", "lumine_sk.tcm")

BONE_NAMES = ["Root", "pelvis", "spine", "spine1", "neck", "head",
              "l_clav", "l_uparm", "l_forearm", "l_hand", "l_finger",
              "r_clav", "r_uparm", "r_forearm", "r_hand", "r_finger",
              "l_thigh", "l_calf", "l_foot", "l_toe",
              "r_thigh", "r_calf", "r_foot", "r_toe"]


def main():
    xmax = float(sys.argv[1]) if len(sys.argv) > 1 else 0.06
    ylo = float(sys.argv[2]) if len(sys.argv) > 2 else 0.50
    yhi = float(sys.argv[3]) if len(sys.argv) > 3 else 0.96

    data = open(PATH, "rb").read()
    assert data[:4] == b"TCM2", data[:4]
    ver, nvert, nsub, nbone = struct.unpack_from("<4I", data, 4)
    off = 4 + 16 + 24 + nbone * 32 + nsub * 36
    stride = 64

    hist = Counter()
    rows = []
    for i in range(nvert):
        p = off + i * stride
        x, y, z = struct.unpack_from("<3f", data, p)
        b = struct.unpack_from("<4B", data, p + 44)
        w = struct.unpack_from("<4f", data, p + 48)
        used = [(BONE_NAMES[b[k]], round(w[k], 3)) for k in range(4) if w[k] > 0.001]
        key = tuple((n, q) for n, q in used)
        hist[key] += 1
        if abs(x) <= xmax and ylo <= y <= yhi:
            rows.append((x, y, z, key))

    print("verts=%d submeshes=%d bones=%d" % (nvert, nsub, nbone))
    print("\n-- weight patterns over the whole mesh --")
    for key, n in hist.most_common(12):
        print("  %-58s %5d" % (" ".join("%s:%.2f" % kv for kv in key), n))

    print("\n-- |x|<=%.3f  y in [%.2f %.2f]: %d verts --" % (xmax, ylo, yhi, len(rows)))
    band = Counter()
    for x, y, z, key in rows:
        band[key] += 1
    for key, n in band.most_common(12):
        print("  %-58s %5d" % (" ".join("%s:%.2f" % kv for kv in key), n))

    # how the left/right split runs across x, which is what tears the drape
    print("\n-- left/right split by x --")
    bins = {}
    for x, y, z, key in rows:
        d = dict(key)
        lt = d.get("l_thigh", 0.0)
        rt = d.get("r_thigh", 0.0)
        pel = d.get("pelvis", 0.0)
        bx = round(x * 20.0) / 20.0
        bins.setdefault(bx, []).append((lt, rt, pel))
    for bx in sorted(bins):
        s = bins[bx]
        lt = sum(a for a, b_, c in s) / len(s)
        rt = sum(b_ for a, b_, c in s) / len(s)
        pe = sum(c for a, b_, c in s) / len(s)
        print("  x=%+.2f n=%4d  l_thigh=%.2f r_thigh=%.2f pelvis=%.2f" % (bx, len(s), lt, rt, pe))
    return 0


if __name__ == "__main__":
    sys.exit(main())
