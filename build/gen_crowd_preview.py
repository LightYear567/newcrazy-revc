import re, math
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from mpl_toolkits.mplot3d.art3d import Poly3DCollection

SRC = r'D:/BaiduNetdiskDownload/GTAVC2COPY/GTAVC/src/control/BeachNightlife.cpp'
src = open(SRC).read()

start = src.index('WriteCrowdFigure(int32 index')
end = src.index('#undef CROWD_VERT', start)
body = src[start:end]
sun = body.index('if(rec.role == CROWD_SUNBATHE)')
els = body.index('}else{', sun)
blocks = {'lying': body[sun:els], 'standing': body[els:]}

m = re.search(r'aCrowdFigureTris\[(\d+)\]\[3\] = \{(.*?)\};', src, re.S)
tris = [(int(a), int(b), int(c)) for a, b, c in re.findall(r'\{\s*(\d+),\s*(\d+),\s*(\d+)\s*\}', m.group(2))]

COL = {
    'body': (0.35, 0.55, 0.90),
    'skin': (0.90, 0.72, 0.55),
    'bottom': (0.15, 0.20, 0.45),
    'hair': (0.16, 0.12, 0.09),
    'towel': (0.95, 0.75, 0.15),
}
VARS = {'armSwingL': 0.0, 'armSwingR': 0.0, 'ankleZ': 0.15, 'armOut': 0.0}

def verts_of(block):
    out = {}
    for k, args, col in re.findall(r'CROWD_VERT\((\d+),\s*(.*?),\s*(body|skin|bottom|hair|towel)\);', block):
        parts = [p.strip() for p in args.split(',')]
        vals = []
        for p in parts:
            p = p.replace('f', '')
            p = re.sub(r'\b([a-zA-Z_]\w*)\b', lambda mm: str(VARS.get(mm.group(1), mm.group(1))), p)
            vals.append(float(eval(p)))
        out[int(k)] = (vals, COL[col])
    return out

fig = plt.figure(figsize=(13, 9), dpi=110)

def draw(ax, verts, title, elev, azim):
    polys, cols = [], []
    for t in tris:
        pts = []
        for i in t:
            if i not in verts:
                pts = None
                break
            pts.append(verts[i][0])
        if pts:
            polys.append(pts)
            cols.append(verts[t[0]][1])
    pc = Poly3DCollection(polys, facecolors=cols, edgecolors=(0, 0, 0, 0.25), linewidths=0.4)
    ax.add_collection3d(pc)
    allp = [p for v in verts.values() for p in [v[0]]]
    xs = [p[0] for p in allp]; ys = [p[1] for p in allp]; zs = [p[2] for p in allp]
    ax.set_xlim(min(xs) - 0.3, max(xs) + 0.3)
    ax.set_ylim(min(ys) - 0.3, max(ys) + 0.3)
    ax.set_zlim(0, 1.9 if 'standing' in title else 1.2)
    ax.set_box_aspect((max(xs)-min(xs)+0.6, max(ys)-min(ys)+0.6, 1.9 if 'standing' in title else 1.2))
    ax.view_init(elev=elev, azim=azim)
    ax.set_title(title)
    ax.set_axis_off()

ax1 = fig.add_subplot(1, 3, 1, projection='3d')
draw(ax1, verts_of(blocks['standing']), 'standing (front)', 5, 90)
ax2 = fig.add_subplot(1, 3, 2, projection='3d')
draw(ax2, verts_of(blocks['standing']), 'standing (side)', 10, 0)
ax3 = fig.add_subplot(1, 3, 3, projection='3d')
draw(ax3, verts_of(blocks['lying']), 'lying (top)', 70, 90)
plt.tight_layout()
out = r'D:/BaiduNetdiskDownload/GTAVC2COPY/GTAVC/build/crowd_figure_preview2.png'
plt.savefig(out, bbox_inches='tight')
print('wrote', out)
