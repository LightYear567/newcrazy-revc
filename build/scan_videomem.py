import os
import re

root = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\d3d"
pat = re.compile(r"releaseVideoMemory|restoreVideoMemory|addDynamicVB|restoreDynamicVB|dynVBs|dynamicVB")
for f in sorted(os.listdir(root)):
    if not f.endswith((".cpp", ".h")):
        continue
    p = os.path.join(root, f)
    lines = open(p, "rb").read().decode("latin1").split("\n")
    for i, line in enumerate(lines, 1):
        if pat.search(line):
            print("%s:%d: %s" % (f, i, line.rstrip()[:170]))
