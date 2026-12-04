import os
import re

root = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\d3d"
pat = re.compile(r"openIm2D|closeIm2D|handleLostDevice|DeviceLost|Reset\(|lostDevice|resetDevice|d3ddevice\s*=|im2dvertbuf")
for f in ("d3ddevice.cpp", "d3d9.cpp", "d3d.cpp", "d3dimmed.cpp"):
    p = os.path.join(root, f)
    lines = open(p, "rb").read().decode("latin1").split("\n")
    for i, line in enumerate(lines, 1):
        if pat.search(line):
            print("%s:%d: %s" % (f, i, line.rstrip()[:160]))
