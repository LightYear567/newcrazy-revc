#!/usr/bin/env python3
"""Run reVC-HunterTest.exe -toontest and inspect the captured frames.

-toontest is -watertest plus the toon gallery: the game loads save slot 0
directly (no frontend), teleports to the beach, places the gallery in front of
the camera, captures its own back buffer and exits. This script only spawns the
process and reads files; it never captures the desktop or injects input.

Usage:
    python build/run_toontest.py
"""
import glob
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EXE = os.path.join(ROOT, "reVC-HunterTest.exe")
LOG = os.path.join(ROOT, "reVC-watertest.log")
TOON_LOG = os.path.join(ROOT, "reVC-toon.log")
STDOUT_LOG = os.path.join(ROOT, "toontest-stdout.log")
TIMEOUT_S = 120


def read_new_lines(path, offset):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            f.seek(offset)
            data = f.read()
            return data.splitlines(), f.tell()
    except FileNotFoundError:
        return [], offset


def main():
    if not os.path.isfile(EXE):
        print("[toontest] missing " + EXE)
        return 2

    for pattern in ("watertest_*.png", "watertest_*.bmp"):
        for path in glob.glob(os.path.join(ROOT, pattern)):
            try:
                os.remove(path)
            except OSError:
                pass
    for path in (LOG, TOON_LOG, STDOUT_LOG):
        try:
            os.remove(path)
        except OSError:
            pass

    env = os.environ.copy()
    env["REVC_BEACH_WINDOW"] = "1"
    # Open beach, noon, look slightly down at the gallery on the sand.
    # TOON_POS="" runs from the save's spawn point instead.
    pos = os.environ.get("TOON_POS", "470,-1600,13")
    if pos:
        env["REVC_WATERTEST_POS"] = pos
    env["REVC_WATERTEST_FACE"] = os.environ.get("TOON_FACE", "90")
    env["REVC_WATERTEST_PITCH"] = os.environ.get("TOON_PITCH", "-10")
    env["REVC_WATERTEST_HOUR"] = os.environ.get("TOON_HOUR", "12")
    env["REVC_WATERTEST_WEATHER"] = os.environ.get("TOON_WEATHER", "sunny")
    env["REVC_TOON_DIST"] = os.environ.get("TOON_DIST", "25")
    env["REVC_TOON_SHIFT"] = os.environ.get("TOON_SHIFT", "4")
    # Optional test tuning, same globals as the Toon debug menu.
    for name in ("BANDS", "SOFT", "SHADOW", "TRACKSUN", "LIGHTYAW", "LIGHTPITCH",
                 "OUTLINE", "OUTLINEW", "GLASS", "WEAVE", "ROUGHBIAS", "ENV",
                 "ROWH", "ROWSP", "BALLSCALE"):
        value = os.environ.get("TOON_" + name)
        if value is not None:
            env["REVC_TOON_" + name] = value

    stdout = open(STDOUT_LOG, "wb")
    proc = subprocess.Popen([EXE, "-toontest"], cwd=ROOT, env=env,
                            stdout=stdout, stderr=subprocess.STDOUT)
    print("[toontest] pid=%d exe=%s" % (proc.pid, EXE), flush=True)

    started = time.monotonic()
    offset = 0
    toon_offset = 0
    timed_out = False
    all_lines = []
    toon_lines = []

    while True:
        elapsed = time.monotonic() - started
        lines, offset = read_new_lines(LOG, offset)
        all_lines.extend(lines)
        for line in lines:
            print("  " + line, flush=True)
        tlines, toon_offset = read_new_lines(TOON_LOG, toon_offset)
        toon_lines.extend(tlines)
        for line in tlines:
            print("  " + line, flush=True)

        code = proc.poll()
        if code is not None:
            print("[toontest] exit=%s after %.1fs" % (code, elapsed), flush=True)
            if code == 3:
                print("[toontest] note: exit=3 is the pre-existing Debug CRT shutdown assert", flush=True)
            break
        if elapsed > TIMEOUT_S:
            timed_out = True
            print("[toontest] timeout after %ds, terminating pid=%d" % (TIMEOUT_S, proc.pid), flush=True)
            proc.terminate()
            try:
                proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=10)
            break
        time.sleep(0.25)

    lines, offset = read_new_lines(LOG, offset)
    all_lines.extend(lines)
    tlines, toon_offset = read_new_lines(TOON_LOG, toon_offset)
    toon_lines.extend(tlines)
    for line in lines + tlines:
        print("  " + line, flush=True)
    stdout.close()

    shots = sorted(glob.glob(os.path.join(ROOT, "watertest_*.bmp")) +
                   glob.glob(os.path.join(ROOT, "watertest_*.png")))
    detected = any("DETECT_3S OK" in line for line in all_lines)
    placed = any("GALLERY" in line for line in toon_lines)
    print("[toontest] screenshots=%d detect_3s=%s gallery=%s timeout=%s"
          % (len(shots), detected, placed, timed_out), flush=True)
    for path in shots:
        print("  %s (%d bytes)" % (os.path.basename(path), os.path.getsize(path)), flush=True)

    ok = detected and placed and len(shots) >= 8 and not timed_out
    print("[toontest] RESULT %s" % ("OK" if ok else "FAILED"), flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
