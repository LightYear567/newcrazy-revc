# Verify the bind pose of a VC ped DFF.
#
#   python build/probe_bind.py player
#
# Two independent sources of truth are cross-checked here:
#   1. the 24 inverse bind matrices stored in the Skin plugin (0x116)
#   2. the bind world matrices obtained by composing the frame hierarchy (0x0E)
# If    bindWorld[i] * invBind[i] == identity   for every bone, then both the
# frame composition order (row-vector, child * parent) and the skin payload
# layout are correct, and the printed positions are the real bind pose.

import struct
import sys

IMG = r'D:/BaiduNetdiskDownload/GTAVC2COPY/GTAVC/models/gta3.img'

TAGS = {0: 'root', 1: 'pelvis', 2: 'spine', 3: 'spine1', 4: 'neck', 5: 'head',
        21: 'r_clavicle', 22: 'r_upperarm', 23: 'r_forearm', 24: 'r_hand', 25: 'r_finger',
        31: 'l_clavicle', 32: 'l_upperarm', 33: 'l_forearm', 34: 'l_hand', 35: 'l_finger',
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


def find_chunk(buf, tag, libid=0x0C02FFFF, minima=None):
    """Yield (offset, size) for every chunk whose header matches tag + libid."""
    pat = struct.pack('<I', libid)
    q = buf.find(pat)
    while q >= 0:
        if q >= 8:
            cid, cs = struct.unpack('<II', buf[q - 8:q])
            if cid == tag and 0 < cs < len(buf):
                yield (q - 8, cs)
        q = buf.find(pat, q + 1)


def mat_ident_err(A, B):
    """max |A*B - I| for two 4x4 row-major matrices, row-vector convention."""
    m = [[sum(A[r][k] * B[k][c] for k in range(4)) for c in range(4)] for r in range(4)]
    e = 0.0
    for r in range(4):
        for c in range(4):
            e = max(e, abs(m[r][c] - (1.0 if r == c else 0.0)))
    return e


def run(name):
    buf = load(name)
    print('=== %s.dff  bytes=%d ===' % (name, len(buf)))

    # ---------- frames ----------
    fl = None
    for p, s in find_chunk(buf, 0x0E):
        n = struct.unpack('<I', buf[p + 24:p + 28])[0]
        if 1 <= n <= 256 and p + 28 + n * 56 <= len(buf):
            fl = (p, n)
            break
    if not fl:
        print('no frame list')
        return
    p, n = fl
    frames = []
    fp = p + 28
    for i in range(n):
        v = struct.unpack('<12f2i', buf[fp:fp + 56])
        fp += 56
        frames.append((v[0:3], v[3:6], v[6:9], v[9:12], v[12]))

    world = [None] * n
    for i, (rr, uu, aa, pp, par) in enumerate(frames):
        L = ((rr[0], rr[1], rr[2], 0.0),
             (uu[0], uu[1], uu[2], 0.0),
             (aa[0], aa[1], aa[2], 0.0),
             (pp[0], pp[1], pp[2], 1.0))
        if par < 0:
            world[i] = L
        else:
            P = world[par]
            world[i] = tuple(tuple(sum(L[r][k] * P[k][c] for k in range(4)) for c in range(4))
                             for r in range(4))

    # ---------- HAnim node table (hierarchy-level 0x11E with node array) ----------
    order = []
    for p2, s2 in find_chunk(buf, 0x11E):
        if s2 < 16:
            continue
        ver, nodeid, nn = struct.unpack('<3I', buf[p2 + 12:p2 + 24])
        if 1 <= nn <= 128 and s2 >= 8 + nn * 12:
            print('hanim table at %d  ver=%d rootNode=%d nodes=%d' % (p2, ver, nodeid, nn))
            hp = p2 + 20
            for k in range(nn):
                nid, nidx, nfl = struct.unpack('<3I', buf[hp:hp + 12])
                hp += 12
                order.append((nidx, nid, nfl))
            break
    if not order:
        print('no hanim node table')

    # ---------- per-frame bone tags (frame plugin) ----------
    frame_tag = {}
    for p2, s2 in find_chunk(buf, 0x11E):
        if s2 != 12:
            continue
        # the payload is (version, boneTag, flags); map chunk order -> frame order
        pass
    # chunk order equals frame order for frame plugins, so read them in file order
    fp_tags = []
    for p2, s2 in sorted(find_chunk(buf, 0x11E)):
        if s2 == 12:
            _ver, tag, _fl2 = struct.unpack('<3I', buf[p2 + 12:p2 + 24])
            fp_tags.append(tag)
    print('frame-plugin tags (%d): %s' % (len(fp_tags),
          ', '.join(str(t) for t in fp_tags)))

    # ---------- skin ----------
    skin = None
    for p2, s2 in find_chunk(buf, 0x116):
        if s2 > 1000:
            skin = (p2, s2)
            break
    if not skin:
        print('no skin')
        return
    p2, s2 = skin
    sp = p2 + 12
    nb, nu, nw, pad = struct.unpack('<4B', buf[sp:sp + 4])
    print('skin at %d size=%d  numBones=%d used=%d numWeights=%d' % (p2, s2, nb, nu, nw))
    nvert = (s2 - 4 - nb * 68) // 20
    print('  implied nvert = %d' % nvert)
    q = sp + 4 + nvert * 4 + nvert * 16
    inv = []
    for b in range(nb):
        marker = struct.unpack('<I', buf[q:q + 4])[0]
        q += 4
        m = struct.unpack('<16f', buf[q:q + 64])
        q += 64
        inv.append((m, marker))

    print('--- bind check: bindWorld(frame) * invBind(skin) should be identity ---')
    worst = 0.0
    for b in range(nb):
        m, marker = inv[b]
        I = ((m[0], m[1], m[2], m[3]), (m[4], m[5], m[6], m[7]),
             (m[8], m[9], m[10], m[11]), (m[12], m[13], m[14], m[15]))
        print('  inv[%2d] marker=%#x  invBind_translation = %8.4f %8.4f %8.4f'
              % (b, marker, m[12], m[13], m[14]))

    # The bone order of the skin is the HAnim hierarchy order. Try every bone
    # frame and report which one makes the product closest to identity.
    print('--- best frame match per skin bone ---')
    for b in range(nb):
        m, _ = inv[b]
        I = ((m[0], m[1], m[2], m[3]), (m[4], m[5], m[6], m[7]),
             (m[8], m[9], m[10], m[11]), (m[12], m[13], m[14], m[15]))
        best, be = -1, 1e9
        for f in range(n):
            e = mat_ident_err(world[f], I)
            if e < be:
                be, best = e, f
        worst = max(worst, be)
        print('  skinBone[%2d] tag=%-11s  best frame[%2d]  err=%.5f  '
              'frameWorldPos=%7.4f %7.4f %7.4f'
              % (b, TAGS.get(fp_tags[best] if best < len(fp_tags) else -1, '?'),
                 best, be, world[best][3][0], world[best][3][1], world[best][3][2]))
    print('worst identity error = %.6f' % worst)


for nm in (sys.argv[1:] or ['player']):
    run(nm)
