#!/usr/bin/env python3
"""Locate the black-hole horizon in a reVC screenshot by scanning for blobs of
near-black pixels. Stdlib only (no PIL in this Python).

The event horizon is drawn as pure black (0,0,0) so a threshold of 12 in every
channel isolates it from sky, sand and the shaded test spheres that share the
beach. Each surviving connected region is reported with its bounding box and
centre, which is exactly what we need to compare against the coordinates the
engine logged for the same frame.

Usage:
    python build/find_dark_blobs.py SHOT.bmp [min_pixels]
"""

import struct
import sys


def load_bmp(path):
    data = open(path, "rb").read()
    if data[:2] != b"BM":
        raise SystemExit("not a BMP")
    pix_off = struct.unpack_from("<I", data, 10)[0]
    width, height = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    topdown = height < 0
    height = abs(height)
    if bpp not in (24, 32):
        raise SystemExit("unsupported bpp %d" % bpp)
    stride = ((width * bpp + 31) // 32) * 4
    step = bpp // 8
    return data, pix_off, width, height, stride, step, topdown


def is_dark(data, base, step, x, thresh=12):
    o = base + x * step
    return data[o] < thresh and data[o + 1] < thresh and data[o + 2] < thresh


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    path = argv[1]
    min_pixels = int(argv[2]) if len(argv) > 2 else 200

    data, pix_off, width, height, stride, step, topdown = load_bmp(path)
    mask = bytearray(width * height)
    for y in range(height):
        src_y = y if topdown else height - 1 - y
        base = pix_off + src_y * stride
        row = y * width
        for x in range(width):
            if is_dark(data, base, step, x):
                mask[row + x] = 1

    seen = bytearray(width * height)
    blobs = []
    for y in range(height):
        for x in range(width):
            i = y * width + x
            if not mask[i] or seen[i]:
                continue
            stack = [i]
            seen[i] = 1
            count = 0
            x0 = x1 = x
            y0 = y1 = y
            while stack:
                cur = stack.pop()
                cy, cx = divmod(cur, width)
                count += 1
                if cx < x0: x0 = cx
                if cx > x1: x1 = cx
                if cy < y0: y0 = cy
                if cy > y1: y1 = cy
                for dy in (-1, 0, 1):
                    ny = cy + dy
                    if ny < 0 or ny >= height:
                        continue
                    for dx in (-1, 0, 1):
                        nx = cx + dx
                        if nx < 0 or nx >= width:
                            continue
                        ni = ny * width + nx
                        if mask[ni] and not seen[ni]:
                            seen[ni] = 1
                            stack.append(ni)
            if count >= min_pixels:
                blobs.append((count, x0, y0, x1, y1))

    blobs.sort(reverse=True)
    print("%s  %dx%d  blobs>=%d px: %d" % (path, width, height, min_pixels, len(blobs)))
    for count, x0, y0, x1, y1 in blobs[:12]:
        print("  px=%-6d bbox=(%d,%d)-(%d,%d)  size=%dx%d  centre=(%d,%d)"
              % (count, x0, y0, x1, y1, x1 - x0 + 1, y1 - y0 + 1,
                 (x0 + x1) // 2, (y0 + y1) // 2))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
