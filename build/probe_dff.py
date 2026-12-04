# Dump the skeleton/skin of a GTA VC DFF inside gta3.img.
#
#   python build/probe_dff.py player [csplay ...]
#
# VC-era DFFs put their chunks at odd byte offsets and the declared sub-chunk
# sizes are not always consistent with the actual layout, so this probe scans
# for chunk headers and validates each candidate instead of walking the tree.
#
# What it reports is the ground truth for the rig work: the frame hierarchy and
# rest translations, the HAnim node ids (bone tags, in hierarchy order - VC DFFs
# carry no frame names), and the skin: bone count, per-vertex weights and the
# inverse bind matrices.

import struct
import sys

IMG = r'D:/BaiduNetdiskDownload/GTAVC2COPY/GTAVC/models/gta3.img'

ID_STRUCT = 0x01
ID_CLUMP = 0x10
ID_ATOMIC = 0x14
ID_GEOMETRY = 0x0F
ID_FRAMELIST = 0x0E
ID_GEOMETRYLIST = 0x1A
ID_SKIN = 0x116
ID_HANIM = 0x11E

TAGS = {0: 'root', 1: 'pelvis', 2: 'spine', 3: 'spine1', 4: 'neck', 5: 'head',
        21: 'r_clavicle', 22: 'r_upperarm', 23: 'r_forearm', 24: 'r_hand', 25: 'r_finger',
        31: 'l_clavicle', 32: 'l_upperarm', 33: 'l_forearm', 34: 'l_hand', 35: 'l_finger',
        41: 'l_thigh', 42: 'l_calf', 43: 'l_foot',
        51: 'r_thigh', 52: 'r_calf', 53: 'r_foot'}


def entries():
    data = open(IMG, 'rb').read()
    dirdata = open(IMG.replace('.img', '.dir'), 'rb').read()
    ent = {}
    for off in range(0, len(dirdata) - 31, 32):
        raw = dirdata[off:off+32]
        offset, size = struct.unpack('<II', raw[:8])
        name = raw[8:32].split(b'\0')[0].decode('latin1').lower()
        if name:
            ent[name] = (offset*2048, size*2048)
    return data, ent


def hdr(buf, p):
    return struct.unpack('<3I', buf[p:p+12])


def scan(buf, want, lo, hi, validate):
    out = []
    for p in range(lo, hi-12):
        t, s, v = hdr(buf, p)
        if t != want:
            continue
        if s <= 0 or p + 12 + s > len(buf) + 8:
            continue
        d = validate(buf, p, s)
        if d is not None:
            out.append(d)
    return out


def dump(name):
    data, ent = entries()
    key = name.lower() + '.dff'
    if key not in ent:
        print(name, 'MISSING')
        return
    off, size = ent[key]
    buf = data[off:off+size]
    print('=== %s  bytes=%d ===' % (key, size))

    # ---- frame list: [count][56B frames][plugin chunks] ----
    def v_framelist(b, p, s):
        if struct.unpack('<I', b[p+12:p+16])[0] != ID_STRUCT:
            return None
        n = struct.unpack('<I', b[p+24:p+28])[0]
        if 1 <= n <= 256 and p + 28 + n*56 <= len(b):
            return (p, n)
        return None
    fl = scan(buf, ID_FRAMELIST, 0, len(buf), v_framelist)
    frames = []
    if not fl:
        print('no frame list')
    else:
        p, n = fl[0]
        fp = p + 28
        for i in range(n):
            vals = struct.unpack('<12f2i', b'' or buf[fp:fp+56])
            fp += 56
            frames.append({'i': i, 'pos': vals[9:12], 'parent': vals[12],
                           'rot': vals[0:9], 'name': None})
        print('frames=%d' % n)
        for f in frames:
            print('  [%2d] parent=%2d pos=(%8.4f %8.4f %8.4f)' %
                  (f['i'], f['parent'], f['pos'][0], f['pos'][1], f['pos'][2]))

    # ---- geometry: header + struct ----
    def v_geom(b, p, s):
        if struct.unpack('<I', b[p+12:p+16])[0] != ID_STRUCT:
            return None
        flags, ntri, nvert, nmorph = struct.unpack('<4I', b[p+24:p+40])
        if 0 < ntri < 200000 and 0 < nvert < 200000 and 1 <= nmorph <= 8:
            return (p, flags, ntri, nvert, nmorph)
        return None
    geos = scan(buf, ID_GEOMETRY, 0, len(buf), v_geom)
    if not geos:
        print('no geometry')
        return
    gp, flags, ntri, nvert, nmorph = geos[0]
    print('geom at %d flags=0x%x tris=%d verts=%d morph=%d' % (gp, flags, ntri, nvert, nmorph))
    # bbox of morph target 0
    mp = gp + 40
    bmin = struct.unpack('<3f', buf[mp:mp+12])
    bmax = struct.unpack('<3f', buf[mp+12:mp+24])
    print('  bbox (%.3f %.3f %.3f)..(%.3f %.3f %.3f)' %
          (bmin[0], bmin[1], bmin[2], bmax[0], bmax[1], bmax[2]))

    # ---- HAnim plugin ----
    def v_hanim(b, p, s):
        if p+12+12 > len(b):
            return None
        if struct.unpack('<I', b[p+12:p+16])[0] != ID_STRUCT:
            return None
        ver, nodeId, nnodes = struct.unpack('<3I', b[p+24:p+36])
        if 1 <= nnodes <= 128 and p+36+nnodes*12 <= len(b):
            return (p, nodeId, nnodes)
        return None
    hanims = scan(buf, ID_HANIM, gp, min(gp+len(buf), len(buf)), v_hanim)
    tags = []
    if hanims:
        p, nodeId, nnodes = hanims[0]
        hp = p + 36
        print('HAnim nodeId=%d nodes=%d' % (nodeId, nnodes))
        for k in range(nnodes):
            nid, nidx, nflags = struct.unpack('<3I', buf[hp:hp+12])
            hp += 12
            tags.append(nid)
            print('  node %2d tag=%2d %-12s flags=0x%x' % (nidx, nid, TAGS.get(nid, '?'), nflags))
    else:
        print('no HAnim plugin')

    # ---- skin plugin ----
    def v_skin(b, p, s):
        if struct.unpack('<I', b[p+12:p+16])[0] != ID_STRUCT:
            return None
        nb, nu, mw, _ = struct.unpack('<4I', b[p+24:p+40])
        if not (1 <= nb <= 128 and nu <= nb and mw <= 4):
            return None
        need = nu + nvert + nvert*16 + nb*64
        if p + 40 + need > len(b):
            return None
        return (p, nb, nu, mw)
    skins = scan(buf, ID_SKIN, gp, len(buf), v_skin)
    if not skins:
        print('no skin plugin')
        return
    p, nb, nu, mw = skins[0]
    sp = p + 40
    print('skin bones=%d used=%d maxWeights=%d at %d' % (nb, nu, mw, p))
    used = list(buf[sp:sp+nu]); sp += nu
    vidx = list(buf[sp:sp+nvert]); sp += nvert
    wts = struct.unpack('<%df' % (nvert*4), buf[sp:sp+16*nvert]); sp += 16*nvert
    print('  usedBones: %s' % used)
    for b in range(nb):
        m = struct.unpack('<16f', buf[sp:sp+64]); sp += 64
        print('    bone[%2d] tag=%-12s invBindPos=(%8.4f %8.4f %8.4f)  right=(%6.3f %6.3f %6.3f)' %
              (b, TAGS.get(tags[b], '?') if b < len(tags) else '?',
               m[12], m[13], m[14], m[0], m[1], m[2]))
    use = [0]*nb
    for i in range(nvert):
        if vidx[i] < nb and wts[i*4] > 0:
            use[vidx[i]] += 1
    print('  verts per bone: %s' % use)

    # dump the full skin to a side file for the retarget step
    out = name.lower() + '_skin.txt'
    with open(out, 'w') as f:
        f.write('frames %d\n' % len(frames))
        for fr in frames:
            f.write('F %d %d %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f\n' %
                    (fr['i'], fr['parent'], fr['rot'][0], fr['rot'][1], fr['rot'][2],
                     fr['rot'][3], fr['rot'][4], fr['rot'][5], fr['rot'][6], fr['rot'][7],
                     fr['rot'][8], 0.0, 0.0, 0.0, 0.0))
        for b, t in enumerate(tags):
            f.write('T %d %d\n' % (b, t))
    print('wrote %s' % out)


for nm in (sys.argv[1:] or ['player']):
    dump(nm)
    print()
