"""Compile every Water3D shader with d3dcompiler_47 and enforce the load-time budget.

The loading screen blocks while the first water frame compiles its shaders. An
8 s compile looks like a hang, so a change that pushes any shader past
MAX_COMPILE_S is not deliverable, no matter how good it looks.
"""
import ctypes
import re
import sys
import time

SRC = r'D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\render\Water3D.cpp'
OUT = r'D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\build\water_shader_check2.txt'
MAX_COMPILE_S = 5.0

src = open(SRC, 'rb').read().decode('utf-8', 'replace')


def extract(name):
    m = re.search(r'static const char ' + name + r'\[\] =\r?\n(.*?);\r?\n', src, re.S)
    if not m:
        return None
    body = m.group(1)
    lits = re.findall(r'"((?:[^"\\]|\\.)*)"', body)
    raw = ''.join(lits)
    return raw.encode('latin-1', 'replace').decode('unicode_escape').encode('latin-1', 'replace')


shaders = [
    ('VS', 'WATER3D_VS', b'vs_3_0'),
    ('PS', 'WATER3D_PS', b'ps_3_0'),
    ('SKY_VS', 'WATER3D_SKY_VS', b'vs_3_0'),
    ('SKY_PS', 'WATER3D_SKY_PS', b'ps_3_0'),
]

d3d = ctypes.WinDLL('d3dcompiler_47.dll')
D3DCompile = d3d.D3DCompile
D3DCompile.restype = ctypes.c_long
D3DCompile.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p,
                       ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                       ctypes.c_uint, ctypes.c_uint, ctypes.POINTER(ctypes.c_void_p),
                       ctypes.POINTER(ctypes.c_void_p)]

REL = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)


def blob_parts(blob):
    vt = ctypes.cast(blob, ctypes.POINTER(ctypes.c_void_p))[0]
    tbl = ctypes.cast(vt, ctypes.POINTER(ctypes.c_void_p))
    getptr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(tbl[3])
    getsize = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(tbl[4])
    release = REL(tbl[2])
    n = getsize(blob)
    data = ctypes.string_at(getptr(blob), n) if n else b''
    release(blob)
    return data


lines = []
ok = True
for label, name, target in shaders:
    text = extract(name)
    if text is None:
        lines.append('%s FAIL missing source %s' % (label, name))
        ok = False
        continue
    code = ctypes.c_void_p()
    errs = ctypes.c_void_p()
    t0 = time.perf_counter()
    hr = D3DCompile(text, len(text), b'water3d', None, None, b'main', target, 0, 0,
                    ctypes.byref(code), ctypes.byref(errs))
    dt = time.perf_counter() - t0
    msg = b''
    if errs:
        msg = blob_parts(errs)
    good = hr >= 0 and bool(code)
    if code:
        blob_parts(code)  # releases it
    if not good or dt > MAX_COMPILE_S:
        ok = False
    lines.append('%s %s %s hr=0x%08X bytes=%d time=%.2fs %s'
                 % (label, target.decode(), 'OK' if good else 'FAIL', hr & 0xFFFFFFFF,
                    len(text), dt, msg.decode('latin-1', 'replace').strip()))

lines.append('budget %.1fs per shader: %s' % (MAX_COMPILE_S, 'PASS' if ok else 'FAIL'))
open(OUT, 'w', encoding='ascii', errors='replace', newline='\n').write('\n'.join(lines) + '\n')
print('\n'.join(lines))
sys.exit(0 if ok else 1)
