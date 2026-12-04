# newcrazy-reVC

GTA Vice City 反编译工程 [reVC](https://github.com/GTAmodding/reVC) 的**玩法与渲染魔改分支**：
把原版加了一套卡通渲染层、8 种新武器、可摧毁的地形、可驾驶可解体的客机、万人沙滩人群，
以及一条把整张地图推平再复原的核弹。

> **本仓库只包含源码、文档和构建脚本，不包含任何 GTA Vice City 游戏资产。**
> 运行需要你自备一份正版 GTA VC（Steam / 原版光盘均可），把编译产物放进游戏目录。
> 代码仅用于学习、文档与 mod 制作，请勿用于商业用途；二次分发请保持开源并注明出处。

---

## 目录

- [截图](#截图)
- [这个分支改了什么](#这个分支改了什么)
- [几组关键数字](#几组关键数字)
- [代码规模](#代码规模)
- [仓库包含 / 不包含](#仓库包含--不包含)
- [快速开始](#快速开始)
- [文档](#文档)
- [已知问题](#已知问题)
- [致谢与许可](#致谢与许可)
- [附录：原始 reVC README（原文）](#附录原始-revc-readme原文)

---

## 截图

> 实机运行截图；带播放器 UI 的几张取自录制视频，画面内容未经修饰。

<table>
<tr>
<td width="50%"><img src="docs/img/showcase/01-toon-character.jpg" alt="卡通角色与沙滩人群"><br>
<sub><b>卡通角色 + 沙滩人群</b><br>硬色阶、焊接法线描边、脸部 SDF 明暗交界；左侧是 <code>M → Toon Char</code> 的实时调参菜单</sub></td>
<td width="50%"><img src="docs/img/showcase/04-beach-crowd-drone.jpg" alt="万人沙滩与无人机倒计时"><br>
<sub><b>万人沙滩 + 无人机倒计时</b><br>400 高模 + 纸片人 + 模拟记录三层结构；屏幕下方是 GDI 绘制的来袭倒计时</sub></td>
</tr>
<tr>
<td width="50%"><img src="docs/img/showcase/03-nuke-debris-launch.jpg" alt="核弹把碎块与人群掀飞"><br>
<sub><b>核弹掀飞万人</b><br>冲击波把碎块与人群整体抛起；这是 10,000 NPC 压力测试记录</sub></td>
<td width="50%"><img src="docs/img/showcase/09-airdrop-shockwave.jpg" alt="空投核弹冲击波环"><br>
<sub><b>空投核弹</b><br>15 架运输机各投 1 枚，1.5 s 内连开；画面里是叠加的冲击波环</sub></td>
</tr>
<tr>
<td width="50%"><img src="docs/img/showcase/10-airdrop-aftermath.jpg" alt="空投核弹后的城市"><br>
<sub><b>空投之后</b><br>整片城区被推平，烟柱升到高空；10 s 后地图会自行复原</sub></td>
<td width="50%"><img src="docs/img/showcase/06-apache-attack.jpg" alt="AI 阿帕奇"><br>
<sub><b>六星 AI 阿帕奇</b><br>右下角是投弹 HUD：火箭 / 燃烧瓶 / 催泪弹 / 手雷，4/4 弹药</sub></td>
</tr>
<tr>
<td width="50%"><img src="docs/img/showcase/05-night-sky-city.jpg" alt="动态天空与夜景"><br>
<sub><b>动态天空 + 城市夜景</b><br>全屏穹顶 pass：分层云、闪电、月相与昼夜颜色曲线</sub></td>
<td width="50%"><img src="docs/img/showcase/07-map-lights-aerial.jpg" alt="全图路灯层"><br>
<sub><b>全图路灯层（高空）</b><br>4,004 个 2dfx 光点实例化，1–3 个 draw，1000 m 可见</sub></td>
</tr>
<tr>
<td width="50%"><img src="docs/img/showcase/08-map-lights-downtown.jpg" alt="市中心夜景"><br>
<sub><b>市中心夜景</b><br>七套分区色温：桥 / 海滩 / 东城 / 市中心 / 贫民窟 / 富人区 / 工业</sub></td>
<td width="50%"><img src="docs/img/showcase/02-camera-aim.jpg" alt="相机武器瞄准"><br>
<sub><b>「致命照相机」瞄准与命中</b><br>相机武器的瞄准镜与命中特效（录制视频截图）</sub></td>
</tr>
</table>

---

## 这个分支改了什么

按功能模块划分。每一项后面是该模块的总览文档（职责 / 参数表 / 踩坑 / 复现命令）。

### 1. 地形破坏系统 —— 最重的一块

爆炸不再只是"炸个坑、冒个烟"：它会真的在建筑上**挖出带厚度、带楼板的洞**，
打够十发把整栋楼打塌，高楼会整栋**沉入地下**并在街面堆出一座石丘，
核弹则按冲击波前缘把全图建筑逐栋推平、**10 秒后全部复原**。

- 写时复制 + 局部球体雕刻，只改被炸的那一栋（不做全图预破碎）
- 墙体补面：侧壁 + 背墙 + 按 `h/3.3` 估算的楼板，洞后面看到的是对面墙而不是天空
- 分级坍塌：失效面带 → 上段落体 → 触地破碎 → 逐段下压（5–10 s）
- ≥15 m 的楼走**沉没**：整栋几何 2g/3 下沉，边沉边吐最多 2600 块实心方块
- 核爆：`power ≥ 400` 判定，破碎环 67 m / 影响环 252 m，波前 700 m/s 恒速推进
- 废墟合并：几百块碎块烘成一份静态几何，一棵废墟占 1 个 atomic

→ [docs/05-destruction/](docs/05-destruction/README.md)

### 2. 武器：8 种新类型（枚举总数 37 → 45）

| 武器 | 做什么 |
|------|--------|
| `NUCLEAR BOMB` | 500 m 伤害 / 5000 m 特效 / 20 s，玩家被斜抛击飞并保命 |
| `NUCLEAR AIRDROP` | 15 架运输机从 1000 m 人字形进场，各投 1 枚，1.5 s 内连开 15 朵蘑菇云 |
| `DRONE` / `DRONE RAIN` | 5000 m 高空客机 10 s 准时命中 / 50 m 内 10 架错峰到达 |
| `BLACK HOLE` | 直径 3 m 黑洞，9 m 吸入销毁，多洞互相绕转、按体积守恒合并 |
| `BLUE BOMB` | 300 m 蓝球，球内每秒 100 伤害 |
| `GUIDED ROCKET` | 手动制导，10 km 射程 |
| 修 `ARTILLERY` | 调试炮击不再自动开火，改为手动触发的 20 s 轰炸 |

另修掉一个把玩家卡死的 bug：手雷投出几个后**扔不出去**（对象池被尸体掉落物塞满，
`FireProjectile` 无视失败照扣弹药）。

→ [docs/04-weapons/](docs/04-weapons/README.md)

### 3. 渲染：卡通化

- **卡通材质**（`ToonShade3D`）：程序化环境反射 + 4 档粗糙度金属 + 加法混合玻璃 + 织纹棉布
- **卡通角色**（`ToonChar3D`）：硬色阶、焊接法线描边（恒定屏幕线宽）、
  脸部 SDF 明暗交界、夜间限蓝，脸部三通道与参考图逐字节差 ≤ 1
- **动态天空**（`Clouds3D`）：全屏穹顶 pass，3 层滚动云 + 昼夜颜色曲线 + 水面倒影
- **远景灯光**：4,004 个 2dfx 光点实例化，7 套分区配色，1 km 可见
- **爆炸特效 8 km 可见**：13 种粒子创建距离拉到 8500 m，绕开远裁剪 + 最小 26 px
- 太阳阴影做过一版，**已终止**（`REVC_SHADOWS=1` 可重新启用）

→ [docs/01-rendering/](docs/01-rendering/README.md)

### 4. 人物与人群

- 沙滩 **10,000 人**三层结构：400 高模（骨骼）/ 数千纸片人 / 万条模拟记录
- 纸片人在载具视角下 84% 在走或交谈，屏幕外不更新，动作 100 m 内屏内触发
- 万人 60 fps 的完整成本模型与 VAT 方案（含"为什么全高模不可能"的三重死结）

→ [docs/03-characters/](docs/03-characters/README.md) ·
[docs/02-performance/](docs/02-performance/README.md)

### 5. 载具

- 客机从脚本装饰模型改成真实 `CPlane`：可驾驶、可击毁、1000 耐久
- Chaos 风格加权 Voronoi 解体，按撞击能量切 160–280 片，保留涂装
- 补了原版完全没有的**机翼碰撞**（58 个球覆盖翼面）

→ [docs/06-vehicles/](docs/06-vehicles/README.md)

### 6. 通缉与军警 AI

- 5 架警用直升机、6 星 AI 阿帕奇（机炮 20 s 连射 / 24 枚导弹 / 10 s 投弹）
- 同屏 10 辆犀牛，防弹、5000 HP、每 5 s 一发 200 m/s 坦克炮
- 删掉前人的未记录魔改（每帧全 ped 池扫描、强制重置坦克血量）
- 修城市卡死：200 m 内 99 辆车同帧吃 5000 伤害会连环爆炸

→ [docs/07-gameplay/](docs/07-gameplay/README.md)

---

## 几组关键数字

| 指标 | 数值 |
|------|------|
| 核弹全图破碎 | `fell=63/64`、`far_pieces=54690`、波前 `spread=4289 ms` |
| 核爆复原 | 10 s 后 `damaged=63 hidden=5485–5487` 全部还原，探针 `tris=734 alpha=255` |
| 破坏系统单帧成本 | 池满 20000 块 + 5636 个待处理作业时 **4.7–6.1 ms** |
| 高塔沉没 | 2600 块、堆高 22.8 m、落地场 109×108 m（占地 90×89 m） |
| 卡通角色 | 22,819 三角形 / 32 draw / 1600×900 @ 75 fps |
| 远景灯光 | 4,004 光点 / 1–3 draw / `rdr≈0.03 ms` |
| 客机解体 | 160–280 片 / 15 s 寿命 / 碎片池 384 |

---

## 代码规模

![有效代码](https://img.shields.io/badge/%E6%9C%89%E6%95%88%E4%BB%A3%E7%A0%81-345%2C766_%E8%A1%8C-00599C?logo=cplusplus&logoColor=white&style=flat-square)
![源码文件](https://img.shields.io/badge/%E6%BA%90%E7%A0%81%E6%96%87%E4%BB%B6-794_%E4%B8%AA-6b7280?style=flat-square)
![自研核心](https://img.shields.io/badge/%E8%87%AA%E7%A0%94%E6%A0%B8%E5%BF%83-29%2C795_%E8%A1%8C-7c3aed?style=flat-square)
![文档](https://img.shields.io/badge/%E6%96%87%E6%A1%A3-28_%E7%AF%87-2f6feb?style=flat-square)

> 2026-12 快照。口径：只算 **git 跟踪的文本文件**，二进制、游戏资产、`docs/img` 截图不计。
> 复现：`python tools/loc_stats.py`（加 `--brief` 只打汇总）。

| 口径 | 文件 | 行数 |
|------|------|------|
| 文本（源码 + 文档 + 脚本） | 930 | 438,282 |
| 源码（C/C++/着色器） | 794 | 416,303 |
| ├ 空行 / 注释 / **有效代码** | — | 43,911 / 27,313 / **345,766** |
| └ **净参与 MSVC 构建** | 639 | **347,929** |
| 文档（markdown） | 28 | 11,830 |
| 脚本（`build/` + `tools/`，py/cmd/bat/sh） | 91 | 7,436 |

两个数差 68,374 行是**故意**的：`src/src/`（include 根副本，53,010 行）和根目录 40 个 RW 源
（CMake 的 `GLOB_RECURSE` 要，15,364 行）必须在磁盘上，但不进 MSVC 构建，所以在"净"口径里扣掉。

按子系统：

| 分组 | 文件 | 行数 |
|------|------|------|
| 玩法主体 `core/ control/ peds/ vehicles/ weapons/ audio/ …` | 439 | 251,068 |
| 渲染与演出 `render/ extras/` | 114 | 53,659 |
| 图形后端 `d3d/ gl/ ps2/ lodepng/` | 76 | 37,671 |
| `src/src/` include 根副本 | 115 | 53,010 |
| 根目录 RW 源（CMake 用） | 40 | 15,364 |
| `vendor/` | 10 | 5,531 |

**本分支自研**：核心 9 个文件 29,795 行 —— `Destruction3D.cpp` 6,856、`BeachNightlife.cpp` 4,492、
`WaterLevel.cpp` 3,533、`Traffic3D.cpp` 3,239、`Particle.cpp` 2,663、`Shadows.cpp` 2,512、
`ToonChar3D.cpp` 2,374、`Hud.cpp` 2,165、`Water3D.cpp` 1,961；另有 `src/extras/` 6,641 行。
与上游 `re3-miami a16fcd8` 的 494 个共有文件另有 +19,324 / −25,926 行改动，
合起来自研量级约 **4–5 万行**。

---

## 仓库包含 / 不包含

| 包含 | 不包含 |
|------|--------|
| `src/` 全部源码（含本分支新增模块） | `models/` `Audio/` `anim/` `txd/` `movies/` `data/` 等游戏资产 |
| `docs/` 全部文档与截图 | `build/` 编译中间件与产物（6.9 GB） |
| `build/*.py` `*.cmd` `*.sh` 构建、自动测试与分析脚本（76 个，产物不入库） | `vendor/` 子模块内容（需自行 `git submodule update --init`） |
| `premake5.lua` / `*.vcxproj` / `CMakeLists.txt` | `lib/` 预编译库、`bin/` 输出 |
| `CODING_STYLE.md`、`.clang-format` | `userfiles/` 存档、`_backup/` `_diag/` 调试残留 |

> 因为不含资产，**克隆下来不能直接玩**：需要放进你自己的 GTA VC 目录再编译。

---

## 快速开始

### 构建

```bash
python build/run_nuclear_build.py --name=reVC-DestructTest
cp build/nuclear-build/reVC-DestructTest.exe .
```

配置 `Debug win-amd64-librw_d3d9-oal | x64`。运行库必须是 **MDd**（动态链接调试库），
否则链接 librw 会报重复符号。

### 运行

把 exe 放进带完整游戏资产的 GTA VC 目录，双击进主菜单；游戏内按 `M` 开调试菜单。

### 自动测试（推荐）

「启动直接进关卡 → 定时截图 → 自动退出」是复现一切效果的标准姿势：

```bash
# 核弹 + 全图破碎 + 10 s 复原
REVC_TEST_EXE=reVC-DestructTest.exe REVC_DESTRUCTTEST=1 REVC_DESTRUCT_NUKE=1 \
python build/run_watertest.py
```

输出 8 张 `watertest_01_0003s.bmp` … `08_0028s.bmp`，末行 `RESULT OK`。

完整链路、环境变量、卡顿归因方法见
[docs/00-project/architecture.md](docs/00-project/architecture.md)。

---

## 文档

**入口：[docs/README.md](docs/README.md)** —— 模块地图、按目标检索、迁移表。

文档按功能模块分目录，每目录一篇 `README.md` 作总览：

| 目录 | 内容 |
|------|------|
| [00-project](docs/00-project/architecture.md) | 目录结构、构建、测试链路、环境变量、卡顿归因 |
| [01-rendering](docs/01-rendering/README.md) | 卡通材质/角色、天空、灯光、爆炸特效、阴影终止 |
| [02-performance](docs/02-performance/README.md) | 万人同屏成本模型与 VAT 方案 |
| [03-characters](docs/03-characters/README.md) | 沙滩人群、纸片人动画 |
| [04-weapons](docs/04-weapons/README.md) | 核弹、空投、无人机雨、黑洞、粘手修复 |
| [05-destruction](docs/05-destruction/README.md) | 雕刻、坍塌、沉没、核爆波前、复原 |
| [06-vehicles](docs/06-vehicles/README.md) | 客机实体化、气动、Voronoi 解体 |
| [07-gameplay](docs/07-gameplay/README.md) | 通缉、阿帕奇、坦克、蓝圈、炮击 |

---

## 已知问题

| 问题 | 状态 |
|------|------|
| 核弹期间偶发 47–51 ms 单帧尖峰 | **已归因**：破坏系统只占 4.7–6.1 ms，其余在 D3D9 上传/`Present` 侧 |
| 太阳阴影 | 已终止，默认关闭 |
| 卡通材质只有测试场景（8 个球），未套用到世界建筑 | 设计边界 |
| 卡通角色是静态姿势，无骨骼动画 | 设计边界 |
| 纸片人脚底滑动 / 根位移发散 | 待 playtest |
| 一辆车爆炸按 9 m 半径切建筑立面，偏重 | 可选调优 |
| 破坏不存档 | 设计如此，本次关卡内有效 |
| 偶发崩溃，栈落在 librw 的 D3D9 资源路径：船水花 `lockVertices`、splash 贴图 `rasterNumLevels`、EnvMap `setDepthSurface` | **已定位到层，未修**：三处都是"D3D 资源指针失效"（全屏独占 + 设备丢失），与破坏系统无关；崩溃时根目录写 `reVC-crash.txt`，带完整调用栈 |

---

## 致谢与许可

上游 [reVC](https://github.com/GTAmodding/reVC)（GTA VC 反编译）、
[librw](https://github.com/aap/librw)（RenderWare 重实现）、
[xiph/ogg](https://github.com/xiph/ogg) / [opus](https://github.com/xiph/opus) /
[opusfile](https://github.com/xiph/opusfile)（音频解码）。

上游的态度原文照录：*"We don't feel like we're in a position to give this code a license.
The code should only be used for educational, documentation and modding purposes.
We do not encourage piracy or commercial use. Please keep derivate work open source
and give proper credit."*

本分支遵循同一原则：**仅供学习、文档与 mod 制作，不鼓励盗版与商业使用**。

---

## 附录：原始 reVC README（原文）

> 以下为上游 `GTAmodding/reVC`（miami 分支）README 原文，未作改动，供对照与追溯。
> 其中提到的下载链接、构建步骤、`config.h` 选项均指**上游**行为，
> 本分支的构建方式见上文「快速开始」。

<img src="https://github.com/GTAmodding/re3/blob/miami/logo.png?raw=true" alt="reVC logo" width="200">

## Intro

In this repository you'll find the fully reversed source code for GTA III ([master](https://github.com/GTAmodding/re3/tree/master/) branch) and GTA VC ([miami](https://github.com/GTAmodding/re3/tree/miami/) branch).

It has been tested and works on Windows, Linux and FreeBSD, on x86, amd64, arm and arm64.\
Rendering is handled either by original RenderWare (D3D8)
or the reimplementation [librw](https://github.com/aap/librw) (D3D9, OpenGL 2.1 or above, OpenGL ES 2.0 or above).\
Audio is done with MSS (using dlls from original GTA) or OpenAL.

We cannot build for PS2 or Xbox yet. If you're interested in doing so, get in touch with us.

## How can I try it?

- reVC requires game assets to work, so you **must** own [a copy of GTA Vice City](https://store.steampowered.com/app/12110/Grand_Theft_Auto_Vice_City/).
- Build reVC or download the latest nightly build:
  - [Windows D3D9 MSS 32bit](https://nightly.link/GTAmodding/re3/workflows/reVC_msvc_x86/miami/reVC_Release_win-x86-librw_d3d9-mss.zip)
  - [Windows D3D9 64bit](https://nightly.link/GTAmodding/re3/workflows/reVC_msvc_amd64/miami/reVC_Release_win-amd64-librw_d3d9-oal.zip)
  - [Windows OpenGL 64bit](https://nightly.link/GTAmodding/re3/workflows/reVC_msvc_amd64/miami/reVC_Release_win-amd64-librw_gl3_glfw-oal.zip)
  - [Linux 64bit](https://nightly.link/GTAmodding/re3/workflows/build-cmake-conan/miami/ubuntu-latest-gl3.zip)
  - [MacOS 64bit](https://nightly.link/GTAmodding/re3/workflows/build-cmake-conan/miami/macos-latest-gl3.zip)
- Extract the downloaded zip over your GTA VC directory and run reVC. The zip includes the gamefiles and in case of OpenAL the required dlls.

## Screenshots

![screen_ 1613087332](https://user-images.githubusercontent.com/1521437/107714111-f84f3200-6ccc-11eb-902e-d757481d579a.png)
![screen_ 1613086852](https://user-images.githubusercontent.com/1521437/107714115-fa18f580-6ccc-11eb-9de5-eb4cd04865d3.png)
![screen_ 1613086989](https://user-images.githubusercontent.com/1521437/107714103-f38a7e00-6ccc-11eb-88a3-c8c2033c51d6.png)
![screen_ 1613087193](https://user-images.githubusercontent.com/1521437/107714106-f4bbab00-6ccc-11eb-96a9-13821d9b9684.png)

## Improvements

We have implemented a number of changes and improvements to the original game.
They can be configured in `core/config.h`.
Some of them can be toggled at runtime, some cannot.

* Fixed a lot of smaller and bigger bugs
* User files (saves and settings) stored in GTA root directory
* Settings stored in reVC.ini file instead of gta_vc.set
* Debug menu to do and change various things (Ctrl-M to open)
* Debug camera (Ctrl-B to toggle)
* Rotatable camera
* Xinput controller support (Windows)
* No loading screens between islands ("map memory usage" in menu)
* Rendering
  * Widescreen support (properly scaled HUD, Menu and FOV)
  * PS2 MatFX (vehicle reflections)
  * PS2 alpha test (better rendering of transparency)
  * Xbox vehicle rendering
  * Xbox world lightmap rendering (needs Xbox map)
  * Xbox ped rim light
  * Xbox screen rain droplets
  * More customizable colourfilter
* Menu
  * More options
  * Controller configuration menu
  * ...
* Can load DFFs and TXDs from other platforms, possibly with a performance penalty
* ...

## To-Do

The following things would be nice to have/do:

* Fix physics for high FPS
* Improve performance on lower end devices, especially the OpenGL layer on the Raspberry Pi (if you have experience with this, please get in touch)
* [PS2 port](https://github.com/GTAmodding/re3/wiki/PS2-port)
* Xbox port (not quite as important)
* reverse remaining unused/debug functions
* compare Codewarrior build with original binary for more accurate code (very tedious)

## Modding

Asset modifications (models, texture, handling, script, ...) should work the same way as with original GTA for the most part.

Mods that make changes to the code (dll/asi, CLEO, limit adjusters) will *not* work.
Some things these mods do are already implemented in re3 (much of SkyGFX, GInput, SilentPatch, Widescreen fix),
others can easily be achieved (increasing limis, see `config.h`),
others will simply have to be rewritten and integrated into the code directly.
Sorry for the inconvenience.

## Building from Source  

When using premake, you may want to point GTA_VC_RE_DIR environment variable to GTA Vice City root folder if you want the executable to be moved there via post-build script.

Clone the repository with `git clone --recursive -b miami https://github.com/GTAmodding/re3.git reVC`. Then `cd reVC` into the cloned repository.

<details><summary>Linux Premake</summary>

For Linux using premake, proceed: [Building on Linux](https://github.com/GTAmodding/re3/wiki/Building-on-Linux)

</details>

<details><summary>Linux Conan</summary>

Install python and conan, and then run build.
```
conan export vendor/librw librw/master@
mkdir build
cd build
conan install .. reVC/master@ -if build -o reVC:audio=openal -o librw:platform=gl3 -o librw:gl3_gfxlib=glfw --build missing -s reVC:build_type=RelWithDebInfo -s librw:build_type=RelWithDebInfo
conan build .. -if build -bf build -pf package
```
</details>

<details><summary>FreeBSD</summary>

For FreeBSD using premake, proceed: [Building on FreeBSD](https://github.com/GTAmodding/re3/wiki/Building-on-FreeBSD)

</details>

<details><summary>Windows</summary>

Assuming you have Visual Studio 2015/2017/2019:
- Run one of the `premake-vsXXXX.cmd` variants on root folder.
- Open build/reVC.sln with Visual Studio and compile the solution.
    
Microsoft recently discontinued its downloads of the DX9 SDK. You can download an archived version here: https://archive.org/details/dxsdk_jun10

**If you choose OpenAL on Windows** You must read [Running OpenAL build on Windows](https://github.com/GTAmodding/re3/wiki/Running-OpenAL-build-on-Windows).
</details>

> :information_source: premake has an `--lto` option if you want the project to be compiled with Link Time Optimization.

> :information_source: There are various settings in [config.h](https://github.com/GTAmodding/re3/tree/miami/src/core/config.h), you may want to take a look there.

> :information_source: reVC uses completely homebrew RenderWare-replacement rendering engine; [librw](https://github.com/aap/librw/). librw comes as submodule of re3, but you also can use LIBRW enviorenment variable to specify path to your own librw.

If you feel the need, you can also use Codewarrior 7 to compile reVC using the supplied codewarrior/reVC.mcp project - this requires the original RW34 libraries, and the DX8 SDK. The build is unstable compared to the MSVC builds though, and is mostly meant to serve as a reference.

## Contributing
We have a [Coding Style](https://github.com/GTAmodding/re3/blob/master/CODING_STYLE.md) document that isn't followed or enforced very well.

Do not use features from C++11 or later.


## History

re3 was started sometime in the spring of 2018,
initially as a way to test reversed collision and physics code
inside the game.
This was done by replacing single functions of the game
with their reversed counterparts using a dll.

After a bit of work the project lay dormant for about a year
and was picked up again and pushed to github in May 2019.
At the time I (aap) had reversed around 10k lines of code and estimated
the final game to have around 200-250k.
Others quickly joined the effort and we made very quick progress
throughout the summer of 2019
after which the pace slowed down a bit.

Due to everyone staying home during the start of the Corona pandemic
everybody had a lot of time to work on re3 again and
we finally got a standalone exe in April 2020 (around 180k lines by then).

After the initial excitement and fixing and polishing the code further,
reVC was started in early May 2020 by starting from re3 code,
not by starting from scratch replacing functions with a dll.
After a few months of mostly steady progress we considered reVC
finished in December.

Since then we have started reLCS, which is currently work in progress.


## License

We don't feel like we're in a position to give this code a license.\
The code should only be used for educational, documentation and modding purposes.\
We do not encourage piracy or commercial use.\
Please keep derivate work open source and give proper credit.
