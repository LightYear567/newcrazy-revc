#!/usr/bin/env python3
"""Read a PNG and report pixel colours, stdlib only (zlib + struct).

Used to compare what the artist painted in the Genshin atlases with what the
engine actually renders: the numbers settle arguments that eyeballing cannot.

Usage:
    python build/png_sample.py FILE.png u,v u,v ...        # uv in 0..1, v=0 top
    python build/png_sample.py FILE.png region u0 v0 u1 v1 # mean/min/max of a box
"""

import struct
import sys
import zlib


def read_png(path):
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit("not a PNG")
    off = 8
    width = height = bitdepth = colortype = None
    idat = bytearray()
    palette = None
    trns = None
    while off < len(data):
        length = struct.unpack_from(">I", data, off)[0]
        tag = data[off + 4:off + 8]
        payload = data[off + 8:off + 8 + length]
        off += 12 + length
        if tag == b"IHDR":
            width, height, bitdepth, colortype, comp, filt, inter = struct.unpack(">IIBBBBB", payload)
            if inter:
                raise SystemExit("interlaced PNG not supported")
            if bitdepth != 8:
                raise SystemExit("bit depth %d not supported" % bitdepth)
        elif tag == b"PLTE":
            palette = payload
        elif tag == b"tRNS":
            trns = payload
        elif tag == b"IDAT":
            idat.extend(payload)
        elif tag == b"IEND":
            break

    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[colortype]
    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    rows = []
    prev = bytearray(stride)
    pos = 0
    for _ in range(height):
        f = raw[pos]
        pos += 1
        line = bytearray(raw[pos:pos + stride])
        pos += stride
        if f == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif f == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif f == 3:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif f == 4:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b = prev[i]
                c = prev[i - channels] if i >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xFF
        rows.append(line)
        prev = line
    return width, height, channels, colortype, palette, rows


def rgb(img, x, y):
    width, height, channels, colortype, palette, rows = img
    line = rows[y]
    if colortype == 3:
        i = line[x] * 3
        return palette[i], palette[i + 1], palette[i + 2], 255
    o = x * channels
    if colortype == 0:
        v = line[o]
        return v, v, v, 255
    if colortype == 4:
        v = line[o]
        return v, v, v, line[o + 1]
    if colortype == 2:
        return line[o], line[o + 1], line[o + 2], 255
    return line[o], line[o + 1], line[o + 2], line[o + 3]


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


def crop_png(img, path, u0, v0, u1, v1, scale):
    width, height = img[0], img[1]
    x0, x1 = int(u0 * width), int(u1 * width)
    y0, y1 = int(v0 * height), int(v1 * height)
    out = []
    for y in range(y0, y1):
        line = bytearray()
        for x in range(x0, x1):
            r, g, b, _ = rgb(img, x, y)
            line.extend(bytes((r, g, b)) * scale)
        for _ in range(scale):
            out.append(bytes(line))
    write_png(path, (x1 - x0) * scale, (y1 - y0) * scale, out)
    print("wrote %s (%dx%d)" % (path, (x1 - x0) * scale, (y1 - y0) * scale))


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    img = read_png(sys.argv[1])
    width, height = img[0], img[1]
    print("%s %dx%d channels=%d type=%d" % (sys.argv[1], width, height, img[2], img[3]))
    if sys.argv[2] == "crop":
        u0, v0, u1, v1 = (float(v) for v in sys.argv[3:7])
        scale = int(sys.argv[7]) if len(sys.argv) > 7 else 1
        out = sys.argv[8] if len(sys.argv) > 8 else "_atlas_crop.png"
        crop_png(img, out, u0, v0, u1, v1, scale)
        return
    if sys.argv[2] == "region":
        u0, v0, u1, v1 = (float(v) for v in sys.argv[3:7])
        x0, x1 = int(u0 * width), int(u1 * width)
        y0, y1 = int(v0 * height), int(v1 * height)
        n = 0
        acc = [0, 0, 0, 0]
        lo = [255] * 4
        hi = [0] * 4
        for y in range(y0, y1, max(1, (y1 - y0) // 64 or 1)):
            for x in range(x0, x1, max(1, (x1 - x0) // 64 or 1)):
                px = rgb(img, x, y)
                for i in range(4):
                    acc[i] += px[i]
                    lo[i] = min(lo[i], px[i])
                    hi[i] = max(hi[i], px[i])
                n += 1
        mean = [a // max(1, n) for a in acc]
        print("  box x[%d..%d] y[%d..%d] n=%d" % (x0, x1, y0, y1, n))
        print("  mean #%02X%02X%02X a=%d  min #%02X%02X%02X a=%d  max #%02X%02X%02X a=%d"
              % (mean[0], mean[1], mean[2], mean[3],
                 lo[0], lo[1], lo[2], lo[3], hi[0], hi[1], hi[2], hi[3]))
        return
    for spec in sys.argv[2:]:
        u, v = (float(t) for t in spec.split(","))
        x = min(width - 1, max(0, int(u * width)))
        y = min(height - 1, max(0, int(v * height)))
        r, g, b, a = rgb(img, x, y)
        print("  uv %.3f,%.3f -> px %d,%d  #%02X%02X%02X  a=%d" % (u, v, x, y, r, g, b, a))


if __name__ == "__main__":
    main()
