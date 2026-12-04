p = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\control\BeachNightlife.cpp"
d = open(p, "rb").read()
old = b'#include "Pools.h"\r\n'
assert d.count(old) == 1, d.count(old)
if b'#include "References.h"' not in d:
    d = d.replace(old, old + b'#include "References.h"\r\n')
    open(p, "wb").write(d)
    print("include added")
else:
    print("already present")
