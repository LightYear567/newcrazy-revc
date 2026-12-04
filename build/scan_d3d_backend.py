import os
import re

root = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\d3d"
print("files:", sorted(os.listdir(root)))
for f in ("d3dimmed.cpp", "d3d.cpp", "d3ddevice.cpp"):
    p = os.path.join(root, f)
    if not os.path.exists(p):
        print("missing", p)
        continue
    lines = open(p, "rb").read().decode("latin1").split("\n")
    for i, line in enumerate(lines, 1):
        if re.search(r"lockVertices|im2DRenderPrimitive|im2dvertbuf", line):
            print("%s:%d: %s" % (f, i, line.strip()))
