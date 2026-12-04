#!/usr/bin/env python3
"""Print the RGB of a few pixels from a 24-bit BMP (stdlib only)."""

import struct
import sys


def load(path):
    data = open(path, "rb").read()
    pix_off = struct.unpack_from("<I", data, 10)[0]
    width, height = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    topdown = height < 0
    height = abs(height)
    stride = ((width * (bpp // 8) + 3) // 4) * 4
    return data, pix_off, width, height, bpp // 8, stride, topdown


def pixel(img, x, y):
    data, pix_off, width, height, step, stride, topdown = img
    sy = y if topdown else height - 1 - y
    o = pix_off + sy * stride + x * step
    return data[o + 2], data[o + 1], data[o + 0]


def main():
    if len(sys.argv) < 3:
        raise SystemExit("usage: pick_px.py IN.bmp x,y x,y ... | IN.bmp dump x0 y0 x1 y1")
    img = load(sys.argv[1])
    if sys.argv[2] == "dump":
        x0, y0, x1, y1 = (int(v) for v in sys.argv[3:7])
        print("      " + "".join("%-7d" % x for x in range(x0, x1)))
        for y in range(y0, y1):
            line = "%5d " % y
            for x in range(x0, x1):
                line += "%02X%02X%02X " % pixel(img, x, y)
            print(line)
        return
    for spec in sys.argv[2:]:
        x, y = (int(v) for v in spec.split(","))
        r, g, b = pixel(img, x, y)
        print("%4d,%4d  #%02X%02X%02X  (%3d %3d %3d)" % (x, y, r, g, b, r, g, b))


if __name__ == "__main__":
    main()
