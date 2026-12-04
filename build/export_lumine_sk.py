# 荧 · 骨骼迁移导出（MMD 312 骨 → VC 玩家 24 骨）
#
#   "E:\Blender\blender.exe" -b "<荧.blend>" --python build\export_lumine_sk.py
#
# 产出 data/toonchar/lumine_sk.tcm（TCM2）+ lumine_sk_rig.json（映射报告）
#
# ---- 从 player.dff 反解出来的事实（别再猜了）--------------------------------
#   * VC 玩家骨架 = 24 根骨，顺序由几何体上 HAnim PLG(0x11E) 的 node 表决定，
#     同时也是 Skin PLG(0x116) 的骨序号，两者一致：
#       0 root(0) 1 pelvis(1) 2 spine(2) 3 spine1(3) 4 neck(4) 5 head(5)
#       6 l_clav(31) 7 l_uparm(32) 8 l_forearm(33) 9 l_hand(34) 10 l_finger(35)
#       11 r_clav(21) 12 r_uparm(22) 13 r_forearm(23) 14 r_hand(24) 15 r_finger(25)
#       16 l_thigh(41) 17 l_calf(42) 18 l_foot(43) 19 l_toe(2000)
#       20 r_thigh(51) 21 r_calf(52) 22 r_foot(53) 23 r_toe(2001)
#     括号里是 boneTag，也就是 IFP 通道和 hier->nodeInfo[].id 的键。
#   * 绑定姿势（网格空间，= DFF 对象空间）：Y 朝上、+Z 朝前、**+X 是她自己的左边**，
#     骨盆在原点，脚底在 y=-0.982，头骨在 y=+0.662，双手在 x=±0.85（T-pose）。
#     Skin 里的 24 个逆绑定矩阵求逆后与帧层级算出来的世界矩阵逐个吻合（误差 0），
#     所以这就是权威坐标。校验脚本：build/probe_bindinv.py
#   * 所以导出用的坐标变换是 (bx, bz, -by)：Blender +Z(上) → +Y，
#     Blender -Y(她的正面) → +Z，Blender +X(她的左侧) → +X。
#
# ---- 动画怎么做 ---------------------------------------------------------
#   不做「烘进网格」的重定向：那会把她的身体拉成 VC 的 1.78m 真人比例，
#   头和帽子相对变小，等于推翻已经验收的模型效果。这里改走「只取世界旋转」：
#   运行时对每根骨取 VC 的蒙皮矩阵 S = invBind_vc * hier->matrices[k] * invAtomic，
#   丢掉落板（只用它的 3x3 旋转），再把她的骨位置按父子链推过去：
#
#       pPath[i] = parent<0 ? p[i] + trans(S[i]) : p[i] * S'[parent]
#       S'[i]    = (rot3(S[i]),  pPath[i] - p[i] * rot3(S[i]))
#
#   绑定姿势下 S=I ⇒ S'=I（零位移、零旋转）；动画时她的骨绕着**自己的关节**
#   按 VC 的世界旋转转，肢体长度和身高完全不变。所以这里只要骨位置和父表，
#   不需要逆绑定矩阵。
#
# ---- 权重 ---------------------------------------------------------------
#   权重不是重新算的：把 MMD 那套手绘权重按「MMD 骨 → VC 骨」映射求和，
#   画得很好的裙子/头发过渡因此原样保留。

import bpy
import json
import math
import os
import struct
from collections import defaultdict
from mathutils import Matrix, Vector

ROOT = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
OUTDIR = os.path.join(ROOT, "data", "toonchar")
MESH_OBJ = "AAAA"
ARM_OBJ = "AAA"

# 1.0 = 保持她在 blend 里的原始尺寸。屏幕上多大由 ToonCharTuning.scale 决定，
# 和已经验收的静态版 lumine.tcm 用同一个尺度，视觉上才不会突然变巨人。
SCALE = 1.0
MAX_INF = 4
# 裙/飘带在左右大腿之间的过渡半宽（米）。中线两侧这片范围内平滑混合，
# 超过它就完全交给同侧大腿。0.20 覆盖了前半片裙子：垂带正中间 100% 骨盆、
# 裙侧仍然 100% 跟腿，实测中线窄带宽度 0.080 对静止的 0.077（原来 0.169）。
SKIRT_SPLIT = float(os.environ.get("SKIRT_SPLIT", "0.20"))
# 中线附近的大腿占比还要再乘一次斜坡：垂带正中间完全跟骨盆（跟静止姿势一致），
# 越往两侧越跟同侧大腿，这样跑动时裙侧仍然摆、正面却不会被拽开。
SKIRT_MIDZERO = os.environ.get("SKIRT_MIDZERO", "1") != "0"
SKIRT_SHARE = float(os.environ.get("SKIRT_SHARE", "0.85"))

# VC 骨架：下标、父骨下标、boneTag(=IFP 通道键)、MMD 关节名（取它的 head 当关节位置）
VC_BONES = [
    ("Root",      0,     -1, None),
    ("Pelvis",     1,    0, "下半身"),
    ("Spine",      2,    1, "上半身"),
    ("Spine1",     3,    2, "上半身2"),
    ("Neck",       4,    3, "首"),
    ("Head",       5,    4, "頭"),
    ("LClavicle", 31,    3, "肩.L"),
    ("LUpperArm", 32,    6, "腕.L"),
    ("LForearm",  33,    7, "ひじ.L"),
    ("LHand",     34,    8, "手首.L"),
    ("LFinger",   35,    9, "中指１.L"),
    ("RClavicle", 21,    3, "肩.R"),
    ("RUpperArm", 22,   11, "腕.R"),
    ("RForearm",  23,   12, "ひじ.R"),
    ("RHand",     24,   13, "手首.R"),
    ("RFinger",   25,   14, "中指１.R"),
    ("LThigh",    41,    1, "足.L"),
    ("LCalf",     42,   16, "ひざ.L"),
    ("LFoot",     43,   17, "足首.L"),
    ("LToe",    2000,   18, "つま先.L"),
    ("RThigh",    51,    1, "足.R"),
    ("RCalf",     52,   20, "ひざ.R"),
    ("RFoot",     53,   21, "足首.R"),
    ("RToe",    2001,   22, "つま先.R"),
]
NB = len(VC_BONES)

# 材质表与色号沿用 export_lumine.py
TWO_SIDED = {"飘带", "元素+"}
DECAL = {"颜2", "白目", "眉", "二重", "睫", "口", "齿", "星目", "目"}
MATS = {
    "颜":      (2, 3, 0.880, 0.05, 0.10, 0.35),
    "颜2":     (2, 4, 1.000, 0.00, 0.00, 0.0),
    "白目":    (2, 4, 1.000, 0.00, 0.00, 0.0),
    "眉":      (2, 4, 1.000, 0.00, 0.00, 0.0),
    "二重":    (2, 4, 1.000, 0.00, 0.00, 0.0),
    "睫":      (2, 4, 1.000, 0.00, 0.00, 0.0),
    "口":      (2, 4, 1.000, 0.00, 0.00, 0.0),
    "齿":      (2, 4, 1.000, 0.00, 0.00, 0.0),
    "星目":    (2, 4, 1.000, 0.00, 0.00, 0.0),
    "髪":      (1, 2, 0.700, 0.65, 0.45, 1.00),
    "目":      (1, 5, 0.880, 0.35, 0.00, 0.0),
    "头饰":    (0, 0, 0.680, 0.30, 0.20, 0.85),
    "花蕊":    (0, 0, 0.680, 0.20, 0.20, 0.85),
    "衣":      (0, 0, 0.680, 0.25, 0.25, 1.00),
    "飘带":    (0, 0, 0.700, 0.15, 0.35, 1.00),
    "裙":      (0, 0, 0.640, 0.20, 0.30, 1.00),
    "南瓜裤":  (0, 0, 0.700, 0.10, 0.20, 1.00),
    "肌":      (0, 1, 0.900, 0.05, 0.18, 1.00),
    "元素+":   (0, 4, 1.000, 0.00, 0.00, 1.00),
    "髪+":     (1, 2, 0.700, 0.65, 0.45, 1.00),
}

log_lines = []


def log(msg):
    print("[sk] " + msg)
    log_lines.append(msg)


# ---- MMD 骨名 → VC 骨下标 -------------------------------------------------
# 顶点组名里没有 "W" 前缀 —— 骨骼树里那个 W 是「有权重」的标记，不是名字的一部分。
IGNORE_PREFIX = ("mmd_",)
FINGER = ("親指", "人指", "中指", "薬指", "小指")

L_BONES = {"clav": 6, "uparm": 7, "forearm": 8, "hand": 9, "finger": 10,
           "thigh": 16, "calf": 17, "foot": 18, "toe": 19}
R_BONES = {"clav": 11, "uparm": 12, "forearm": 13, "hand": 14, "finger": 15,
           "thigh": 20, "calf": 21, "foot": 22, "toe": 23}


def side_of(name):
    if name.endswith(".L"):
        return 1
    if name.endswith(".R"):
        return -1
    return 0


def map_group(name):
    """返回 VC 骨下标；-1 = 裙子/飘带（按高度和左右混合）；None = 丢弃。"""
    if name.startswith(IGNORE_PREFIX):
        return None
    sd = side_of(name)
    pick = (lambda k: L_BONES[k]) if sd >= 0 else (lambda k: R_BONES[k])

    if "Hair" in name or name in ("頭", "両目", "目.L", "目.R", "齿上", "齿下"):
        return 5
    if name.startswith("头饰"):
        return 5
    if name == "首":
        return 4
    if name in ("上半身2", "上半身3") or name.startswith("胸"):
        return 3
    if name == "上半身":
        return 2
    if name == "下半身":
        return 1
    if name.startswith("肩"):
        return pick("clav")
    if name.startswith("腕捩") or name in ("腕.L", "腕.R"):
        return pick("uparm")
    if name.startswith("手捩") or name.startswith("ひじ"):
        return pick("forearm")
    if name.startswith("手首") or name.startswith("ダミー"):
        return pick("hand")
    # VC 每只手只有一根手指骨，指节权重组挂到它上面，手掌留在 hand
    if name.startswith(FINGER):
        return pick("finger")
    if name.startswith("足D") or name in ("足.L", "足.R"):
        return pick("thigh")
    if name.startswith("ひざ"):
        return pick("calf")
    if name.startswith("足首"):
        return pick("foot")
    if name.startswith("足先EX") or name.startswith("つま先"):
        return pick("toe")
    if name.startswith("Q_") or name.startswith("带_"):
        return -1
    return None


def main():
    os.makedirs(OUTDIR, exist_ok=True)
    obj = bpy.data.objects[MESH_OBJ]
    arm = bpy.data.objects[ARM_OBJ]
    for md in obj.modifiers:
        if md.type == "NODES":
            md.show_viewport = False

    def to_d(v):
        # Blender (x, y, z) → 网格空间 (x, z, -y)，再乘整体缩放
        return Vector((v.x * SCALE, v.z * SCALE, -v.y * SCALE))

    # ---- 关节位置（armature space == world，armature 在原点）----------------
    joints = []
    for name, tag, parent, mmd in VC_BONES:
        if mmd is None:
            joints.append(Vector((0.0, 0.0, 0.0)))
            continue
        b = arm.data.bones.get(mmd)
        if b is None:
            raise RuntimeError("missing MMD bone " + mmd)
        joints.append(b.head_local.copy())

    jd = [to_d(j) for j in joints]
    log("joints (mesh space): " + ", ".join("%s=(%.3f %.3f %.3f)" % (
        VC_BONES[i][0], jd[i].x, jd[i].y, jd[i].z) for i in range(NB)))

    # ---- 权重迁移 ---------------------------------------------------------
    names = [g.name for g in obj.vertex_groups]
    idx2vc = {}
    skirt_groups = {}
    unmapped = defaultdict(float)
    for gi, gname in enumerate(names):
        m = map_group(gname)
        if m == -1:
            skirt_groups[gi] = gname
        elif m is None:
            unmapped[gname] = 0.0
        else:
            idx2vc[gi] = m

    me = obj.data
    waist_z = joints[1].z
    vweights = []
    per_bone = [0] * NB
    for v in me.vertices:
        acc = [0.0] * NB
        for g in v.groups:
            w = g.weight
            if w <= 0.0:
                continue
            gi = g.group
            if gi in idx2vc:
                acc[idx2vc[gi]] += w
            elif gi in skirt_groups:
                # 裙/飘带：腰部 100% 骨盆，越往下越跟着大腿走。
                # 左右必须**平滑**过渡：这条裙子是整片连续的，前中那条垂带正好
                # 骑在中线上，按 x 的正负硬分开会让相邻两个顶点（x=+0.017 /
                # x=-0.008）一个挂左腿、一个挂右腿，腿一动就把垂带往两边拽，
                # 看上去像被拉宽/撕开。中线处给两根大腿各一半，|x| 超过
                # SKIRT_SPLIT 才完全交给同侧。
                drop = max(0.0, min(1.0, (waist_z - v.co.z) / 0.42))
                ax = abs(v.co.x)
                near = min(1.0, ax / SKIRT_SPLIT) if SKIRT_MIDZERO else 1.0
                share = SKIRT_SHARE * drop * near
                side = 0.5 + 0.5 * max(-1.0, min(1.0, v.co.x / SKIRT_SPLIT))
                acc[1] += w * (1.0 - share)
                acc[16] += w * share * side		# l_thigh
                acc[20] += w * share * (1.0 - side)	# r_thigh
            else:
                unmapped[names[gi]] += w
        s = sum(acc)
        if s <= 1e-6:
            # 没有任何已知权重：退回到最近关节
            best, bd = 1, 1e9
            for i, j in enumerate(joints):
                if i == 0:
                    continue
                d = (v.co - j).length
                if d < bd:
                    bd, best = d, i
            acc[best] = 1.0
            s = 1.0
        pairs = sorted(((w / s, i) for i, w in enumerate(acc) if w > 0.0),
                       reverse=True)[:MAX_INF]
        tot = sum(p[0] for p in pairs)
        pairs = [(w / tot, i) for w, i in pairs]
        for w, i in pairs:
            per_bone[i] += 1
        vweights.append(pairs)

    log("weights: " + ", ".join("%s:%d" % (VC_BONES[i][0], per_bone[i]) for i in range(NB)))
    if unmapped:
        top = sorted(unmapped.items(), key=lambda kv: -kv[1])[:10]
        log("unmapped groups: " + ", ".join("%s(%.0f)" % (k, v) for k, v in top))
    dead = [VC_BONES[i][0] for i in range(NB) if per_bone[i] == 0]
    if dead:
        log("bones with no vertices: " + ", ".join(dead))

    # ---- 网格导出 ---------------------------------------------------------
    dg = bpy.context.evaluated_depsgraph_get()
    ev = obj.evaluated_get(dg)
    mev = ev.to_mesh()
    mev.calc_loop_triangles()
    if len(mev.vertices) != len(me.vertices):
        raise RuntimeError("evaluated verts %d != base %d" % (len(mev.vertices), len(me.vertices)))

    mat_names = [m.name if m else "" for m in mev.materials]
    uv = mev.uv_layers[0].data
    corner_normals = mev.corner_normals

    welded = defaultdict(lambda: [0.0, 0.0, 0.0])
    for p in mev.polygons:
        n = p.normal
        for vi in p.vertices:
            c = mev.vertices[vi].co
            k = (round(c.x, 4), round(c.y, 4), round(c.z, 4))
            w = welded[k]
            w[0] += n.x
            w[1] += n.y
            w[2] += n.z
    norm_welded = {}
    for k, w in welded.items():
        ln = math.sqrt(w[0]*w[0] + w[1]*w[1] + w[2]*w[2])
        norm_welded[k] = (0.0, 0.0, 1.0) if ln < 1e-9 else (w[0]/ln, w[1]/ln, w[2]/ln)

    buckets = {}
    for lt in mev.loop_triangles:
        buckets.setdefault(lt.material_index, []).append(lt)

    def eng(v):
        return (v.x * SCALE, v.z * SCALE, -v.y * SCALE)

    submeshes = []
    vbuf = bytearray()
    total = 0
    bmin = [1e9] * 3
    bmax = [-1e9] * 3
    for mi in sorted(buckets):
        name = mat_names[mi]
        if name not in MATS:
            log("skip material %d %s" % (mi, name))
            continue
        tex_set, shade, shadow, spec, rim, outline = MATS[name]
        tris = buckets[mi]
        first = total
        for lt in tris:
            for k in (0, 1, 2):
                li = lt.loops[k]
                vi = mev.loops[li].vertex_index
                v = mev.vertices[vi].co
                n = corner_normals[li].vector
                u, vv = uv[li].uv
                sn = norm_welded[(round(v.x, 4), round(v.y, 4), round(v.z, 4))]
                p = eng(v)
                nn = (n.x, n.z, -n.y)
                ss = (sn[0], sn[2], -sn[1])
                for c in range(3):
                    bmin[c] = min(bmin[c], p[c])
                    bmax[c] = max(bmax[c], p[c])
                pairs = vweights[vi]
                bi = [0, 0, 0, 0]
                bw = [0.0, 0.0, 0.0, 0.0]
                for j, (w, b) in enumerate(pairs):
                    bi[j] = b
                    bw[j] = w
                vbuf += struct.pack("<11f", p[0], p[1], p[2], nn[0], nn[1], nn[2],
                                    u, 1.0 - vv, ss[0], ss[1], ss[2])
                vbuf += struct.pack("<4B", bi[0], bi[1], bi[2], bi[3])
                vbuf += struct.pack("<4f", bw[0], bw[1], bw[2], bw[3])
                total += 1
        submeshes.append((first, total - first, tex_set, shade, shadow, spec, rim, outline,
                          (1 if name in TWO_SIDED else 0) | (2 if name in DECAL else 0)))
        log("submesh %-8s tris=%5d tex=%d mode=%d" % (name, len(tris), tex_set, shade))

    ev.to_mesh_clear()

    path = os.path.join(OUTDIR, "lumine_sk.tcm")
    with open(path, "wb") as f:
        f.write(b"TCM2")
        f.write(struct.pack("<4I", 2, total, len(submeshes), NB))
        f.write(struct.pack("<6f", bmin[0], bmin[1], bmin[2], bmax[0], bmax[1], bmax[2]))
        # 每骨 32 B: tag, parent, pos.xyz, 3 个保留
        for i, (name, tag, parent, _) in enumerate(VC_BONES):
            f.write(struct.pack("<2i6f", tag, parent,
                                jd[i].x, jd[i].y, jd[i].z, 0.0, 0.0, 0.0))
        for s in submeshes:
            f.write(struct.pack("<2I3i4f", s[0], s[1], s[2], s[3], s[8],
                                s[4], s[5], s[6], s[7]))
        f.write(bytes(vbuf))
    log("geometry %s verts=%d submeshes=%d bones=%d bytes=%d"
        % (path, total, len(submeshes), NB, os.path.getsize(path)))
    log("bbox (mesh space): min=(%.3f %.3f %.3f) max=(%.3f %.3f %.3f) height=%.3f"
        % (bmin[0], bmin[1], bmin[2], bmax[0], bmax[1], bmax[2], bmax[1] - bmin[1]))

    rig = {
        "scale": SCALE,
        "space": "VC DFF object space: Y up, +Z forward, +X character-left, metres",
        "bones": [{"i": i, "name": n, "tag": t, "parent": p, "pos": [round(c, 6) for c in jd[i]]}
                  for i, (n, t, p, _) in enumerate(VC_BONES)],
        "bonesWithoutVertices": dead,
        "bbox": {"min": [round(c, 6) for c in bmin], "max": [round(c, 6) for c in bmax]},
    }
    with open(os.path.join(OUTDIR, "lumine_sk_rig.json"), "w", encoding="utf-8") as f:
        json.dump(rig, f, ensure_ascii=False, indent=1)
    with open(os.path.join(ROOT, "build", "export_lumine_sk.log"), "w", encoding="utf-8") as f:
        f.write("\n".join(log_lines))
    log("done")


main()
