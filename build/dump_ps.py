import re
src = open('src/render/Water3D.cpp', 'rb').read().decode('utf-8', 'replace')
m = re.search(r'static const char WATER3D_PS\[\] =\r?\n(.*?);\r?\n', src, re.S)
body = m.group(1)
lits = re.findall(r'"((?:[^"\\]|\\.)*)"', body)
raw = ''.join(lits)
raw = raw.replace('\\n', '\n').replace('\\t', '\t').replace('\\"', '"')
open('build/ps_debug.hlsl', 'w', encoding='ascii', errors='replace').write(raw)
lines = raw.splitlines()
for i, l in enumerate(lines, 1):
    print('%3d %s' % (i, l))
