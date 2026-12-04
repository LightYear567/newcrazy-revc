import struct

IMG = r'D:/BaiduNetdiskDownload/GTAVC2COPY/GTAVC/models/gta3.img'
TARGETS = ['hfybe','hfobe','hmybe','hmobe','bfybe','bmybe','bfobe','bmobe',
           'wfybe','wmybe','wfobe','wmobe']

data = open(IMG, 'rb').read()
dirdata = open(IMG.replace('.img', '.dir'), 'rb').read()
entries = {}
for off in range(0, len(dirdata) - 31, 32):
    raw = dirdata[off:off+32]
    offset, size = struct.unpack('<II', raw[:8])
    name = raw[8:32].split(b'\0')[0].decode('latin1').lower()
    if name:
        entries[name] = (offset*2048, size*2048)

def chunks(buf, start, end):
    pos = start
    while pos + 12 <= end:
        typ, size, ver = struct.unpack('<III', buf[pos:pos+12])
        yield typ, size, ver, pos+12
        pos += 12 + size

def find_chunk(buf, start, end, want):
    for c in chunks(buf, start, end):
        if c[0] == want:
            return c
    return None

for t in TARGETS:
    key = t + '.dff'
    if key not in entries:
        print(t, 'MISSING'); continue
    off, size = entries[key]
    buf = data[off:off+size]
    clump = find_chunk(buf, 0, len(buf), 0x10)
    if not clump:
        print(t, 'NO CLUMP'); continue
    _, csize, _, cpos = clump
    # skip struct, find framelist then geometrylist in sequence
    pos = cpos
    st = find_chunk(buf, pos, cpos+csize, 0x01)
    pos = st[3] + st[1]
    fl = find_chunk(buf, pos, cpos+csize, 0x0E)
    pos = fl[3] + fl[1]
    gl = find_chunk(buf, pos, cpos+csize, 0x1A)
    print(t, 'clump ok', 'geomlist size', gl[1])
    # geometry list payload: struct, then geometry chunks
    gpos = gl[3]
    gst = find_chunk(buf, gpos, gpos+gl[1], 0x01)
    numgeoms = struct.unpack('<I', buf[gst[3]:gst[3]+4])[0]
    geo_pos = gst[3] + gst[1]
    print('  numgeoms', numgeoms)
    for gi in range(numgeoms):
        ge = find_chunk(buf, geo_pos, gpos+gl[1], 0x0F)
        if not ge:
            print('  geom missing'); break
        gtyp, gsize, gver, gp = ge
        gstruct = find_chunk(buf, gp, gp+gsize, 0x01)
        flags, ntri, nvert, nmorph = struct.unpack('<IIII', buf[gstruct[3]:gstruct[3]+16])
        p = gstruct[3] + gstruct[1]
        if gver < 0x34000:
            p += 12  # surface properties
        if flags & 0x08:  # prelit
            p += 4*nvert
        ntex = (flags >> 16) & 0xFF
        p += 8*nvert*ntex
        p += 8*ntri
        # morph targets
        for mi in range(nmorph):
            bs = struct.unpack('<4f', buf[p:p+16]); p += 16
            hv, hn = struct.unpack('<II', buf[p:p+8]); p += 8
            if hv: p += 12*nvert
            if hn: p += 12*nvert
        # material list
        ml = find_chunk(buf, p, gp+gsize, 0x08)
        mats = []
        if ml:
            mp = ml[3]
            mst = find_chunk(buf, mp, mp+ml[1], 0x01)
            nummat = struct.unpack('<I', buf[mst[3]:mst[3]+4])[0]
            mp = mst[3] + mst[1]
            for m in range(nummat):
                mc = find_chunk(buf, mp, ml[3]+ml[1], 0x07)
                if not mc: break
                tex = find_chunk(buf, mc[3], mc[3]+mc[1], 0x06)
                if tex:
                    en = buf[tex[3]:tex[3]+32].split(b'\0')[0].decode('latin1')
                    an = buf[tex[3]+32:tex[3]+64].split(b'\0')[0].decode('latin1')
                    mats.append((en, an))
                mp = mc[3] + mc[1]
        skin = find_chunk(buf, p, gp+gsize, 0x16)
        print(f'  geom {gi}: flags={flags:#x} tris={ntri} verts={nvert} morph={nmorph} mats={len(mats)} skin={bool(skin)} textures={mats}')
        geo_pos = gp + gsize
