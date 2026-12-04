# Export the "Lumine" (荧) MMD port from Blender into the reVC toon-character
# binary format consumed by src/render/ToonChar3D.cpp.
#
# Run inside Blender (MCP execute_blender_code or --python):
#   exec(open(r"D:\...\build\export_lumine.py").read())
#
# Output (relative to the game root, i.e. the CWD of reVC):
#   data/toonchar/lumine.tcm          geometry + submesh table
#   data/toonchar/lumine_body_d.png   diffuse  (sRGB)
#   data/toonchar/lumine_body_i.png   lightmap (linear): g = AO, r = spec mask
#   data/toonchar/lumine_hair_d.png
#   data/toonchar/lumine_hair_i.png
#   data/toonchar/lumine_face_d.png
#   data/toonchar/lumine_face_s.png   face SDF / lightmap
#
# Blender is Z-up, faces -Y; the exporter rotates 180 deg about Z so the model
# is Z-up facing +Y (GTA's heading 0) and keeps the winding order.
#
# Each vertex carries two normals: the split (per-corner) normal used for
# shading, and a position-welded smooth normal used only by the outline pass.
# Extruding a non-indexed triangle soup along split normals would tear the
# hull open at every hard edge, so the shell needs the welded one.

import bpy
import struct
import os
from collections import defaultdict

ROOT = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
OUTDIR = os.path.join(ROOT, "data", "toonchar")
MESH_OBJ = "AAAA"
ARM_OBJ = "AAA"

# material name -> (texSet, shadeMode, shadowMul, specStrength, rimStrength, outline)
#   texSet   0 body, 1 hair, 2 face
#   shadeMode 0 toon, 1 skin, 2 hair, 3 face(sdf), 4 flat/unlit, 5 eye
#   outline   0 skip outline, otherwise outline width multiplier
# Materials marked two-sided sit in TWO_SIDED (flat ribbons and glow cards).
TWO_SIDED = {"飘带", "元素+"}
# Face decals sit millimetres off the skin, so the face outline hull would paint
# over them. They are flagged so the engine can nudge them toward the camera.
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

TEXSET_FILES = {
    0: ("lumine_body_d.png", "lumine_body_i.png"),
    1: ("lumine_hair_d.png", "lumine_hair_i.png"),
    2: ("lumine_face_d.png", "lumine_face_s.png"),
}

# Source images, shared by every material of the same set.
SRC_IMAGES = {
    "lumine_body_d.png": "Avatar_Girl_Sword_PlayerGirl_Tex_Body_Diffuse.png.008",
    "lumine_body_i.png": "Avatar_Girl_Sword_PlayerGirl_Tex_Body_Lightmap.png.008",
    "lumine_hair_d.png": "Avatar_Girl_Sword_PlayerGirl_Tex_Hair_Diffuse.png.002",
    "lumine_hair_i.png": "Avatar_Girl_Sword_PlayerGirl_Tex_Hair_Lightmap.png.002",
    "lumine_face_d.png": "Avatar_Girl_Sword_PlayerGirl_Tex_Face_Diffuse.png.008",
    "lumine_face_s.png": "Avatar_Girl_Tex_FaceLightmap.png.008",
}

ILM_SIZE = 1024      # lightmaps are smooth masks, half res is plenty
DIFFUSE_SIZE = 2048


def log(msg):
    print("[export] " + msg)


def save_texture(name, size):
    img = bpy.data.images.get(SRC_IMAGES[name])
    if img is None:
        raise RuntimeError("missing image " + SRC_IMAGES[name])
    src = img.copy()
    w, h = src.size
    if size and w != size:
        src.scale(size, size)
    path = os.path.join(OUTDIR, name)
    src.file_format = "PNG"
    src.filepath_raw = path
    src.save()
    bpy.data.images.remove(src)
    log("texture %-22s %dx%d -> %d bytes" % (name, size, size, os.path.getsize(path)))


def main():
    os.makedirs(OUTDIR, exist_ok=True)

    obj = bpy.data.objects[MESH_OBJ]
    # The outline-preview node modifier would add a shell around every surface.
    for md in obj.modifiers:
        if md.type == "NODES":
            md.show_viewport = False

    dg = bpy.context.evaluated_depsgraph_get()
    ev = obj.evaluated_get(dg)
    me = ev.to_mesh()
    me.calc_loop_triangles()
    log("evaluated mesh verts=%d loops=%d tris=%d" % (len(me.vertices), len(me.loops), len(me.loop_triangles)))

    mat_names = [m.name if m else "" for m in me.materials]
    uv = me.uv_layers[0].data
    corner_normals = me.corner_normals

    # Welded normals for the outline hull: one averaged normal per position.
    welded = defaultdict(lambda: [0.0, 0.0, 0.0])
    for p in me.polygons:
        n = p.normal
        for vi in p.vertices:
            c = me.vertices[vi].co
            k = (round(c.x, 4), round(c.y, 4), round(c.z, 4))
            w = welded[k]
            w[0] += n.x
            w[1] += n.y
            w[2] += n.z
    norm_welded = {}
    for k, w in welded.items():
        ln = (w[0] * w[0] + w[1] * w[1] + w[2] * w[2]) ** 0.5
        if ln < 1e-9:
            norm_welded[k] = (0.0, 0.0, 1.0)
        else:
            norm_welded[k] = (w[0] / ln, w[1] / ln, w[2] / ln)
    log("welded outline normals: %d unique positions" % len(norm_welded))

    # Bucket triangles per source material index, keeping the material order.
    buckets = {}
    for lt in me.loop_triangles:
        buckets.setdefault(lt.material_index, []).append(lt)

    submeshes = []
    vbuf = bytearray()
    total = 0
    for mi in sorted(buckets):
        name = mat_names[mi]
        if name not in MATS:
            log("skip material %d %s" % (mi, name))
            continue
        tex_set, shade, shadow, spec, rim, outline = MATS[name]
        tris = buckets[mi]
        first = total
        for lt in tris:
            # Blender loop order is CCW seen from the front; D3D9 with
            # CULL_CW (rwCULLMODECULLBACK) expects the same, so keep it.
            for k in (0, 1, 2):
                li = lt.loops[k]
                vi = me.loops[li].vertex_index
                v = me.vertices[vi].co
                n = corner_normals[li].vector
                u, vv = uv[li].uv
                sn = norm_welded[(round(v.x, 4), round(v.y, 4), round(v.z, 4))]
                vbuf += struct.pack("<11f",
                                    -v.x, -v.y, v.z,
                                    -n.x, -n.y, n.z,
                                    u, 1.0 - vv,
                                    -sn[0], -sn[1], sn[2])
                total += 1
        submeshes.append((first, total - first, tex_set, shade, shadow, spec, rim, outline,
                          (1 if name in TWO_SIDED else 0) | (2 if name in DECAL else 0)))
        log("submesh %-8s tris=%5d tex=%d mode=%d shadow=%.3f" % (name, len(tris), tex_set, shade, shadow))

    ev.to_mesh_clear()

    path = os.path.join(OUTDIR, "lumine.tcm")
    with open(path, "wb") as f:
        f.write(b"TCM1")
        f.write(struct.pack("<4I", 1, total, len(submeshes), 0))
        for s in submeshes:
            # 40-byte record: firstVert, numVerts, texSet, mode, flags, shadow,
            # spec, rim, outline
            f.write(struct.pack("<2I3i4f", s[0], s[1], s[2], s[3], s[8],
                                s[4], s[5], s[6], s[7]))
        f.write(bytes(vbuf))
    log("geometry %s verts=%d submeshes=%d bytes=%d" % (path, total, len(submeshes), os.path.getsize(path)))

    save_texture("lumine_body_d.png", DIFFUSE_SIZE)
    save_texture("lumine_body_i.png", ILM_SIZE)
    save_texture("lumine_hair_d.png", DIFFUSE_SIZE)
    save_texture("lumine_hair_i.png", ILM_SIZE)
    save_texture("lumine_face_d.png", DIFFUSE_SIZE)
    save_texture("lumine_face_s.png", ILM_SIZE)
    log("done")


main()
