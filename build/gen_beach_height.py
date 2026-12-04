import glob
import math
import os
import struct
import sys

GAME = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
OUT = os.path.join(GAME, "build", "beach_height.py")
RECT_X0, RECT_Y0, RECT_X1, RECT_Y1 = 150.0, -1830.0, 760.0, -900.0
GRID = 96


def parse_col(path):
    b = open(path, "rb").read()
    pos = 0
    out = {}
    while pos + 8 <= len(b):
        ident, size = struct.unpack_from("<II", b, pos)
        if ident != 0x4C4C4F43:
            break
        name = b[pos + 8:pos + 32].split(b"\x00")[0].decode("latin1")
        md = b[pos + 32:pos + 8 + size]
        try:
            q = 16
            bmin = struct.unpack_from("<3f", md, q)
            q += 12
            bmax = struct.unpack_from("<3f", md, q)
            q += 12
            ns = struct.unpack_from("<h", md, q)[0]
            q += 4 + ns * 20
            q += 4 + struct.unpack_from("<h", md, q)[0] * 24
            nb = struct.unpack_from("<h", md, q)[0]
            q += 4 + nb * 28
            nv = struct.unpack_from("<h", md, q)[0]
            q += 4
            verts = []
            for _ in range(nv):
                verts.append(struct.unpack_from("<3f", md, q))
                q += 12
            nt = struct.unpack_from("<h", md, q)[0]
            q += 4
            tris = []
            for _ in range(nt):
                a, bb, c = struct.unpack_from("<3i", md, q)
                q += 12
                q += 4
                tris.append((a, bb, c))
            out[name] = (bmin, bmax, verts, tris)
        except Exception:
            pass
        pos += 8 + size
    return out


def load_cols():
    cols = {}
    for path in glob.glob(os.path.join(GAME, "data", "maps", "**", "*.col"), recursive=True):
        if os.path.basename(path).startswith("generic"):
            continue
        for name, model in parse_col(path).items():
            cols.setdefault(name, model)
    return cols


def parse_ipls():
    instances = []
    for path in glob.glob(os.path.join(GAME, "data", "maps", "**", "*.IPL"), recursive=True):
        section = None
        for line in open(path, "r", encoding="latin1", errors="ignore"):
            s = line.strip()
            if not s or s.startswith("#"):
                continue
            if s.lower() in ("inst", "cull", "path", "grge", "cars", "jump", "tcyc", "auzo", "mult", "pick"):
                section = s.lower()
                continue
            if section != "inst":
                continue
            parts = [p.strip() for p in s.split(",")]
            if len(parts) < 10:
                continue
            try:
                name = parts[1]
                interior = int(parts[2])
                x, y, z = (float(parts[3]), float(parts[4]), float(parts[5]))
                sx, sy, sz = (float(parts[6]), float(parts[7]), float(parts[8]))
                rx, ry, rz = (float(parts[9]), float(parts[10]), float(parts[11]))
            except Exception:
                continue
            instances.append((name, x, y, z, sx, sy, sz, rx, ry, rz))
    return instances


def main():
    cols = load_cols()
    instances = parse_ipls()
    print("col models", len(cols), "instances", len(instances), file=sys.stderr)

    grid = [[None] * GRID for _ in range(GRID)]
    step_x = (RECT_X1 - RECT_X0) / GRID
    step_y = (RECT_Y1 - RECT_Y0) / GRID
    used = {}

    for name, x, y, z, sx, sy, sz, rx, ry, rz in instances:
        if name not in cols:
            continue
        bmin, bmax, verts, tris = cols[name]
        if len(tris) < 10:
            continue
        if abs(rx) > 0.01 or abs(ry) > 0.01 or abs(rz) > 0.01:
            continue
        if abs(sx - 1.0) > 0.01 or abs(sy - 1.0) > 0.01 or abs(sz - 1.0) > 0.01:
            continue
        wx0, wx1 = x + bmin[0], x + bmax[0]
        wy0, wy1 = y + bmin[1], y + bmax[1]
        if wx1 < RECT_X0 or wx0 > RECT_X1 or wy1 < RECT_Y0 or wy0 > RECT_Y1:
            continue
        area = (bmax[0] - bmin[0]) * (bmax[1] - bmin[1])
        zrange = bmax[2] - bmin[2]
        terrain = area > 20000.0 or (area > 3000.0 and zrange < 8.0)
        if not terrain:
            continue
        used[name] = used.get(name, 0) + 1

        # rasterize the collision triangles into the grid cells
        for a, b, c in tris:
            va, vb, vc = verts[a], verts[b], verts[c]
            ax, ay, az = va[0] + x, va[1] + y, va[2] + z
            bx, by, bz = vb[0] + x, vb[1] + y, vb[2] + z
            cx, cy, cz = vc[0] + x, vc[1] + y, vc[2] + z
            minx = min(ax, bx, cx)
            maxx = max(ax, bx, cx)
            miny = min(ay, by, cy)
            maxy = max(ay, by, cy)
            if maxx < RECT_X0 or minx > RECT_X1 or maxy < RECT_Y0 or miny > RECT_Y1:
                continue
            i0 = max(0, int((minx - RECT_X0) / step_x))
            i1 = min(GRID - 1, int((maxx - RECT_X0) / step_x))
            j0 = max(0, int((miny - RECT_Y0) / step_y))
            j1 = min(GRID - 1, int((maxy - RECT_Y0) / step_y))
            den = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
            if abs(den) < 1e-6:
                continue
            for j in range(j0, j1 + 1):
                py = RECT_Y0 + (j + 0.5) * step_y
                for i in range(i0, i1 + 1):
                    px = RECT_X0 + (i + 0.5) * step_x
                    w0 = ((by - cy) * (px - cx) + (cx - bx) * (py - cy)) / den
                    w1 = ((cy - ay) * (px - cx) + (ax - cx) * (py - cy)) / den
                    w2 = 1.0 - w0 - w1
                    if w0 < -1e-4 or w1 < -1e-4 or w2 < -1e-4:
                        continue
                    pz = w0 * az + w1 * bz + w2 * cz
                    if pz < -5.0 or pz > 25.0:
                        continue
                    if grid[j][i] is None or pz > grid[j][i]:
                        grid[j][i] = pz

    print("terrain models used:", sorted(used.items(), key=lambda kv: -kv[1])[:20], file=sys.stderr)
    cells = sum(1 for row in grid for v in row if v is not None)
    print("cells with height", cells, "/", GRID * GRID, file=sys.stderr)
    for j in range(0, GRID, 6):
        py = RECT_Y0 + (j + 0.5) * step_y
        row = []
        for i in range(0, GRID, 4):
            v = grid[j][i]
            row.append("  ." if v is None else "%3.0f" % v)
        print("%7.0f %s" % (py, " ".join(row)), file=sys.stderr)

    with open(OUT, "w") as f:
        f.write("RECT = (%.3f, %.3f, %.3f, %.3f)\n" % (RECT_X0, RECT_Y0, RECT_X1, RECT_Y1))
        f.write("GRID = %d\n" % GRID)
        f.write("HEIGHTS = [\n")
        for row in grid:
            f.write("    [" + ", ".join("None" if v is None else "%.2f" % v for v in row) + "],\n")
        f.write("]\n")
    print("wrote", OUT, file=sys.stderr)


if __name__ == "__main__":
    main()
