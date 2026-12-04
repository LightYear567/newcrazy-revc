#!/usr/bin/env python3
"""Report which axis is 'up' in a TCM2 character mesh (stdlib only).

The renderer builds a Z-up object matrix, but the skinned export was aimed at a
ped DFF replacement, whose frame is Y-up. Loading one with the other silently
lays the character on the sand - which looks like a placement bug, not an axis
bug. This prints per-axis extents of POSITION so the convention is measured
instead of assumed.

    tcm2_bounds.py FILE.tcm [submesh]
"""

import struct
import sys

VERT = 64
POS = struct.Struct("<3f")
SUB = 36  # uint32 first, uint32 cnt, int32 x3, float x4


def main():
    path = sys.argv[1]
    only = int(sys.argv[2]) if len(sys.argv) > 2 else -1
    d = open(path, "rb").read()
    magic = d[:4]
    num_verts, num_sub, num_bones = struct.unpack_from("<3I", d, 8)
    print("%s magic=%s verts=%d sub=%d bones=%d" % (path, magic, num_verts, num_sub, num_bones))
    if magic != b"TCM2":
        raise SystemExit("not a TCM2 file")

    off = 20
    bbox = struct.unpack_from("<6f", d, off)
    off += 24
    print("  bbox min=(%.3f %.3f %.3f) max=(%.3f %.3f %.3f)"
          % (bbox[0], bbox[1], bbox[2], bbox[3], bbox[4], bbox[5]))
    print("  bbox size xyz = (%.3f %.3f %.3f)"
          % (bbox[3] - bbox[0], bbox[4] - bbox[1], bbox[5] - bbox[2]))

    off += num_bones * (8 + 24)
    subs = []
    for _ in range(num_sub):
        first, cnt = struct.unpack_from("<2I", d, off)
        subs.append((first, cnt))
        off += SUB

    verts = off
    print("  vertex data at %d, expected end %d, file %d" % (verts, verts + num_verts * VERT, len(d)))

    def scan(first, cnt, label):
        lo = [1e9] * 3
        hi = [-1e9] * 3
        for k in range(first, first + cnt):
            p = POS.unpack_from(d, verts + k * VERT)
            for a in range(3):
                if p[a] < lo[a]:
                    lo[a] = p[a]
                if p[a] > hi[a]:
                    hi[a] = p[a]
        print("  %-8s n=%6d  x[%+.3f %+.3f] y[%+.3f %+.3f] z[%+.3f %+.3f]  size=(%.3f %.3f %.3f)"
              % (label, cnt, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2],
                 hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]))

    if only >= 0:
        first, cnt = subs[only]
        scan(first, cnt, "sub%d" % only)
    else:
        scan(0, num_verts, "all")
        # A body is long along its up axis; the widest two axes are the
        # shoulders/hips plane. Whichever axis is far longer than the other two
        # is 'up', no assumption needed.
        for i in (0, 1, 2):
            first, cnt = subs[i]
            scan(first, cnt, "sub%d" % i)


if __name__ == "__main__":
    main()
