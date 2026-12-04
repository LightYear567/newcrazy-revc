#!/usr/bin/env python3
"""Run one night canal repro batch and collect shots into build/water-ue/<tag>/."""
import glob, os, shutil, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "reVC-HunterTest.exe")
TAG = sys.argv[1]
ENV_EXTRA = dict(kv.split("=", 1) for kv in sys.argv[2:])

OUT = os.path.join(ROOT, "build", "water-ue", TAG)
os.makedirs(OUT, exist_ok=True)

for pat in ("watertest_*.bmp", "watertest_*.png"):
    for p in glob.glob(os.path.join(ROOT, pat)):
        os.remove(p)
for name in ("reVC-watertest.log", "reVC-water3d.log", "reVC-view.log", "watertest-stdout.log"):
    try: os.remove(os.path.join(ROOT, name))
    except FileNotFoundError: pass

env = os.environ.copy()
env["REVC_BEACH_WINDOW"] = "1"
env.update(ENV_EXTRA)

out = open(os.path.join(ROOT, "watertest-stdout.log"), "wb")
proc = subprocess.Popen([EXE, "-watertest"], cwd=ROOT, env=env, stdout=out, stderr=subprocess.STDOUT)
print("pid", proc.pid, flush=True)

deadline = time.monotonic() + 120
while proc.poll() is None and time.monotonic() < deadline:
    time.sleep(0.5)
if proc.poll() is None:
    print("timeout, killing", flush=True)
    proc.kill(); proc.wait(10)
out.close()

shots = sorted(glob.glob(os.path.join(ROOT, "watertest_*.bmp")))
try:
    from PIL import Image
except ImportError:
    Image = None
for p in shots:
    base = os.path.splitext(os.path.basename(p))[0]
    dst = os.path.join(OUT, base + ".png")
    if Image:
        Image.open(p).save(dst)
    else:
        shutil.copy(p, os.path.join(OUT, os.path.basename(p)))
    os.remove(p)
print("shots", len(shots), "->", OUT, flush=True)
for name in ("reVC-watertest.log", "reVC-water3d.log", "reVC-view.log"):
    src = os.path.join(ROOT, name)
    if os.path.exists(src):
        shutil.copy(src, os.path.join(OUT, name))
