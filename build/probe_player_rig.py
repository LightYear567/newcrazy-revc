# Ground-truth dump of a VC ped DFF: frame matrices (all 12 floats), HAnim node
# table, skin bone table and the inverse bind matrices stored in the file.
#
#   python build/probe_player_rig.py [player|csplay|diaz|...]
#
# Different from probe_dff.py: the chunk size fields in VC DFFs are not
# trustworthy, so this one locates chunks by scanning for the raw tag bytes and
# then validating the payload, instead of trusting the declared size.

import struct
import sys

IMG = r'D:/BaiduNetdiskDownload/GTAVC2COPY/GTAVC/models/gta3.img'

ID_STRUCT = 0x01
ID_CLUMP = 0x10
ID_GEOMETRY = 0x0F
ID_FRAMELIST = 0x0E
ID_SKIN = 0x116
ID_HANIM = 0x11E

TAGS = {0: 'root', 1: 'pelvis', 2: 'spine', 3: 'spine1', 4: 'neck', 5: 'head',
        21: 'r_clavicle', 22: 'r_upperarm', 23: 'r_forearm', 24: 'r_hand', 25: 'r_finger',
        31: 'l_clavicle', 32: 'l_upperarm', 33: 'l_forearm', 34: 'l_hand', 35: 'l_finger',
        41: 'l_thigh', 42: 'l_calf', 43: 'l_foot',
        51: 'r_thigh', 52: 'r_calf', 53: 'r_foot',
        2000: 'l_toe', 2001: 'r_toe'}


def load_img():
    data = open(IMG, 'rb').read()
    dirdata = open(IMG.replace('.img', '.dir'), 'rb').read()
    ent = {}
    for off in range(0, len(dirdata) - 31, 32):
        raw = dirdata[off:off + 32]
        offset, size = struct.unpack('<II', raw[:8])
        name = raw[8:32].split(b'\0')[0].decode('latin1').lower()
        if name:
            ent[name] = (offset * 2048, size * 2048)
    return data, ent


def tag_positions(buf, tag):
    """Every byte offset where the u32 tag appears (LE)."""
    pat = struct.pack('<I', tag)
    out = []
    p = buf.find(pat)
    while p >= 0:
        out.append(p)
        p = buf.find(pat, p + 1)
    return out


def mat3_from_rows(rows):
    """rows = ((rx,ry,rz),(ux,uy,uz),(ax,ay,az)) -> 4x4 row-vector world matrix."""
    return ((rows[0][0], rows[0][1], rows[0][2], 0.0),
            (rows[1][0], rows[1][1], rows[1][2], 0.0),
            (rows[2][0], rows[2][1], rows[2][2], 0.0),
            (0.0, 0.0, 0.0, 1.0))


def mat_mul(a, b):
    """Row-vector convention: p*(A*B) = (p*A)*B.  4x4 tuples of tuples."""
    o = [[0.0] * 4 for _ in range(4)]
    for r in range(4):
        for c in range(4):
            s = 0.0
            for k in range(4):
                s += a[r][k] * b[k][c]
            o[r][c] = s
    return tuple(tuple(row) for row in o)


def dump(name):
    data, ent = load_img()
    key = name.lower() + '.dff'
    if key not in ent:
        print(name, 'MISSING')
        return
    off, size = ent[key]
    buf = data[off:off + size]
    print('=== %s  bytes=%d ===' % (key, size))

    # ---------------- frame list ----------------
    frames = []
    for p in tag_positions(buf, ID_FRAMELIST):
        if p + 28 > len(buf):
            continue
        if struct.unpack('<I', buf[p + 12:p + 16])[0] != ID_STRUCT:
            continue
        n = struct.unpack('<I', buf[p + 24:p + 28])[0]
        if not (1 <= n <= 256) or p + 28 + n * 56 > len(buf):
            continue
        fp = p + 28
        for i in range(n):
            v = struct.unpack('<12f2i', buf[fp:fp + 56])
            fp += 56
            frames.append({'i': i, 'rows': (v[0:3], v[3:6], v[6:9]),
                           'pos': v[9:12], 'parent': v[12], 'flags': v[13]})
        print('framelist at %d  frames=%d' % (p, n))
        break

    print('--- frame local matrices (right | up | at | pos | parent) ---')
    for f in frames:
        r = f['rows']
        print('  [%2d] p=%2d  right=%7.4f %7.4f %7.4f  up=%7.4f %7.4f %7.4f  '
              'at=%7.4f %7.4f %7.4f  pos=%8.4f %8.4f %8.4f'
              % (f['i'], f['parent'],
                 r[0][0], r[0][1], r[0][2], r[1][0], r[1][1], r[1][2],
                 r[2][0], r[2][1], r[2][2],
                 f['pos'][0], f['pos'][1], f['pos'][2]))

    # world bind matrices by composing down the hierarchy (row-vector: child*parent)
    world = [None] * len(frames)
    for f in frames:
        L = mat_mul(mat3_from_rows(f['rows']),
                    ((1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0),
                     (f['pos'][0], f['pos'][1], f['pos'][2], 1.0)))
        world[f['i']] = L if f['parent'] < 0 else mat_mul(L, world[f['parent']])
    print('--- frame world bind positions ---')
    for f in frames:
        W = world[f['i']]
        print('  [%2d] worldpos=%8.4f %8.4f %8.4f' % (f['i'], W[3][0], W[3][1], W[3][2]))

    # ---------------- geometry header + bbox ----------------
    ntri = nvert = -1
    gp = -1
    for p in tag_positions(buf, ID_GEOMETRY):
        if p + 40 > len(buf):
            continue
        if struct.unpack('<I', buf[p + 12:p + 16])[0] != ID_STRUCT:
            continue
        fl, nt, nv, nm = struct.unpack('<4I', buf[p + 24:p + 40])
        if 0 < nt < 200000 and 0 < nv < 200000 and 1 <= nm <= 8:
            gp, ntri, nvert = p, nt, nv
            print('geometry at %d  flags=0x%x tris=%d verts=%d morph=%d' % (p, fl, nt, nv, nm))
            # morph target 0: Struct chunk -> sphere(4) + hasBox + box(6) + verts
            mt = p + 40
            print('  bytes @geom+40: %s' % ' '.join('%02x' % b for b in buf[mt:mt + 24]))
            break

    # ---------------- HAnim ----------------
    tags = []
    for p in tag_positions(buf, ID_HANIM):
        if p + 36 > len(buf):
            continue
        if struct.unpack('<I', buf[p + 12:p + 16])[0] != ID_STRUCT:
            continue
        ver, nodeid, nn = struct.unpack('<3I', buf[p + 24:p + 36])
        if not (1 <= nn <= 128) or p + 36 + nn * 12 > len(buf):
            continue
        print('hanim at %d  ver=%d nodeId=%d nodes=%d' % (p, ver, nodeid, nn))
        hp = p + 36
        for k in range(nn):
            nid, nidx, nfl = struct.unpack('<3I', buf[hp:hp + 12])
            hp += 12
            tags.append(nid)
            print('  hier[%2d] frame=%2d tag=%2d %-12s flags=0x%x'
                  % (k, nidx, nid, TAGS.get(nid, '?'), nfl))
        break
    if not tags:
        print('!! no HAnim found')

    # ---------------- skin ----------------
    for p in tag_positions(buf, ID_SKIN):
        if p + 40 > len(buf):
            continue
        if struct.unpack('<I', buf[p + 12:p + 16])[0] != ID_STRUCT:
            continue
        nb, nu, mw, un = struct.unpack('<4I', buf[p + 24:p + 40])
        if not (1 <= nb <= 128 and nu <= nb and mw <= 4):
            continue
        need = nu + nvert + nvert * 16 + nb * 64
        if p + 40 + need > len(buf) + 64:
            print('  skin candidate at %d rejected: need=%d avail=%d'
                  % (p, need, len(buf) - p - 40))
            continue
        print('skin at %d  bones=%d used=%d maxW=%d' % (p, nb, nu, mw))
        sp = p + 40
        used = list(buf[sp:sp + nu]); sp += nu
        vidx = list(buf[sp:sp + nvert]); sp += nvert
        wts = struct.unpack('<%df' % (nvert * 4), buf[sp:sp + 16 * nvert]); sp += 16 * nvert
        print('  usedBones=%s' % used)
        print('--- inverse bind matrices as stored in the DFF ---')
        for b in range(nb):
            m = struct.unpack('<16f', buf[sp:sp + 64]); sp += 64
            print('  inv[%2d] tag=%-12s  pos=%8.4f %8.4f %8.4f   r=%6.3f %6.3f %6.3f  u=%6.3f %6.3f %6.3f  a=%6.3f %6.3f %6.3f'
                  % (b, TAGS.get(tags[b], '?') if b < len(tags) else '?',
                     m[12], m[13], m[14],
                     m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]))
        cnt = [0] * nb
        for i in range(nvert):
            if vidx[i] < nb and wts[i * 4] > 0:
                cnt[vidx[i]] += 1
        print('  verts per bone: %s' % cnt)
        break
    else:
        print('!! no skin found')


for nm in (sys.argv[1:] or ['player']):
    dump(nm)
    print()
