# List the animation sequences and per-channel order inside a GTA VC IFP.
#
#   python build/probe_ifp.py            # names + channel order of the first sequence
#   python build/probe_ifp.py idle       # dump one sequence's channel names in order
#
# VC IFP layout (little endian):
#   ANPK > INFO > [uint32 numAnims][char name[24] ...]
#        > ANIM* > NAME(24B) + KFRM(int32 frames) + per-bone KKEY blocks
#   KKEY: uint32 type, uint32 time, then rotation keys (if type&1) and
#         position keys (if type&2). Keys are quaternion(4f) or vector(3f).
#
# Bone order in the KKEY stream is the channel order, and that is the order the
# DFF hierarchy must use: VC DFFs carry no frame names at all.

import struct
import sys

IFP = r'D:/BaiduNetdiskDownload/GTAVC2COPY/GTAVC/anim/ped.ifp'


def read_chunks(buf, start, end):
    p = start
    while p + 12 <= end:
        typ, size, ver = struct.unpack('<III', buf[p:p+12])
        yield typ, size, ver, p, p+12
        p += 12 + size


def fourcc(t):
    return struct.pack('<I', t).decode('latin1')


def main():
    buf = open(IFP, 'rb').read()
    anims = []
    for typ, size, ver, hp, dp in read_chunks(buf, 0, len(buf)):
        if fourcc(typ) != 'ANPK':
            print('top chunk', fourcc(typ), size)
            continue
        for t2, s2, v2, h2, d2 in read_chunks(buf, dp, dp+size):
            if fourcc(t2) == 'INFO':
                n = struct.unpack('<I', buf[d2:d2+4])[0]
                print('INFO anims=%d' % n)
            elif fourcc(t2) == 'ANIM':
                name = buf[d2:d2+24].split(b'\0')[0].decode('latin1')
                # KFRM follows NAME
                kfrm = struct.unpack('<I', buf[d2+24+12:d2+24+16])[0]
                chans = []
                p = d2 + 24 + 16
                end = d2 + s2
                while p + 12 <= end:
                    kt, ks, kv = struct.unpack('<III', buf[p:p+12])
                    if fourcc(kt) != 'KKEY':
                        break
                    kd = p + 12
                    typ_, time_ = struct.unpack('<2I', buf[kd:kd+8])
                    q = kd + 8
                    if typ_ & 1:
                        nk = struct.unpack('<I', buf[q:q+4])[0]
                        q += 4 + 16*nk
                    if typ_ & 2:
                        nk = struct.unpack('<I', buf[q:q+4])[0]
                        q += 4 + 12*nk
                    chans.append((typ_, ks))
                    p += 12 + ks
                anims.append((name, kfrm, chans))

    print('sequences=%d' % len(anims))
    for name, kfrm, chans in anims[:12]:
        print('  %-24s frames=%-4d channels=%d' % (name, kfrm, len(chans)))

    want = sys.argv[1] if len(sys.argv) > 1 else None
    for name, kfrm, chans in anims:
        if want and want.lower() not in name.lower():
            continue
        print('\n--- %s frames=%d channels=%d' % (name, kfrm, len(chans)))
        for i, (typ_, ks) in enumerate(chans):
            print('  chan[%2d] type=%d bytes=%d' % (i, typ_, ks))
        break


main()
