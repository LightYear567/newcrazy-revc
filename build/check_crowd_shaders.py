#!/usr/bin/env python3
"""Compile the crowd 3D HLSL offline and report any errors.

Crowd3D.cpp compiles its two shaders at runtime through d3dcompiler_47.dll. This
tool does the same thing from the command line so a broken shader is caught
before the game is ever launched. It pulls the HLSL straight out of the source
file, so it never goes stale.

    python build/check_crowd_shaders.py
"""
import ctypes
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC = os.path.join(ROOT, "src", "control", "Crowd3D.cpp")
TRAFFIC_SRC = os.path.join(ROOT, "src", "control", "Traffic3D.cpp")

# (variable name in the source, profile, friendly name)
TARGETS = [
    (SRC, "CROWD3D_VS_HLSL", "vs_3_0", "vertex"),
    (SRC, "CROWD3D_PS_HLSL", "ps_3_0", "pixel"),
    (TRAFFIC_SRC, "TRAFFIC_BODY_VS", "vs_3_0", "traffic body vertex"),
    (TRAFFIC_SRC, "TRAFFIC_BODY_PS", "ps_3_0", "traffic body pixel"),
    (TRAFFIC_SRC, "TRAFFIC_LIGHT_VS", "vs_3_0", "traffic light vertex"),
    (TRAFFIC_SRC, "TRAFFIC_LIGHT_PS", "ps_3_0", "traffic light pixel"),
]


def extract(srcfile, name):
    """Pull a C string-literal concatenation out of Crowd3D.cpp.

    Scan line by line instead of matching the whole initializer with a regex:
    an inline C++ comment containing a semicolon used to look like the end of
    the declaration and silently truncated the HLSL.
    """
    with open(srcfile, "rb") as f:
        text = f.read().decode("utf-8", "replace")
    start = text.find(name + "[]")
    if start < 0:
        return None
    parts = []
    for line in text[start:].splitlines():
        parts.extend(re.findall(r'"((?:[^"\\]|\\.)*)"', line))
        if re.search(r'"\s*;\s*$', line):
            break
    joined = "".join(parts)
    return joined.encode("latin-1", "backslashreplace").decode("unicode_escape")


class Blob(object):
    def __init__(self, ptr):
        self.ptr = ptr

    def pointer(self):
        vtbl = ctypes.cast(self.ptr, ctypes.POINTER(ctypes.c_void_p))[0]
        vt = ctypes.cast(vtbl, ctypes.POINTER(ctypes.c_void_p))
        fn = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vt[3])
        return fn(self.ptr)

    def size(self):
        vtbl = ctypes.cast(self.ptr, ctypes.POINTER(ctypes.c_void_p))[0]
        vt = ctypes.cast(vtbl, ctypes.POINTER(ctypes.c_void_p))
        fn = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vt[4])
        return fn(self.ptr)

    def text(self):
        return ctypes.string_at(self.pointer(), self.size())

    def release(self):
        vtbl = ctypes.cast(self.ptr, ctypes.POINTER(ctypes.c_void_p))[0]
        vt = ctypes.cast(vtbl, ctypes.POINTER(ctypes.c_void_p))
        ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vt[2])(self.ptr)


def main():
    dll = None
    for name in ("d3dcompiler_47.dll", "d3dcompiler_43.dll"):
        try:
            dll = ctypes.WinDLL(name)
            break
        except OSError:
            continue
    if dll is None:
        print("[shaders] no d3dcompiler DLL found")
        return 2

    compile_fn = dll.D3DCompile
    compile_fn.restype = ctypes.c_long
    compile_fn.argtypes = [
        ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p,
        ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
        ctypes.c_uint, ctypes.c_uint,
        ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_void_p),
    ]

    failed = 0
    for srcfile, name, profile, friendly in TARGETS:
        src = extract(srcfile, name)
        if src is None:
            print("[shaders] %s: not found in %s" % (name, srcfile))
            failed += 1
            continue
        data = src.encode("ascii", "backslashreplace")
        code = ctypes.c_void_p()
        errs = ctypes.c_void_p()
        hr = compile_fn(data, len(data), b"crowd", None, None,
                        b"main", profile.encode("ascii"), 0, 0,
                        ctypes.byref(code), ctypes.byref(errs))
        if hr < 0 or not code.value:
            print("[shaders] %s (%s): FAILED hr=0x%08x" % (friendly, profile, hr & 0xFFFFFFFF))
            if errs.value:
                print(Blob(errs.value).text().decode("ascii", "replace"))
            failed += 1
            continue
        blob = Blob(code.value)
        print("[shaders] %s (%s): OK, %d bytes of bytecode" % (friendly, profile, blob.size()))
        blob.release()

    print("")
    print("[shaders] %s" % ("FAILED" if failed else "all shaders compile"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
