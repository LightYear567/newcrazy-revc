# Invert the inverse bind matrices of a VC ped skin and print, for every bone,
# the bind position it implies in the space where the skinned mesh lives.
#
#   python build/probe_bindinv.py player
#
# The Skin plugin stores invBind = inverse(bindWorld), so inverting it back gives
# the bind world matrix.  Its translation row is the bone position in mesh space,
# which is the layout the exported character mesh has to match.

import struct
import sys

IMG = r'D:/BaiduNetdiskDownload/GTAVC2COPY/GTAVC/models/gta3.img'

TAGS = {0: 'root', 1: 'pelvis', 2: 'spine', 3: 'spine1', 4: 'neck', 5: 'head',
        21: 'r_clav', 22: 'r_uparm', 23: 'r_forearm', 24: 'r_hand', 25: 'r_finger',
        31: 'l_clav', 32: 'l_uparm', 33: 'l_forearm', 34: 'l_hand', 35: 'l_finger',
        41: 'l_thigh', 42: 'l_calf', 43: 'l_foot',
        51: 'r_thigh', 52: 'r_calf', 53: 'r_foot',
        2000: 'l_toe', 2001: 'r_toe'}


def load(name):
    data = open(IMG, 'rb').read()
    dirdata = open(IMG.replace('.img', '.dir'), 'rb').read()
    ent = {}
    for off in range(0, len(dirdata) - 31, 32):
        raw = dirdata[off:off + 32]
        offset, size = struct.unpack('<II', raw[:8])
        nm = raw[8:32].split(b'\0')[0].decode('latin1').lower()
        if nm:
            ent[nm] = (offset * 2048, size * 2048)
    off, size = ent[name.lower() + '.dff']
    return data[off:off + size]


def find_chunk(buf, tag, libid=0x0C02FFFF):
    pat = struct.pack('<I', libid)
    q = buf.find(pat)
    while q >= 0:
        if q >= 8:
            cid, cs = struct.unpack('<II', buf[q - 8:q])
            if cid == tag and 0 < cs < len(buf):
                yield (q - 8, cs)
        q = buf.find(pat, q + 1)


def inv_affine(M):
    """M = (right, up, at, pos) rows -> inverse of the same shape."""
    R = [list(M[r][:3]) for r in range(3)]
    t = list(M[3][:3])
    # inverse of a 3x3 by cofactors
    a, b, c = R[0]
    d, e, f = R[1]
    g, h, i = R[2]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    if abs(det) < 1e-12:
        return None
    id_ = 1.0 / det
    Ri = [[(e * i - f * h) * id_, (c * h - b * i) * id_, (b * f - c * e) * id_],
          [(f * g - d * i) * id_, (a * i - c * g) * id_, (c * d - a * f) * id_],
          [(d * h - e * g) * id_, (b * g - a * h) * id_, (a * e - b * d) * id_]]
    # t' = -t * Ri   (row-vector)
    ti = [-(t[0] * Ri[0][k] + t[1] * Ri[1][k] + t[2] * Ri[2][k]) for k in range(3)]
    return ((Ri[0][0], Ri[0][1], Ri[0][2], 0.0),
            (Ri[1][0], Ri[1][1], Ri[1][2], 0.0),
            (Ri[2][0], Ri[2][1], Ri[2][2], 0.0),
            (ti[0], ti[1], ti[2], 1.0))


def run(name):
    buf = load(name)
    print('=== %s.dff bytes=%d ===' % (name, len(buf)))

    # frame tags in file order == frame order
    fp_tags = []
    for p2, s2 in sorted(find_chunk(buf, 0x11E)):
        if s2 == 12:
            _v, tag, _f = struct.unpack('<3I', buf[p2 + 12:p2 + 24])
            fp_tags.append(tag)

    skin = None
    for p2, s2 in find_chunk(buf, 0x116):
        if s2 > 1000:
            skin = (p2, s2)
            break
    p2, s2 = skin
    sp = p2 + 12
    nb, nu, nw, pad = struct.unpack('<4B', buf[sp:sp + 4])
    nvert = (s2 - 4 - nb * 68) // 20
    q = sp + 4 + nvert * 4 + nvert * 16
    raw = []
    for b in range(nb):
        q += 4                                   # 0xdeaddead marker
        m = struct.unpack('<16f', buf[q:q + 64])
        q += 64
        raw.append(((m[0], m[1], m[2], 0.0), (m[4], m[5], m[6], 0.0),
                    (m[8], m[9], m[10], 0.0), (m[12], m[13], m[14], 1.0)))

    print('bones=%d nvert=%d' % (nb, nvert))
    print('--- bind positions in MESH space (= inverse of the stored invBind) ---')
    pos = []
    for b in range(nb):
        B = inv_affine(raw[b])
        if B is None:
            print('  inv[%2d] singular' % b)
            pos.append(None)
            continue
        pos.append(B[3])
        print('  inv[%2d] bindPos = %8.4f %8.4f %8.4f     right=%6.3f %6.3f %6.3f'
              % (b, B[3][0], B[3][1], B[3][2], B[0][0], B[0][1], B[0][2]))

    ok = [p for p in pos if p]
    if ok:
        print('mesh-space bbox: x %.3f..%.3f  y %.3f..%.3f  z %.3f..%.3f' % (
            min(p[0] for p in ok), max(p[0] for p in ok),
            min(p[1] for p in ok), max(p[1] for p in ok),
            min(p[2] for p in ok), max(p[2] for p in ok)))

    # guess tag per skin bone: match against the frame bind positions
    print('--- which frame does each skin bone correspond to? ---')
    # frames world
    for p3, s3 in find_chunk(buf, 0x0E):
        n = struct.unpack('<I', buf[p3 + 24:p3 + 28])[0]
        if 1 <= n <= 256 and p3 + 28 + n * 56 <= len(buf):
            break
    frames = []
    fp = p3 + 28
    for i in range(n):
        v = struct.unpack('<12f2i', buf[fp:fp + 56])
        fp += 56
        frames.append((v[0:3], v[3:6], v[6:9], v[9:12], v[12]))
    world = [None] * n
    for i, (rr, uu, aa, pp, par) in enumerate(frames):
        L = ((rr[0], rr[1], rr[2], 0.0), (uu[0], uu[1], uu[2], 0.0),
             (aa[0], aa[1], aa[2], 0.0), (pp[0], pp[1], pp[2], 1.0))
        if par < 0:
            world[i] = L
        else:
            P = world[par]
            world[i] = tuple(tuple(sum(L[r][k] * P[k][c] for k in range(4)) for c in range(4))
                             for r in range(4))
    for b in range(nb):
        if pos[b] is None:
            continue
        best, bd = -1, 1e9
        for f in range(n):
            d = sum((pos[b][k] - world[f][3][k]) ** 2 for k in range(3))
            if d < bd:
                bd, best = d, f
        print('  skin[%2d] -> frame[%2d] dist=%.4f  meshPos=%7.4f %7.4f %7.4f  framePos=%7.4f %7.4f %7.4f'
              % (b, best, bd ** 0.5, pos[b][0], pos[b][1], pos[b][2],
                 world[best][3][0], world[best][3][1], world[best][3][2]))


for nm in (sys.argv[1:] or ['player']):
    run(nm)
