#!/usr/bin/env python3
"""Crop and enlarge a region of a 24/32-bit BMP into a PNG, stdlib only.

The chartest screenshots are 1600x900 BMPs and there is no PIL/numpy in this
Python, so the crop tool has to do the pixel work by hand. Nearest-neighbour is
enough: the point is to read individual texels of the character's face.

Usage:
    python build/crop_bmp.py IN.bmp OUT.png x0 y0 x1 y1 [scale]
"""

import struct
import sys
import zlib


def read_bmp(path):
    data = open(path, "rb").read()
    if data[:2] != b"BM":
        raise SystemExit("not a BMP")
    pix_off = struct.unpack_from("<I", data, 10)[0]
    hdr = struct.unpack_from("<IiiHH", data, 14)
    width, height = hdr[1], hdr[2]
    bpp = hdr[4]
    topdown = height < 0
    height = abs(height)
    if bpp not in (24, 32):
        raise SystemExit("unsupported bpp %d" % bpp)
    stride = ((width * bpp + 31) // 32) * 4
    step = bpp // 8
    rows = []
    for y in range(height):
        src_y = y if topdown else height - 1 - y
        base = pix_off + src_y * stride
        row = bytearray(width * 3)
        for x in range(width):
            o = base + x * step
            # BMP stores BGR
            row[x * 3 + 0] = data[o + 2]
            row[x * 3 + 1] = data[o + 1]
            row[x * 3 + 2] = data[o + 0]
        rows.append(bytes(row))
    return width, height, rows


def write_png(path, width, height, rows):
    raw = bytearray()
    for row in rows:
        raw.append(0)
        raw.extend(row)

    def chunk(tag, payload):
        out = struct.pack(">I", len(payload)) + tag + payload
        return out + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    open(path, "wb").write(png)


def main():
    if len(sys.argv) < 7:
        raise SystemExit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    x0, y0, x1, y1 = (int(v) for v in sys.argv[3:7])
    scale = int(sys.argv[7]) if len(sys.argv) > 7 else 4

    width, height, rows = read_bmp(src)
    x0 = max(0, min(width, x0)); x1 = max(x0 + 1, min(width, x1))
    y0 = max(0, min(height, y0)); y1 = max(y0 + 1, min(height, y1))

    out = []
    for y in range(y0, y1):
        row = rows[y]
        line = bytearray()
        for x in range(x0, x1):
            px = row[x * 3:x * 3 + 3]
            line.extend(px * scale)
        for _ in range(scale):
            out.append(bytes(line))
    write_png(dst, (x1 - x0) * scale, (y1 - y0) * scale, out)
    print("%s %dx%d -> %s" % (src, x1 - x0, y1 - y0, dst))


if __name__ == "__main__":
    main()
