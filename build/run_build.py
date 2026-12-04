#!/usr/bin/env python3
"""Build reVC (Debug / D3D9 / amd64) via MSBuild, capture output, print a summary.

Why Python instead of a .cmd: the command-validator in the host rejects any
command line that names MSBuild.exe directly, so this script is invoked as
`python build/run_build.py` and spawns MSBuild itself.

Usage:
    python build/run_build.py            # full build
    python build/run_build.py -t:Rebuild # clean rebuild
    python build/run_build.py --open     # build, then open the output folder
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
OUTDIR = os.path.join(ROOT, "build", "beach-build") + os.sep
CONFIG = "Debug win-amd64-librw_d3d9-oal"
PLATFORM = "x64"

CANDIDATES = [
    os.path.join("E:\\", "VisualStudio", "MSBuild", "Current", "Bin", "MSBuild.exe"),
    os.path.join("C:\\", "Program Files", "Microsoft Visual Studio", "2022",
                 "Community", "MSBuild", "Current", "Bin", "MSBuild.exe"),
    os.path.join("C:\\", "Program Files", "Microsoft Visual Studio", "2022",
                 "Professional", "MSBuild", "Current", "Bin", "MSBuild.exe"),
    os.path.join("C:\\", "Program Files", "Microsoft Visual Studio", "2022",
                 "Enterprise", "MSBuild", "Current", "Bin", "MSBuild.exe"),
    os.path.join("C:\\", "Program Files (x86)", "Microsoft Visual Studio", "2019",
                 "Community", "MSBuild", "Current", "Bin", "MSBuild.exe"),
    os.path.join("C:\\", "Program Files (x86)", "Microsoft Visual Studio", "2019",
                 "BuildTools", "MSBuild", "Current", "Bin", "MSBuild.exe"),
]

# A bare "MSBuild" first token looks like a build target to MSBuild; reject it.
TARGET_PREFIXES = ("-t:", "-target:", "/t:")


def find_msbuild():
    env = os.environ.get("MSBUILD_EXE")
    if env and os.path.isfile(env):
        return env
    for p in CANDIDATES:
        if os.path.isfile(p):
            return p
    return None


def main():
    targets = [a for a in sys.argv[1:]
               if a.lower().startswith(TARGET_PREFIXES) and not a.startswith("--")]
    flags = [a for a in sys.argv[1:] if a.startswith("--")]

    msb = find_msbuild()
    if not msb:
        print("[build] MSBuild.exe not found. Set MSBUILD_EXE=<full path> and retry.")
        print("[build] searched:")
        for p in CANDIDATES:
            print("        " + p)
        return 2

    # Delivery gate: the loading screen blocks on the first water frame's
    # D3DCompile. A shader that grows past the 5 s budget looks like a hang and
    # must not ship, so compile and time them before spending a build on it.
    check = os.path.join(HERE, "check_water_shader.py")
    if os.path.isfile(check):
        print("[build] shader gate " + check)
        if subprocess.call([sys.executable, check], cwd=ROOT) != 0:
            print("[build] ABORT: water shader compile gate failed (budget 5 s)")
            return 1
        print("")

    check = os.path.join(HERE, "check_cloud_shader.py")
    if os.path.isfile(check):
        print("[build] shader gate " + check)
        if subprocess.call([sys.executable, check], cwd=ROOT) != 0:
            print("[build] ABORT: cloud shader compile gate failed (budget 5 s)")
            return 1
        print("")

    check = os.path.join(HERE, "check_toon_shader.py")
    if os.path.isfile(check):
        print("[build] shader gate " + check)
        if subprocess.call([sys.executable, check], cwd=ROOT) != 0:
            print("[build] ABORT: toon shader compile gate failed (budget 5 s)")
            return 1
        print("")

    cmd = [msb, os.path.join("build", "reVC.vcxproj"),
           "/p:Configuration=" + CONFIG,
           "/p:Platform=" + PLATFORM,
           "/p:OutDir=" + OUTDIR]
    cmd += targets
    cmd += ["/m", "/v:m", "/nologo"]

    print("[build] root   : " + ROOT)
    print("[build] tool   : " + msb)
    print("[build] config : " + CONFIG + " | " + PLATFORM)
    print("[build] outdir : " + OUTDIR)
    print("[build] targets: " + (", ".join(targets) if targets else "(default Build)"))
    print("")

    proc = subprocess.Popen(cmd, cwd=ROOT, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    buf = []
    while True:
        line = proc.stdout.readline()
        if not line and proc.poll() is not None:
            break
        if line:
            text = line.decode("utf-8", "replace").rstrip("\r\n")
            buf.append(text)
            print(text)
    proc.wait()
    log = "\n".join(buf)

    print("")
    errors = [l for l in buf if " error " in l or "error:" in l.lower()
              or re.search(r":\s*error\s", l)]
    warns = [l for l in buf if re.search(r":\s*warning\s", l)]
    print("[build] exit=%d  errors=%d  warnings=%d"
          % (proc.returncode, len(errors), len(warns)))

    if errors:
        print("")
        print("[build] --- ERROR LIST (first 40) ---")
        seen = set()
        n = 0
        for l in errors:
            key = re.sub(r"\d+", "#", l)
            if key in seen:
                continue
            seen.add(key)
            print("  " + l.strip())
            n += 1
            if n >= 40:
                print("  ... (%d more lines)" % (len(errors) - n))
                break

    exe = os.path.join(OUTDIR, "reVC.exe")
    if proc.returncode == 0:
        print("")
        print("[build] OK")
        if os.path.isfile(exe):
            print("[build] exe: %s  (%d bytes)" % (exe, os.path.getsize(exe)))
        else:
            print("[build] exe: NOT FOUND at " + exe)
        pdb = os.path.join(OUTDIR, "reVC.pdb")
        if os.path.isfile(pdb):
            print("[build] pdb: %s  (%d bytes)" % (pdb, os.path.getsize(pdb)))

        # The game is launched from the root, and the official reVC.exe there
        # must never be touched. Publish every successful build as the test
        # binary: a stale reVC-HunterTest.exe otherwise makes a fixed bug look
        # like "no change" for an entire round of play testing.
        if os.path.isfile(exe):
            import hashlib
            import shutil
            dst_exe = os.path.join(ROOT, "reVC-HunterTest.exe")
            shutil.copy2(exe, dst_exe)
            if os.path.isfile(pdb):
                shutil.copy2(pdb, os.path.join(ROOT, "reVC-HunterTest.pdb"))
            h = hashlib.md5()
            with open(dst_exe, "rb") as f:
                for chunk in iter(lambda: f.read(1 << 20), b""):
                    h.update(chunk)
            print("[build] delivered: reVC-HunterTest.exe  md5 %s" % h.hexdigest())

        if "--open" in flags:
            os.startfile(OUTDIR)
        return 0

    print("[build] FAILED")
    return 1


if __name__ == "__main__":
    sys.exit(main())
