#!/usr/bin/env python3
"""Run reVC-HunterTest.exe -chartest and inspect the captured frames.

-chartest is -watertest plus the toon character: the game loads save slot 0
directly (no frontend), teleports to the beach, drops the character in front of
the camera, captures its own back buffer and exits. This script only spawns the
process and reads files; it never captures the desktop or injects input.

Usage:
    python build/run_chartest.py
Environment:
    CHAR_POS, CHAR_FACE, CHAR_PITCH, CHAR_HOUR, CHAR_WEATHER, CHAR_DIST,
    CHAR_SCALE, CHAR_OUTLINE, CHAR_OUTLINEW, CHAR_SOFT, CHAR_AMBIENT,
    CHAR_RIM, CHAR_RIMPOW, CHAR_SPEC, CHAR_SPECPOW, CHAR_FACE, CHAR_FACESOFT,
    CHAR_YAW, CHAR_BLOB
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
CHAR_LOG = os.path.join(ROOT, "reVC-toonchar.log")
STDOUT_LOG = os.path.join(ROOT, "chartest-stdout.log")
TIMEOUT_S = 150

TUNE_KEYS = ("OUTLINE", "OUTLINEW", "SOFT", "BANDS", "AMBIENT", "RIM", "RIMPOW",
             "SPEC", "SPECPOW", "FACE", "FACESOFT", "SCALE", "YAW", "BLOB", "HULL",
             "TRACKSUN", "LIGHTYAW", "LIGHTPITCH", "DECALPUSH", "DECALSTEP",
             "ONLY", "KEY", "HAIRTINT", "FACETINT", "NIGHT", "HAIRMETAL",
             "HAIRMETALPOW", "LOCK", "FOLLOW", "WALK", "NORIG", "TOGGLE")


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
        print("[chartest] missing " + EXE)
        return 2

    for pattern in ("watertest_*.png", "watertest_*.bmp"):
        for path in glob.glob(os.path.join(ROOT, pattern)):
            try:
                os.remove(path)
            except OSError:
                pass
    for path in (LOG, CHAR_LOG, STDOUT_LOG):
        try:
            os.remove(path)
        except OSError:
            pass

    env = os.environ.copy()
    env["REVC_BEACH_WINDOW"] = "1"
    pos = os.environ.get("CHAR_POS", "470,-1600,12")
    if pos:
        env["REVC_WATERTEST_POS"] = pos
    env["REVC_WATERTEST_FACE"] = os.environ.get("CHAR_FACE", "90")
    env["REVC_WATERTEST_PITCH"] = os.environ.get("CHAR_PITCH", "-18")
    env["REVC_WATERTEST_HOUR"] = os.environ.get("CHAR_HOUR", "12")
    env["REVC_WATERTEST_WEATHER"] = os.environ.get("CHAR_WEATHER", "sunny")
    env["REVC_CHAR_DIST"] = os.environ.get("CHAR_DIST", "4.0")
    env["REVC_CHAR_SHIFT"] = os.environ.get("CHAR_SHIFT", "1.5")
    for name in TUNE_KEYS:
        value = os.environ.get("CHAR_" + name)
        if value is not None:
            env["REVC_CHAR_" + name] = value

    stdout = open(STDOUT_LOG, "wb")
    proc = subprocess.Popen([EXE, "-chartest"], cwd=ROOT, env=env,
                            stdout=stdout, stderr=subprocess.STDOUT)
    print("[chartest] pid=%d exe=%s" % (proc.pid, EXE), flush=True)

    started = time.monotonic()
    offset = 0
    char_offset = 0
    timed_out = False
    all_lines = []
    char_lines = []

    while True:
        elapsed = time.monotonic() - started
        lines, offset = read_new_lines(LOG, offset)
        all_lines.extend(lines)
        for line in lines:
            print("  " + line, flush=True)
        clines, char_offset = read_new_lines(CHAR_LOG, char_offset)
        char_lines.extend(clines)
        for line in clines:
            print("  " + line, flush=True)

        code = proc.poll()
        if code is not None:
            print("[chartest] exit=%s after %.1fs" % (code, elapsed), flush=True)
            if code == 3:
                print("[chartest] note: exit=3 is the pre-existing Debug CRT shutdown assert", flush=True)
            break
        if elapsed > TIMEOUT_S:
            timed_out = True
            print("[chartest] timeout after %ds, terminating pid=%d" % (TIMEOUT_S, proc.pid), flush=True)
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
    clines, char_offset = read_new_lines(CHAR_LOG, char_offset)
    char_lines.extend(clines)
    for line in lines + clines:
        print("  " + line, flush=True)
    stdout.close()

    shots = sorted(glob.glob(os.path.join(ROOT, "watertest_*.bmp")) +
                   glob.glob(os.path.join(ROOT, "watertest_*.png")))
    detected = any("DETECT_3S OK" in line for line in all_lines)
    placed = any("PLACE" in line for line in char_lines)
    loaded = any("mesh " in line for line in char_lines)
    print("[chartest] screenshots=%d detect_3s=%s loaded=%s placed=%s timeout=%s"
          % (len(shots), detected, loaded, placed, timed_out), flush=True)
    for path in shots:
        print("  %s (%d bytes)" % (os.path.basename(path), os.path.getsize(path)), flush=True)

    ok = detected and placed and len(shots) >= 8 and not timed_out
    print("[chartest] RESULT %s" % ("OK" if ok else "FAILED"), flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
