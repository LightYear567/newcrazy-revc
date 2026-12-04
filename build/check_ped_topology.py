#!/usr/bin/env python3
"""Report the BinMesh (0x050E) topology of the beach ped DFFs.

The crowd VAT draws every model with D3DPT_TRIANGLELIST. If a model's meshes
are triangle strips, that keeps only one third of the faces and wires the rest
to the wrong vertices, which looks exactly like "missing polygons plus wrong
textures". This tool answers the question from the shipped assets instead of
guessing.

    python build/check_ped_topology.py
"""
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIRF = os.path.join(ROOT, "models", "gta3.dir")
IMGF = os.path.join(ROOT, "models", "gta3.img")

BINMESH = 0x050E
ID_STRUCT = 0x0001


def load_dir():
    data = open(DIRF, "rb").read()
    out = []
    for i in range(0, len(data) - 31, 32):
        off, size = struct.unpack("<II", data[i:i + 8])
        name = data[i + 8:i + 32].split(b"\0")[0].decode("latin-1")
        out.append((name, off, size))
    return out


def find_binmesh(buf):
    """Brute-force every plausible 0x050E header; RW nesting is irregular."""
    hits = []
    for i in range(0, len(buf) - 40, 4):
        ctype, csize, _ver = struct.unpack("<III", buf[i:i + 12])
        if ctype != BINMESH or csize < 16 or csize > 200000 or i + csize > len(buf):
            continue
        d = i + 12
        if struct.unpack("<I", buf[d:d + 4])[0] == ID_STRUCT:
            if struct.unpack("<I", buf[d:d + 4])[0] != ID_STRUCT:
                continue
            d += 12
        if d + 8 > len(buf):
            continue
        flags, nmesh = struct.unpack("<II", buf[d:d + 8])
        if flags not in (0, 1) or not (1 <= nmesh <= 16):
            continue
        meshes = []
        q = d + 8
        ok = True
        for _k in range(nmesh):
            if q + 8 > len(buf):
                ok = False
                break
            ni, io = struct.unpack("<II", buf[q:q + 8])
            if ni > 300000 or io > 300000:
                ok = False
                break
            meshes.append((ni, io))
            q += 8
        if ok:
            hits.append((flags, nmesh, meshes))
    return hits


def read_img(off, sectors, img_size):
    """gta3.dir stores a sector offset and a sector count, not a byte size."""
    delta = off * 2048
    length = sectors * 2048
    if delta + length > img_size:
        length = img_size - delta
    with open(IMGF, "rb") as f:
        f.seek(delta)
        buf = f.read(length)
    if len(buf) < 16:
        return None
    head = struct.unpack("<I", buf[:4])[0]
    if head not in (0x10, 0x01, 0x1A, 0x1C, 0x0C, 0x0F):
        return None
    return buf


def main():
    img_size = os.path.getsize(IMGF)
    ents = load_dir()
    print("[topo] dir entries: %d   img: %d bytes" % (len(ents), img_size))
    for n, o, s in ents[:3]:
        print("[topo]   sample %-16s off=%d size=%d" % (n, o, s))

    import re
    pat = re.compile(r"^(b|h|w)(f|m)(y|o)be\.dff$", re.I)
    targets = [e for e in ents if pat.match(e[0])]
    print("[topo] beach ped DFFs: %d" % len(targets))
    if not targets:
        print("[topo] no *be.dff found; listing the first 20 names for reference")
        for n, _o, _s in ents[:20]:
            print("[topo]   " + n)
        return 1

    strips = 0
    lists = 0
    missing = 0
    for name, off, size in targets:
        buf = read_img(off, size, img_size)
        if buf is None:
            missing += 1
            print("[topo] %-14s UNREADABLE (off=%d size=%d)" % (name, off, size))
            continue
        hits = find_binmesh(buf)
        if not hits:
            missing += 1
            print("[topo] %-14s no 0x050E found (%d bytes)" % (name, len(buf)))
            continue
        for flags, nmesh, meshes in hits:
            kind = "STRIP" if flags == 1 else "LIST"
            tris = 0
            for ni, _io in meshes:
                tris += max(0, ni - 2) if flags == 1 else ni // 3
            print("[topo] %-14s %-5s meshes=%d indices=%s triangles=%d"
                  % (name, kind, nmesh,
                     ",".join(str(m[0]) for m in meshes), tris))
            if flags == 1:
                strips += 1
            else:
                lists += 1

    print("")
    print("[topo] summary: list=%d strip=%d unreadable=%d" % (lists, strips, missing))
    if strips and not lists:
        print("[topo] VERDICT: every beach ped is a triangle STRIP; the renderer must not use TRIANGLELIST")
    elif lists and not strips:
        print("[topo] VERDICT: triangle LIST; topology is not the cause of the broken faces")
    else:
        print("[topo] VERDICT: mixed topologies; the bake must convert strips to lists")
    return 0


if __name__ == "__main__":
    sys.exit(main())
