# -*- coding: utf-8 -*-
"""One-shot: move docs into module folders and rewrite cross references.

Kept in the repo because the rewrite is mechanical and reproducible: the old
tree had 17 files in one flat folder, all of them referring to each other by
`docs/<chinese name>.md`. Moving a file without rewriting those references
leaves every "see also" link dead.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DOCS = os.path.join(ROOT, "docs")

# old flat name -> new path under docs/
MAP = {
    "全地图远景灯光方案.md": "01-rendering/lighting.md",
    "动态建筑阴影终止记录.md": "01-rendering/building-shadows.md",
    "卡通角色贴图渲染方案.md": "01-rendering/toon-characters.md",
    "卡通风格材质渲染测试.md": "01-rendering/toon-materials.md",
    "风格化动态天空方案.md": "01-rendering/sky.md",
    "爆炸烟雾8km可见方案.md": "01-rendering/explosion-vfx.md",
    "海滩万人60帧方案.md": "02-performance/beach-10000-60fps.md",
    "海滩人群修改总结.md": "03-characters/beach-crowd.md",
    "纸片人动画升级方案.md": "03-characters/billboard-animation.md",
    "核弹武器方案.md": "04-weapons/nuclear-bomb.md",
    "空投核弹武器方案.md": "04-weapons/nuclear-airdrop.md",
    "无人机雨武器方案.md": "04-weapons/drone-rain.md",
    "黑洞手雷武器方案.md": "04-weapons/blackhole-grenade.md",
    "手雷武器粘手修复.md": "04-weapons/grenade-sticky-fix.md",
    "地形破坏系统方案.md": "05-destruction/destruction-system.md",
    "客机修改总结.md": "06-vehicles/airliner.md",
    "通缉增强与阿帕奇修改总结.md": "07-gameplay/wanted-and-apache.md",
}


def move_files():
    moved = []
    for old, new in MAP.items():
        src = os.path.join(DOCS, old)
        dst = os.path.join(DOCS, new)
        if not os.path.isfile(src):
            if os.path.isfile(dst):
                print("  skip (already moved): %s" % old)
                continue
            print("  MISSING: %s" % old)
            continue
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        os.replace(src, dst)
        moved.append((old, new))
    return moved


def rewrite_refs():
    # Longest first: 空投核弹武器方案.md contains 核弹武器方案.md as a substring,
    # so a short-first pass would rename the tail of the longer name.
    order = sorted(MAP.keys(), key=len, reverse=True)
    files = []
    for base, _dirs, names in os.walk(DOCS):
        for n in names:
            if n.endswith(".md"):
                files.append(os.path.join(base, n))
    for n in ("README.md", "CODING_STYLE.md"):
        p = os.path.join(ROOT, n)
        if os.path.isfile(p):
            files.append(p)

    total = 0
    for path in files:
        with open(path, "r", encoding="utf-8") as f:
            text = f.read()
        orig = text
        for old in order:
            new = MAP[old]
            text = text.replace("docs/" + old, "docs/" + new)
            text = text.replace(old, "docs/" + new)
        if text != orig:
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(text)
            n = sum(orig.count(o) for o in MAP)
            total += n
            print("  rewrote %-58s %d refs" % (os.path.relpath(path, ROOT), n))
    return total


if __name__ == "__main__":
    print("[1] move")
    moved = move_files()
    print("  moved %d" % len(moved))
    print("[2] rewrite references")
    n = rewrite_refs()
    print("  total %d" % n)
