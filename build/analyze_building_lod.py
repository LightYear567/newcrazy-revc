import os
import re
import struct

ROOT = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
DATA = os.path.join(ROOT, "data")
DIR = os.path.join(ROOT, "models", "gta3.dir")
IMG = os.path.join(ROOT, "models", "gta3.img")

# ---------- IDE objects ----------
ide_models = {}  # id -> dict(name, num, dist0, flags)
for dirpath, _, files in os.walk(os.path.join(DATA, "maps")):
    for fn in files:
        if not fn.lower().endswith(".ide"):
            continue
        path = os.path.join(dirpath, fn)
        section = None
        for raw in open(path, "rb").read().decode("latin1", "replace").splitlines():
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            low = line.lower()
            if low in ("objs", "tobj", "anim", "2dfx", "path", "weap", "clump", "end"):
                section = low
                continue
            if section not in ("objs", "tobj"):
                continue
            parts = [p.strip() for p in line.split(",")]
            if len(parts) < 5:
                continue
            try:
                mid = int(parts[0])
                num = int(parts[3])
                dist0 = float(parts[4])
            except ValueError:
                continue
            name = parts[1]
            if mid not in ide_models:
                ide_models[mid] = {"name": name, "num": num, "dist0": dist0, "flags": 0}

# default.ide also has objs
for path in [os.path.join(DATA, "default.ide")]:
    section = None
    for raw in open(path, "rb").read().decode("latin1", "replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        low = line.lower()
        if low in ("objs", "tobj", "anim", "2dfx", "path", "weap", "clump", "end"):
            section = low
            continue
        if section not in ("objs", "tobj"):
            continue
        parts = [p.strip() for p in line.split(",")]
        if len(parts) < 5:
            continue
        try:
            mid = int(parts[0]); num = int(parts[3]); dist0 = float(parts[4])
        except ValueError:
            continue
        ide_models.setdefault(mid, {"name": parts[1], "num": num, "dist0": dist0, "flags": 0})

# ---------- IPL instances ----------
instances = {}  # id -> count
ipl_files = []
for dirpath, _, files in os.walk(os.path.join(DATA, "maps")):
    for fn in files:
        if fn.lower().endswith(".ipl"):
            ipl_files.append(os.path.join(dirpath, fn))
for path in ipl_files:
    section = None
    for raw in open(path, "rb").read().decode("latin1", "replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        low = line.lower()
        if low in ("inst", "cull", "zone", "path", "end"):
            section = low
            continue
        if section != "inst":
            continue
        parts = [p.strip() for p in line.split(",")]
        if len(parts) < 4:
            continue
        try:
            mid = int(parts[0])
        except ValueError:
            continue
        instances[mid] = instances.get(mid, 0) + 1

# ---------- DFF triangle counts ----------
def read_dir():
    entries = {}
    b = open(DIR, "rb").read()
    for i in range(len(b) // 32):
        off, size, name = struct.unpack_from("<II24s", b, i * 32)
        n = name.split(b"\0")[0].decode("latin1").lower()
        entries[n] = (off, size)
    return entries

dir_entries = read_dir()
img = open(IMG, "rb")


def chunk_walk(buf, start, end):
    pos = start
    while pos + 12 <= end:
        typ, size, ver = struct.unpack_from("<III", buf, pos)
        if pos + 12 + size > end:
            break
        yield typ, size, ver, pos
        pos += 12 + size


def dff_stats(name):
    key = name.lower() + ".dff"
    ent = dir_entries.get(key)
    if not ent:
        return None
    off, size = ent
    img.seek(off * 2048)
    buf = img.read(size * 2048)
    if len(buf) < 12:
        return None
    tris = verts = geos = mats = 0
    # top-level clump -> geometry list; recurse into all chunks looking for Geometry
    stack = [(0, len(buf))]
    while stack:
        s, e = stack.pop()
        for typ, sz, ver, pos in chunk_walk(buf, s, e):
            if typ == 0x0F:  # Geometry
                geos += 1
                # find struct chunk 0x01 inside geometry
                for t2, s2, v2, p2 in chunk_walk(buf, pos + 12, pos + 12 + sz):
                    if t2 == 0x01 and s2 >= 16:
                        flags, nverts, ntris, nmorph = struct.unpack_from("<IIII", buf, p2 + 12)
                        tris += ntris
                        verts += nverts
                    elif t2 == 0x08:  # MaterialList
                        for t3, s3, v3, p3 in chunk_walk(buf, p2 + 12, p2 + 12 + s2):
                            if t3 == 0x07:
                                mats += 1
            elif typ in (0x10, 0x1A, 0x14, 0x1F):  # clump, geometry list, atomic, frame list
                stack.append((pos + 12, pos + 12 + sz))
    return {"tris": tris, "verts": verts, "geos": geos, "mats": mats}

# Only high models: skip explicit LOD model names
high_instances = 0
lod_instances = 0
high_tris = 0
high_verts = 0
high_draws = 0
high_atomics = 0
lod_tris = 0
lod_draws = 0
high_models = set()
missing = set()
missing_inst = 0
for mid, count in instances.items():
    mi = ide_models.get(mid)
    if not mi:
        missing_inst += count
        continue
    name = mi["name"]
    if name.lower().startswith("lod"):
        lod_instances += count
        st = dff_stats(name)
        if st:
            lod_tris += st["tris"] * count
            lod_draws += st["mats"] * count
        continue
    st = dff_stats(name)
    if not st:
        missing.add(name)
        missing_inst += count
        continue
    high_instances += count
    high_tris += st["tris"] * count
    high_verts += st["verts"] * count
    high_draws += st["mats"] * count
    high_atomics += st["geos"] * count
    high_models.add(name)

total_instances = sum(instances.values())
print("IDE models:", len(ide_models), "IPL files:", len(ipl_files))
print("IPL instances total:", total_instances)
print("high instances:", high_instances, "LOD instances:", lod_instances)
print("unique high models:", len(high_models))
print("high triangles:", high_tris, "high vertices:", high_verts)
print("high material draws:", high_draws, "high atomic draws:", high_atomics)
print("LOD triangles:", lod_tris, "LOD material draws:", lod_draws)
print("avg tris/instance:", high_tris / max(1, high_instances))
print("avg material draws/instance:", high_draws / max(1, high_instances))
print("missing models:", len(missing), "missing instances:", missing_inst)
print("missing sample:", sorted(missing)[:15])
