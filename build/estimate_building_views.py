import os
import re
import struct
import math
from collections import defaultdict

ROOT = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
DATA = os.path.join(ROOT, "data")
DIR = os.path.join(ROOT, "models", "gta3.dir")
IMG = os.path.join(ROOT, "models", "gta3.img")

# ---------- IDE objects ----------
ide_models = {}
def parse_ide(path):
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
        if mid not in ide_models:
            ide_models[mid] = {"name": parts[1], "num": num, "dist0": dist0}

for dirpath, _, files in os.walk(os.path.join(DATA, "maps")):
    for fn in files:
        if fn.lower().endswith(".ide"):
            parse_ide(os.path.join(dirpath, fn))
parse_ide(os.path.join(DATA, "default.ide"))

# ---------- IPL instances ----------
instances = []  # (mid, x, y, z, scale)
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
        if len(parts) < 6:
            continue
        try:
            mid = int(parts[0])
            x, y, z = float(parts[3]), float(parts[4]), float(parts[5])
            sx = float(parts[6]) if len(parts) > 6 else 1.0
        except ValueError:
            continue
        instances.append((mid, x, y, z, sx))

# ---------- DFF stats ----------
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
    stack = [(0, len(buf))]
    while stack:
        s, e = stack.pop()
        for typ, sz, ver, pos in chunk_walk(buf, s, e):
            if typ == 0x0F:
                geos += 1
                for t2, s2, v2, p2 in chunk_walk(buf, pos + 12, pos + 12 + sz):
                    if t2 == 0x01 and s2 >= 16:
                        flags, nverts, ntris, nmorph = struct.unpack_from("<IIII", buf, p2 + 12)
                        tris += ntris
                        verts += nverts
                    elif t2 == 0x08:
                        for t3, s3, v3, p3 in chunk_walk(buf, p2 + 12, p2 + 12 + s2):
                            if t3 == 0x07:
                                mats += 1
            elif typ in (0x10, 0x1A, 0x14, 0x1F):
                stack.append((pos + 12, pos + 12 + sz))
    return {"tris": tris, "verts": verts, "geos": geos, "mats": mats}


model_stats = {}
for mid, mi in ide_models.items():
    st = dff_stats(mi["name"])
    if st:
        model_stats[mid] = st

# ---------- instance records ----------
high_inst = []
lod_inst = []
for mid, x, y, z, sx in instances:
    mi = ide_models.get(mid)
    if not mi:
        continue
    st = model_stats.get(mid)
    if not st:
        continue
    rec = {
        "mid": mid, "name": mi["name"], "x": x, "y": y, "z": z,
        "sx": sx, "dist0": mi["dist0"], "tris": st["tris"], "verts": st["verts"],
        "mats": st["mats"], "geos": st["geos"],
    }
    if mi["name"].lower().startswith("lod"):
        lod_inst.append(rec)
    else:
        high_inst.append(rec)

print("high instances:", len(high_inst), "lod instances:", len(lod_inst))
print("high tris:", sum(r["tris"] for r in high_inst),
      "mats:", sum(r["mats"] for r in high_inst),
      "geos:", sum(r["geos"] for r in high_inst))
print("lod tris:", sum(r["tris"] for r in lod_inst),
      "mats:", sum(r["mats"] for r in lod_inst),
      "geos:", sum(r["geos"] for r in lod_inst))

# ---------- density hotspots ----------
cells = defaultdict(int)
for r in high_inst:
    cells[(int(math.floor(r["x"] / 200.0)), int(math.floor(r["y"] / 200.0)))] += 1
hot = sorted(cells.items(), key=lambda kv: -kv[1])[:12]
print("\nhotspot 200m cells (cx,cy) -> high instance count:")
for (cx, cy), n in hot:
    print("  %d %d : %d" % (cx, cy, n))

# ---------- view estimate ----------
RADIUS = 40.0
FOVY = math.radians(45.0)  # VC default vertical FOV, ~73 deg horizontal at 16:9
ASPECT = 16.0 / 9.0

def vis_count(insts, cam, yaw_deg, pitch_deg, max_dist):
    cx, cy, cz = cam
    yaw = math.radians(yaw_deg)
    pitch = math.radians(pitch_deg)
    fx = math.sin(yaw) * math.cos(pitch)
    fy = math.cos(yaw) * math.cos(pitch)
    fz = math.sin(pitch)
    # right = forward x up
    rx, ry, rz = math.cos(yaw), -math.sin(yaw), 0.0
    ux = -math.sin(yaw) * math.sin(pitch)
    uy = -math.cos(yaw) * math.sin(pitch)
    uz = math.cos(pitch)
    tan_y = math.tan(FOVY * 0.5)
    tan_x = tan_y * ASPECT
    n = 0
    tris = 0
    mats = 0
    geos = 0
    seen = 0
    for r in insts:
        dx = r["x"] - cx; dy = r["y"] - cy; dz = r["z"] - cz
        d = math.sqrt(dx*dx + dy*dy + dz*dz)
        if d - RADIUS > max_dist:
            continue
        seen += 1
        zf = dx*fx + dy*fy + dz*fz
        if zf < -RADIUS:
            continue
        xr = dx*rx + dy*ry + dz*rz
        yu = dx*ux + dy*uy + dz*uz
        # sphere-frustum: allow radius slack
        if abs(xr) > tan_x * max(zf, 0.0) + RADIUS:
            continue
        if abs(yu) > tan_y * max(zf, 0.0) + RADIUS:
            continue
        n += 1
        tris += r["tris"]
        mats += r["mats"]
        geos += r["geos"]
    return n, tris, mats, geos, seen

def report(label, cam, pitch, yaws, dists):
    print("\n" + label, "cam=(%.0f,%.0f,%.0f)" % cam)
    best = {}
    for dist in dists:
        agg = [0, 0, 0, 0, 0]
        for yaw in yaws:
            v = vis_count(high_inst, cam, yaw, pitch, dist)
            for i in range(5):
                agg[i] += v[i]
        cnt = len(yaws)
        print("  high <=%5dm: inst %6.0f tris %10.0f mats %8.0f geos %7.0f seen %6.0f" %
              (dist, agg[0]/cnt, agg[1]/cnt, agg[2]/cnt, agg[3]/cnt, agg[4]/cnt))
        best[dist] = agg
    return best

# representative points: top hotspot centers (use z=15)
samples = []
for (cx, cy), n in hot[:3]:
    samples.append((cx * 200 + 100, cy * 200 + 100, 15.0))
for cam in samples:
    report("STREET", cam, 0.0, [0, 45, 90, 135, 180, 225, 270, 315], [300, 800, 1500, 3000, 8000, 99999])
    report("AERIAL300", (cam[0], cam[1], 300.0), -35.0, [0, 90, 180, 270], [300, 800, 1500, 3000, 8000, 99999])
    report("AERIAL1000", (cam[0], cam[1], 1000.0), -55.0, [0, 90, 180, 270], [300, 800, 1500, 3000, 8000, 99999])
    report("TOP1500", (cam[0], cam[1], 1500.0), -89.0, [0], [300, 800, 1500, 3000, 8000, 99999])

print("\nFULL MAP high: inst %d tris %d mats %d geos %d" %
      (len(high_inst), sum(r["tris"] for r in high_inst),
       sum(r["mats"] for r in high_inst), sum(r["geos"] for r in high_inst)))
print("FULL MAP lod:  inst %d tris %d mats %d geos %d" %
      (len(lod_inst), sum(r["tris"] for r in lod_inst),
       sum(r["mats"] for r in lod_inst), sum(r["geos"] for r in lod_inst)))

# ---------- architecture subset: IDE draw distance >= 200 m ----------
high_big = [r for r in high_inst if r["dist0"] >= 200.0]
print("\nBIG high (IDE dist>=200m): inst %d tris %d mats %d" %
      (len(high_big), sum(r["tris"] for r in high_big), sum(r["mats"] for r in high_big)))

# ---------- true high counterparts of the LOD models (name[3:] match) ----------
suffix = defaultdict(list)
for mid, mi in ide_models.items():
    suffix[mi["name"][3:].lower()].append(mid)
related_ids = set()
for mid, mi in ide_models.items():
    if not mi["name"].lower().startswith("lod"):
        continue
    for cand in suffix.get(mi["name"][3:].lower(), []):
        cm = ide_models[cand]
        if cand != mid and not cm["name"].lower().startswith("lod"):
            related_ids.add(cand)
            break
rel_high = [r for r in high_inst if r["mid"] in related_ids]
print("LOD high counterparts: inst %d tris %d mats %d" %
      (len(rel_high), sum(r["tris"] for r in rel_high), sum(r["mats"] for r in rel_high)))


def vis_range(insts, cam, yaw_deg, pitch_deg, min_dist, max_dist):
    cx, cy, cz = cam
    yaw = math.radians(yaw_deg)
    pitch = math.radians(pitch_deg)
    fx = math.sin(yaw) * math.cos(pitch)
    fy = math.cos(yaw) * math.cos(pitch)
    fz = math.sin(pitch)
    rx, ry, rz = math.cos(yaw), -math.sin(yaw), 0.0
    ux = -math.sin(yaw) * math.sin(pitch)
    uy = -math.cos(yaw) * math.sin(pitch)
    uz = math.cos(pitch)
    tan_y = math.tan(FOVY * 0.5)
    tan_x = tan_y * ASPECT
    n = tris = mats = geos = 0
    for r in insts:
        dx = r["x"] - cx; dy = r["y"] - cy; dz = r["z"] - cz
        d = math.sqrt(dx*dx + dy*dy + dz*dz)
        if d - RADIUS > max_dist or d + RADIUS < min_dist:
            continue
        zf = dx*fx + dy*fy + dz*fz
        if zf < -RADIUS:
            continue
        xr = dx*rx + dy*ry + dz*rz
        yu = dx*ux + dy*uy + dz*uz
        if abs(xr) > tan_x * max(zf, 0.0) + RADIUS:
            continue
        if abs(yu) > tan_y * max(zf, 0.0) + RADIUS:
            continue
        n += 1; tris += r["tris"]; mats += r["mats"]; geos += r["geos"]
    return n, tris, mats, geos

print("\nCurrent LOD vs LOD-off, no occlusion, FOVY 60deg, r=40m (average over yaws):")
for label, cam, pitch, yaws, near_high in [
    ("STREET 467m", samples[0], 0.0, [0, 45, 90, 135, 180, 225, 270, 315], 467.0),
    ("AERIAL1000", (samples[0][0], samples[0][1], 1000.0), -55.0, [0, 90, 180, 270], 660.0),
    ("TOP1500", (samples[0][0], samples[0][1], 1500.0), -89.0, [0], 660.0),
]:
    cnt = len(yaws)
    cur = [0, 0, 0, 0]
    big = [0, 0, 0, 0]
    rel = [0, 0, 0, 0]
    allh = [0, 0, 0, 0]
    for yaw in yaws:
        a = vis_range(high_inst, cam, yaw, pitch, 0.0, near_high)
        b = vis_range(lod_inst, cam, yaw, pitch, near_high, 8000.0)
        for i in range(4):
            cur[i] += a[i] + b[i]
        c = vis_range(high_big, cam, yaw, pitch, 0.0, 8000.0)
        e = vis_range(rel_high, cam, yaw, pitch, 0.0, 8000.0)
        d = vis_range(high_inst, cam, yaw, pitch, 0.0, 8000.0)
        for i in range(4):
            big[i] += c[i]
            rel[i] += e[i]
            allh[i] += d[i]
    print("  %-10s current: inst %5.0f tris %8.0f mats %6.0f | lod-high: inst %5.0f tris %8.0f mats %6.0f | big-high: inst %5.0f tris %8.0f mats %6.0f | all-high: inst %5.0f tris %8.0f mats %6.0f" %
          (label, cur[0]/cnt, cur[1]/cnt, cur[2]/cnt,
           rel[0]/cnt, rel[1]/cnt, rel[2]/cnt,
           big[0]/cnt, big[1]/cnt, big[2]/cnt,
           allh[0]/cnt, allh[1]/cnt, allh[2]/cnt))
