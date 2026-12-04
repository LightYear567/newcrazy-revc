#!/usr/bin/env python3
"""统计仓库代码规模。

口径：只算 git 跟踪的文本文件（二进制、游戏资产、docs/img 截图不计）。
C/C++ 的有效代码按行首粗略分类：空行 / 注释行 / 代码行；块注释 /* */ 会跨行跟踪。

用法：
    python tools/loc_stats.py            # 打印全部
    python tools/loc_stats.py --brief    # 只打印汇总，给 README 用
"""

import collections
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# 算作"源码"的扩展名（着色器、头文件都算）
CODE_EXT = {".cpp", ".h", ".hpp", ".c", ".cc", ".inl", ".hlsl", ".fx"}
# 算作"文本"的扩展名（含文档与脚本，用于总行数）
TEXT_EXT = CODE_EXT | {".rc", ".py", ".lua", ".bat", ".cmd", ".sh", ".md", ".txt",
                       ".json", ".yml", ".yaml", ".cmake", ".vcxproj", ".filters",
                       ".sln", ".def", ".asm"}

# 目录分组：一个文件只进第一个命中的组
GROUPS = [
    ("玩法主体", ["src/core/", "src/control/", "src/peds/", "src/vehicles/",
                "src/weapons/", "src/audio/", "src/animation/", "src/entities/",
                "src/objects/", "src/buildings/", "src/collision/", "src/modelinfo/",
                "src/save/", "src/text/", "src/math/", "src/skel/", "src/rw/",
                "src/fakerw/"]),
    ("渲染与演出", ["src/render/", "src/extras/"]),
    ("图形后端", ["src/d3d/", "src/gl/", "src/ps2/", "src/lodepng/"]),
    ("include 根副本", ["src/src/"]),
    ("根目录 RW 源", None),   # src/*.cpp|*.h 这一层，CMake 的 GLOB_RECURSE 需要
    ("vendor", ["vendor/"]),
]


def tracked_files():
    out = subprocess.run(["git", "ls-files", "-z"], cwd=ROOT,
                         capture_output=True).stdout
    return [p for p in out.decode("utf-8", "replace").split("\0") if p]


def read_text(path):
    """返回 (行数, 内容)；二进制返回 None。"""
    try:
        raw = open(os.path.join(ROOT, path), "rb").read()
    except OSError:
        return None
    if b"\0" in raw[:4096]:
        return None
    text = raw.decode("utf-8", "replace")
    lines = text.count("\n") + (0 if text.endswith("\n") or not text else 1)
    return lines, text


def classify(text):
    """粗分空行 / 注释行 / 代码行。"""
    blank = comment = code = 0
    in_block = False
    for line in text.split("\n"):
        s = line.strip()
        if not s:
            blank += 1
            continue
        if in_block:
            comment += 1
            if "*/" in s:
                in_block = False
            continue
        if s.startswith("/*"):
            comment += 1
            if "*/" not in s:
                in_block = True
            continue
        if s.startswith("//") or s.startswith("*"):
            comment += 1
            continue
        code += 1
    return blank, comment, code


def group_of(path):
    for name, prefixes in GROUPS:
        if prefixes is None:
            continue
        if any(path.startswith(p) for p in prefixes):
            return name
    # src/ 根目录那层（src/xxx.cpp），以及其他未归类
    if path.startswith("src/") and path.count("/") == 1:
        return "根目录 RW 源"
    return "其他"


def main():
    brief = "--brief" in sys.argv
    files = tracked_files()

    lang = collections.defaultdict(lambda: [0, 0])
    groups = collections.defaultdict(lambda: [0, 0])
    code_files = {}
    text_lines = 0
    text_file_count = 0

    for path in files:
        ext = os.path.splitext(path)[1].lower()
        if ext not in TEXT_EXT:
            continue
        got = read_text(path)
        if got is None:
            continue
        lines, text = got
        text_lines += lines
        text_file_count += 1
        lang[ext][0] += 1
        lang[ext][1] += lines
        if ext in CODE_EXT:
            code_files[path] = (lines, text)
            g = group_of(path)
            groups[g][0] += 1
            groups[g][1] += lines

    blank = comment = code = 0
    for lines, text in code_files.values():
        b, c, d = classify(text)
        blank += b
        comment += c
        code += d

    dup_lines = groups["include 根副本"][1] + groups["根目录 RW 源"][1]
    net_files = len(code_files) - groups["include 根副本"][0] - groups["根目录 RW 源"][0]
    net_lines = sum(v[0] for v in code_files.values()) - dup_lines
    md = lang[".md"]

    print("仓库跟踪文件 %d 个，其中文本 %d 个 / %d 行"
          % (len(files), text_file_count, text_lines))
    print("源码（C/C++/着色器）%d 个 / %d 行 = 空行 %d + 注释 %d + 代码 %d"
          % (len(code_files), sum(v[0] for v in code_files.values()), blank, comment, code))
    print("净参与构建 %d 个 / %d 行（去掉 include 根副本与根目录 RW 源共 %d 行）"
          % (net_files, net_lines, dup_lines))
    print("文档 %d 篇 / %d 行" % (md[0], md[1]))
    if brief:
        return

    print("\n== 按语言 ==")
    for ext, (n, l) in sorted(lang.items(), key=lambda kv: -kv[1][1]):
        print("%-10s %5d 个 %9d 行" % (ext, n, l))

    print("\n== 按分组 ==")
    for name, (n, l) in sorted(groups.items(), key=lambda kv: -kv[1][1]):
        print("%-16s %4d 个 %8d 行" % (name, n, l))

    print("\n== 最大的 15 个文件 ==")
    for path, (lines, _) in sorted(code_files.items(), key=lambda kv: -kv[1][0])[:15]:
        print("%7d  %s" % (lines, path))


if __name__ == "__main__":
    main()
