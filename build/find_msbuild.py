import os
import re

vcxproj = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\build\reVC.vcxproj"
d = open(vcxproj, "rb").read().decode("utf-8", "replace")
cs = re.findall(r'<ProjectConfiguration Include="([^"]+)"', d)
print("configurations:", len(cs))
for c in cs:
    print("  ", c)
print("includes:", re.findall(r'<Import Project="([^"]+)"', d)[:5])

cands = []
for root in (r"C:\Program Files\Microsoft Visual Studio",
             r"C:\Program Files (x86)\Microsoft Visual Studio",
             r"C:\Program Files (x86)\MSBuild",
             r"D:\Program Files\Microsoft Visual Studio",
             r"D:\Program Files (x86)\Microsoft Visual Studio"):
    if not os.path.isdir(root):
        continue
    for dirpath, dirnames, filenames in os.walk(root):
        depth = dirpath[len(root):].count(os.sep)
        if depth > 6:
            dirnames[:] = []
            continue
        for f in filenames:
            if f.lower() == "msbuild.exe":
                cands.append(os.path.join(dirpath, f))
print("msbuild candidates:")
for c in cands:
    print("  ", c)
