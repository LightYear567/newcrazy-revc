#!/usr/bin/env python3
"""Run reVC-HunterTest.exe -watertest and poll logs without touching the UI.

The game itself loads save slot 1, enables player fly, captures its own back
buffer and exits. This script only spawns the process and reads files; it never
captures the desktop, injects input or sends window messages.

Usage:
    python build/run_watertest.py
"""
import glob
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EXE = os.path.join(ROOT, os.environ.get("REVC_TEST_EXE", "reVC-HunterTest.exe"))
LOG = os.path.join(ROOT, "reVC-watertest.log")
STDOUT_LOG = os.path.join(ROOT, "watertest-stdout.log")
TIMEOUT_S = 120
CHECK_AT_S = 3.0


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
        print("[watertest] missing " + EXE)
        return 2

    for pattern in ("watertest_*.png", "watertest_*.bmp"):
        for path in glob.glob(os.path.join(ROOT, pattern)):
            try:
                os.remove(path)
            except OSError:
                pass
    for path in (LOG, STDOUT_LOG):
        try:
            os.remove(path)
        except OSError:
            pass

    env = os.environ.copy()
    env["REVC_BEACH_WINDOW"] = "1"

    stdout = open(STDOUT_LOG, "wb")
    proc = subprocess.Popen(
        [EXE, "-watertest"],
        cwd=ROOT,
        env=env,
        stdout=stdout,
        stderr=subprocess.STDOUT,
    )
    print("[watertest] pid=%d exe=%s" % (proc.pid, EXE), flush=True)

    started = time.monotonic()
    offset = 0
    checked_3s = False
    timed_out = False
    all_lines = []

    while True:
        elapsed = time.monotonic() - started
        if not checked_3s and elapsed >= CHECK_AT_S:
            checked_3s = True
            print("[watertest] 3s check: alive=%s" % (proc.poll() is None), flush=True)

        lines, offset = read_new_lines(LOG, offset)
        all_lines.extend(lines)
        for line in lines:
            print("  " + line, flush=True)

        code = proc.poll()
        if code is not None:
            print("[watertest] exit=%s after %.1fs" % (code, elapsed), flush=True)
            if code == 3:
                print("[watertest] note: exit=3 is the pre-existing Debug CRT shutdown assert; "
                      "check DETECT_3S OK and the screenshots", flush=True)
            break

        if elapsed > TIMEOUT_S:
            timed_out = True
            print("[watertest] timeout after %ds, terminating pid=%d" % (TIMEOUT_S, proc.pid), flush=True)
            proc.terminate()
            try:
                proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=10)
            break

        time.sleep(0.25)

    # Drain anything written just before exit.
    lines, offset = read_new_lines(LOG, offset)
    all_lines.extend(lines)
    for line in lines:
        print("  " + line, flush=True)

    stdout.close()

    shots = sorted(glob.glob(os.path.join(ROOT, "watertest_*.bmp")) +
                   glob.glob(os.path.join(ROOT, "watertest_*.png")))
    detected = any("DETECT_3S OK" in line for line in all_lines)
    print("[watertest] screenshots=%d detect_3s=%s timeout=%s"
          % (len(shots), detected, timed_out), flush=True)
    for path in shots:
        print("  %s (%d bytes)" % (os.path.basename(path), os.path.getsize(path)), flush=True)

    ok = detected and len(shots) >= 8 and not timed_out
    print("[watertest] RESULT %s" % ("OK" if ok else "FAILED"), flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
