#!/usr/bin/env python3
"""Sweep the skirt weighting knobs and report how wide the front drape ends up.

The front drape rides the midline, so its width is decided entirely by how the
skirt group is split between pelvis and the two thighs. This re-exports the mesh
for a few settings and skins the midline band on the CPU with the bone matrices
logged by the game, which is the same arithmetic the vertex shader does - no
game run needed per setting.

Usage:
    python build/sweep_skirt.py
"""
import os
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BLENDER = r"E:\Blender\blender.exe"
BLEND = os.path.join(os.path.expanduser("~"), "Downloads",
                     "主角_by_小峰峰哥l_840c1fdeefbcbc73baf1e54e13e4e3d0", "荧.blend")
TCM = os.path.join(ROOT, "data", "toonchar", "lumine_sk.tcm")

# x-component rows of pelvis / l_thigh / r_thigh for one idle frame, straight
# from the game's BONE[] log. Fixed for all settings so the numbers compare.
X = {1: (0.997, 0.079, -0.000, -0.077),
     16: (0.841, -0.146, 0.522, 0.113),
     20: (0.987, 0.065, -0.144, -0.060)}


def measure(path, ylo, yhi):
    """Width in x of the front drape's midline band after skinning."""
    d = open(path, "rb").read()
    _, nv, ns, nb = struct.unpack_from("<4I", d, 4)
    off = 4 + 16 + 24 + nb * 32 + ns * 36
    step = nv // 8000
    lo, hi, n = 9.0, -9.0, 0
    for j in range(8000):
        q = off + (j * step) * 64
        x, y, z = struct.unpack_from("<3f", d, q)
        if not (abs(x) < 0.04 and z > 0.14 and ylo < y < yhi):
            continue
        b = struct.unpack_from("<4B", d, q + 44)
        w = struct.unpack_from("<4f", d, q + 48)
        if any(b[k] not in X for k in range(4) if w[k] > 0.0):
            continue
        xo = sum(w[k] * (x * X[b[k]][0] + y * X[b[k]][1] + z * X[b[k]][2] + X[b[k]][3])
                 for k in range(4) if w[k] > 0.0)
        lo = min(lo, xo)
        hi = max(hi, xo)
        n += 1
    return n, hi - lo


def export(tag, cfg):
    env = os.environ.copy()
    env.update(cfg)
    r = subprocess.run([BLENDER, "-b", BLEND, "--python",
                        os.path.join(ROOT, "build", "export_lumine_sk.py")],
                       env=env, capture_output=True, text=True)
    if r.returncode != 0 or "done" not in r.stdout:
        print("  %-22s EXPORT FAILED" % tag)
        print(r.stdout[-800:])
        return None
    dst = os.path.join(ROOT, "data", "toonchar", "_sweep_%s.tcm" % tag)
    shutil.copy(TCM, dst)
    return dst


def main():
    cases = [
        ("smooth85", {"SKIRT_MIDZERO": "0", "SKIRT_SHARE": "0.85"}),
        ("smooth45", {"SKIRT_MIDZERO": "0", "SKIRT_SHARE": "0.45"}),
        ("mid0-85", {"SKIRT_MIDZERO": "1", "SKIRT_SHARE": "0.85"}),
        ("mid0-85-s20", {"SKIRT_MIDZERO": "1", "SKIRT_SHARE": "0.85", "SKIRT_SPLIT": "0.20"}),
    ]
    print("%-22s %-18s %-18s" % ("setting", "mid y.60-.72", "top y.72-.90"))
    for tag, cfg in cases:
        path = export(tag, cfg)
        if path is None:
            continue
        n1, w1 = measure(path, 0.60, 0.72)
        n2, w2 = measure(path, 0.72, 0.90)
        print("%-22s n=%2d w=%.3f      n=%2d w=%.3f" % (tag, n1, w1, n2, w2))
    print("\nrest widths: 0.077 (mid) 0.080 (top)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
