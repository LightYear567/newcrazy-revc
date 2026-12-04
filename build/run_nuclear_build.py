#!/usr/bin/env python3
"""Build the nuclear-bomb branch into its own OutDir/TargetName.

Deliberately does NOT use run_build.py: that script publishes every build to
reVC-HunterTest.exe, which is the user's playtest binary. This wrapper writes
build/nuclear-build/reVC-NuclearTest.exe and never copies over anything in the
repo root.

Usage: python build/run_nuclear_build.py [-t:Rebuild] [--name=reVC-XXX]
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
OUTDIR = os.path.join(ROOT, "build", "nuclear-build") + os.sep
CONFIG = "Debug win-amd64-librw_d3d9-oal"
PLATFORM = "x64"
TARGETNAME = "reVC-NuclearTest"
MSBUILD = os.path.join("E:\\", "VisualStudio", "MSBuild", "Current", "Bin", "MSBuild.exe")

def main():
    global TARGETNAME
    for arg in sys.argv[1:]:
        if arg.startswith("--name="):
            TARGETNAME = arg.split("=", 1)[1]
    if not os.path.isfile(MSBUILD):
        print("[build] MSBuild not found at " + MSBUILD)
        return 2
    os.makedirs(OUTDIR, exist_ok=True)

    targets = [a for a in sys.argv[1:] if a.lower().startswith(("-t:", "-target:", "/t:"))]
    cmd = [MSBUILD, os.path.join("build", "reVC.vcxproj"),
           "/p:Configuration=" + CONFIG,
           "/p:Platform=" + PLATFORM,
           "/p:OutDir=" + OUTDIR,
           "/p:TargetName=" + TARGETNAME]
    cmd += targets
    cmd += ["/m", "/v:m", "/nologo"]

    print("[build] outdir : " + OUTDIR)
    print("[build] target : " + TARGETNAME)
    print("[build] config : " + CONFIG + " | " + PLATFORM)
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

    errors = [l for l in buf if re.search(r":\s*error\s|[Ee]rror\s+\w+:", l)]
    print("")
    print("[build] exit=%d errors=%d" % (proc.returncode, len(errors)))
    if errors:
        print("[build] --- FIRST ERRORS ---")
        seen = set()
        n = 0
        for l in errors:
            key = re.sub(r"\d+", "#", l)
            if key in seen:
                continue
            seen.add(key)
            print("  " + l.strip())
            n += 1
            if n >= 60:
                break
    exe = os.path.join(OUTDIR, TARGETNAME + ".exe")
    if proc.returncode == 0 and os.path.isfile(exe):
        print("[build] OK exe: %s (%d bytes)" % (exe, os.path.getsize(exe)))
        return 0
    return 1

if __name__ == "__main__":
    sys.exit(main())
