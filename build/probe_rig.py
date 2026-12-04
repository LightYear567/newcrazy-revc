# Probe the "Lumine" (荧) .blend for the rig-migration pass.
#
# Run headless:
#   "E:\Blender\blender.exe" -b "<blend>" --python build\probe_rig.py -- <out.json>
#
# Writes a UTF-8 JSON report (console output would be mangled by cp936) with the
# object list, the armature hierarchy, the vertex groups and the bind-pose bone
# positions in armature space. Nothing here modifies the file.

import bpy
import json
import sys
import os

argv = sys.argv
out_path = argv[argv.index("--") + 1] if "--" in argv else r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\build\rig_probe.json"

rep = {}
rep["file"] = bpy.data.filepath
rep["objects"] = []
for ob in bpy.data.objects:
    d = {
        "name": ob.name,
        "type": ob.type,
        "parent": ob.parent.name if ob.parent else None,
        "matrix_world": [list(r) for r in ob.matrix_world],
        "scale": list(ob.scale),
    }
    if ob.type == "MESH":
        d["verts"] = len(ob.data.vertices)
        d["polys"] = len(ob.data.polygons)
        d["materials"] = [m.name if m else "" for m in ob.data.materials]
        d["vgroups"] = len(ob.vertex_groups)
        d["modifiers"] = [(m.type, m.name, getattr(m, "object", None).name if getattr(m, "object", None) else None)
                          for m in ob.modifiers]
        d["shape_keys"] = len(ob.data.shape_keys.key_blocks) if ob.data.shape_keys else 0
        d["dims"] = list(ob.dimensions)
    if ob.type == "ARMATURE":
        arm = ob.data
        d["bones_total"] = len(arm.bones)
        d["bone_names"] = [b.name for b in arm.bones]
        # hierarchy: name -> parent
        d["hierarchy"] = {b.name: (b.parent.name if b.parent else None) for b in arm.bones}
        # rest positions in armature space
        pos = {}
        for b in arm.bones:
            h = b.head_local
            t = b.tail_local
            pos[b.name] = [round(h.x, 4), round(h.y, 4), round(h.z, 4),
                           round(t.x, 4), round(t.y, 4), round(t.z, 4),
                           round(b.length, 4)]
        d["rest"] = pos
        d["pose_position"] = arm.pose_position
        d["actions"] = [a.name for a in bpy.data.actions]
        d["nla_groups"] = len(ob.animation_data.nla_tracks) if ob.animation_data else 0
        d["active_action"] = (ob.animation_data.action.name
                              if ob.animation_data and ob.animation_data.action else None)
    rep["objects"].append(d)

# Which bones actually carry weight, and how much
weight = {}
for ob in bpy.data.objects:
    if ob.type != "MESH":
        continue
    arm = None
    for m in ob.modifiers:
        if m.type == "ARMATURE" and m.object:
            arm = m.object
            break
    if arm is None:
        continue
    names = [g.name for g in ob.vertex_groups]
    wsum = [0.0] * len(names)
    wcnt = [0] * len(names)
    for v in ob.data.vertices:
        for g in v.groups:
            if g.weight > 0.0:
                wsum[g.group] += g.weight
                wcnt[g.group] += 1
    used = {}
    for i, n in enumerate(names):
        if wcnt[i] > 0:
            used[n] = {"verts": wcnt[i], "sum": round(wsum[i], 2)}
    rep["weighted_groups"] = used
    rep["mesh_armature"] = arm.name
    break

with open(out_path, "w", encoding="utf-8") as f:
    json.dump(rep, f, ensure_ascii=False, indent=1)
print("PROBE_OK " + out_path)
