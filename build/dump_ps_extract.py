import re

SRC = r'D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\render\Water3D.cpp'

src = open(SRC, 'rb').read().decode('utf-8', 'replace')


def extract(name):
    m = re.search(r'static const char ' + name + r'\[\] =\r?\n(.*?);\r?\n', src, re.S)
    body = m.group(1)
    lits = re.findall(r'"((?:[^"\\]|\\.)*)"', body)
    raw = ''.join(lits)
    return raw.encode('latin-1', 'replace').decode('unicode_escape').encode('latin-1', 'replace')


ps = extract('WATER3D_PS')
text = ps.decode('latin-1')
lines = text.split('\n')
print('bytes', len(ps), 'lines', len(lines))
for i, line in enumerate(lines, 1):
    if i > len(lines) - 15 or i < 5:
        print('%4d: %s' % (i, line))
