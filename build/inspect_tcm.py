"""Dump per-submesh geometry stats from a .tcm so we can see where the face
decals (sclera / brows / lashes) actually sit relative to the skin surface."""

import struct, sys, math

names = ["颜", "颜2", "白目", "眉", "二重", "睫", "口", "齿", "星目", "目",
         "髪", "头饰", "花蕊", "衣", "飘带", "裙", "南瓜裤", "肌", "元素+", "髪+"]

path = sys.argv[1] if len(sys.argv) > 1 else "data/toonchar/lumine.tcm"
data = open(path, "rb").read()

off = 0
magic, ver, nverts, nsub, resv = struct.unpack_from("<4s4I", data, off)
off += 20
print("magic=%s ver=%d verts=%d submesh=%d" % (magic, ver, nverts, nsub))

subs = []
for i in range(nsub):
    first, cnt, texset, mode, flags, shmul, spec, rim, oscale = struct.unpack_from("<2I3i4f", data, off)
    off += 36
    subs.append(dict(i=i, first=first, cnt=cnt, tex=texset, mode=mode, flags=flags,
                     shmul=shmul, spec=spec, rim=rim, oscale=oscale))

STRIDE = 44
base = off
verts = []
for i in range(nverts):
    o = base + i * STRIDE
    p = struct.unpack_from("<3f", data, o)
    n = struct.unpack_from("<3f", data, o + 12)
    uv = struct.unpack_from("<2f", data, o + 24)
    w = struct.unpack_from("<3f", data, o + 32)
    verts.append((p, n, uv, w))

print("expected end=%d actual=%d" % (base + nverts * STRIDE, len(data)))

for s in subs:
    pts = [verts[s["first"] + k][0] for k in range(s["cnt"])]
    if not pts:
        print("%-8s EMPTY" % names[s["i"]])
        continue
    xs = [p[0] for p in pts]; ys = [p[1] for p in pts]; zs = [p[2] for p in pts]
    cx = sum(xs)/len(xs); cy = sum(ys)/len(ys); cz = sum(zs)/len(zs)
    uvs = [verts[s["first"] + k][2] for k in range(s["cnt"])]
    us = [q[0] for q in uvs]; vs = [q[1] for q in uvs]
    # Winding check: the geometric normal implied by the triangle order must
    # agree with the stored vertex normals, otherwise the submesh is culled.
    agree = 0; total = 0; dots = 0.0
    for k in range(0, s["cnt"] - 2, 3):
        p0 = verts[s["first"] + k][0]; p1 = verts[s["first"] + k + 1][0]
        p2 = verts[s["first"] + k + 2][0]
        e1 = (p1[0]-p0[0], p1[1]-p0[1], p1[2]-p0[2])
        e2 = (p2[0]-p0[0], p2[1]-p0[1], p2[2]-p0[2])
        nx = e1[1]*e2[2] - e1[2]*e2[1]
        ny = e1[2]*e2[0] - e1[0]*e2[2]
        nz = e1[0]*e2[1] - e1[1]*e2[0]
        ln = math.sqrt(nx*nx + ny*ny + nz*nz)
        if ln < 1e-12:
            continue
        nx /= ln; ny /= ln; nz /= ln
        vn = verts[s["first"] + k][1]
        d = nx*vn[0] + ny*vn[1] + nz*vn[2]
        dots += d; total += 1
        if d > 0.0:
            agree += 1
    print("%-8s i=%2d n=%5d tri=%5d tex=%d mode=%d flags=%d oscale=%.2f  c=(%+.4f %+.4f %+.4f)  y[%+.3f %+.3f]  uv[%.3f..%.3f , %.3f..%.3f]  wind=%d/%d dot=%+.2f"
          % (names[s["i"]] if s["i"] < len(names) else "??", s["i"], s["cnt"], s["cnt"]//3,
             s["tex"], s["mode"], s["flags"], s["oscale"], cx, cy, cz,
             min(ys), max(ys), min(us), max(us), min(vs), max(vs),
             agree, total, dots/max(1, total)))
