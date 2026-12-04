# 工程骨架：目录、构建、测试、卡顿归因

本文是**所有模块的前置知识**。只想知道某个玩法怎么做的，可以直接跳到对应模块目录；
要自己编译、跑自动测试、或排查"这帧为什么卡"，从这里开始。

---

## §0 TLDR

| 项 | 结论 |
|----|------|
| 项目性质 | [reVC](https://github.com/GTAmodding/reVC)（GTA Vice City 反编译工程）的个人魔改分支，仓库只含**源码 + 文档 + 脚本**，不含游戏资产 |
| 构建入口 | `python build/run_nuclear_build.py --name=<产物名>`，输出 `build/nuclear-build/<产物名>.exe`，需手动复制到游戏根目录 |
| 配置 | `Debug win-amd64-librw_d3d9-oal \| x64`（MDd 运行库，见 §3.2） |
| 运行前提 | 必须放在**自带完整游戏资产**的 GTA VC 目录里（`models/`、`audio/`、`data/` 等不入库） |
| 自动测试 | `REVC_TEST_EXE=<exe> <模块环境变量> python build/run_watertest.py`，启动直接进关卡、定时截图、31 s 退出 |
| 判定 | 控制台末行 `RESULT OK` + 8 张截图（`watertest_01_0003s.bmp` … `08_0028s.bmp`） |
| 调试菜单 | 游戏内按 `M`，各模块在菜单里有自己的分组 |
| 卡顿定位 | 看 `reVC-destruct.log` 的 `hiccup` 行：`upd` / `scan` / `draw` / `spawn` 四段已分开计时 |

---

## §1 目录结构

```
GTAVC/
├─ src/                     源码（唯一需要改的地方）
│  ├─ core/                 引擎主循环、Game.cpp、main.cpp、re3.cpp（调试菜单）
│  ├─ render/               渲染：Draw/Renderer/Particle/Water3D/Toon*/Clouds3D/Destruction3D…
│  ├─ weapons/              Explosion、NuclearBomb、NuclearBombFX、Drone、BlackHole…
│  ├─ vehicles/             Automobile/Plane/PlaneFracture（Voronoi 解体）…
│  ├─ control/              BeachNightlife、Traffic3D、MapLights3D、GameLogic…
│  ├─ entities/ peds/       CEntity/CPed 与实体池
│  ├─ modelinfo/            CBaseModelInfo/CSimpleModelInfo（几何共享的关键）
│  ├─ rw*.h, rw/ fakerw/    自带的 RenderWare 兼容层
│  └─ 下载源文件后修改的内容.txt   ← 首次搭工程的原始笔记（librw / lib / MDd）
├─ build/                   构建、测试、分析脚本（*.py / *.cmd / *.sh 共 76 个，入库）
│                           编译中间件与产物（nuclear-build/ 等）不入库
├─ tools/                   仓库级小工具（loc_stats.py 代码统计）
├─ docs/                    本套文档（见 docs/README.md）
├─ lib/                     预编译库输出位（librw 打包结果）
├─ vendor/                  librw / ogg / opus 等子模块（不入库，见 §2）
├─ premake5.lua / *.vcxproj 工程生成与 VS 工程
├─ CMakeLists.txt           CMake 构建（非主线，主线是 VS）
└─ 游戏资产（不入库）：models/ Audio/ anim/ data/ txd/ movies/ TEXT/ …
```

**约定**：模块新增文件基本都落在 `src/render/`、`src/weapons/`、`src/control/` 三处，
并在 `build/reVC.vcxproj` 里登记编译单元；新增 `.cpp` 忘了登记的表现是
「链接期找不到符号」，不是编译错误。

---

## §2 依赖

| 依赖 | 说明 |
|------|------|
| librw | RenderWare 的现代重实现。编译后把 `lib/` 放到工程 `lib/`，`rw.h` + 源码并入 `src/`（见 `src/下载源文件后修改的内容.txt`） |
| `vendor/ogg` `vendor/opus` `vendor/opusfile` | 音频解码，`.gitmodules` 里登记，需 `git submodule update --init` |
| `vendor/librw` | 同上 |
| DirectX 9 SDK | `d3d9` 后端 |
| VS 2019+ / MSBuild | 主线构建 |

仓库**不包含** `vendor/` 的内容（体积与许可证原因），拉下来后需要自己初始化子模块。

---

## §3 构建

### §3.1 一条命令

```bash
python build/run_nuclear_build.py --name=reVC-DestructTest
```

脚本做三件事：调 MSBuild 编 `Debug|x64`、把产物收到 `build/nuclear-build/`、
打印 `[build] exit=0 errors=0` 与产物字节数。**产物不会自动进游戏根目录**，要手动拷：

```bash
cp build/nuclear-build/reVC-DestructTest.exe .
```

### §3.2 MDd：必须用调试版运行库

`src/下载源文件后修改的内容.txt` 第 9 行：属性 → C/C++ → Code Generation →
运行库改 **MDd**（动态链接调试库）。改成 MT/MTd 会在链接 librw 时报一堆重复符号。

### §3.3 着色器门槛

`build/run_build.py` 会先跑 `build/check_toon_shader.py`，用 `fxc` 编译
`ToonShade3D` / `ToonChar3D` / `Clouds3D` 的 HLSL。**着色器语法错误不会让 C++ 编译失败**，
只会在运行时静默变白模，所以这道门槛是必需的，耗时 < 0.06 s。

---

## §4 运行

把 exe 放在**带完整游戏资产的 GTA VC 目录**（本工程根目录就是这种目录）。直接双击可进
主菜单；调试时用「启动直接进关卡」链路省掉菜单与读盘交互：

```bash
# 直接读档 userfiles/GTAVCsf1.b，进去就开始跑
reVC-DestructTest.exe -watertest
```

`-watertest` 会：加载存档槽 1 → 按固定时间点截图 → 到 `REVC_WATERTEST_DURATION`
（默认 31000 ms）自动退出。

---

## §5 自动测试链路（复现一切效果的标准姿势）

```bash
REVC_TEST_EXE=reVC-DestructTest.exe \
REVC_DESTRUCTTEST=1 REVC_DESTRUCT_NUKE=1 \
python build/run_watertest.py
```

| 输出 | 含义 |
|------|------|
| `watertest_01_0003s.bmp` … `08_0028s.bmp` | 3/5/8/12/16/20/24/28 s 八个时间点截图 |
| `DETECT_3S OK` | 3 s 时画面已进入关卡（不是黑屏/菜单） |
| `RESULT OK` | 8 张齐全 + 正常退出 |
| `reVC-destruct.log` / `reVC-nuclear.log` | 模块自己的日志（`Log()` 输出） |

**为什么必须这样测**：手工进游戏再跑去炸楼，每次只能看到一个瞬间；定时截图能把
「3 s 完整 → 8 s 碎裂 → 12 s 塌完 → 20 s 复原」整条时间轴固定下来做对比。

### §5.1 常用坐标与时段

| 环境变量 | 作用 |
|----------|------|
| `REVC_WATERTEST_POS=x,y,z` | 传送点（例：高塔 `-300,1180,12`） |
| `REVC_WATERTEST_HOUR` / `_WEATHER` | 固定时段 / 天气，排除光照变量 |
| `REVC_WATERTEST_DURATION` | 总时长 ms |
| `REVC_WATERTEST_FLY` / `_ALT` / `_PITCH` | 相机飞行、高度、俯仰 |
| `REVC_WATERTEST_SHOTS` / `_TIMESCALE` | 截图时间表 / 时间缩放 |

---

## §6 自动测试钩子（按模块）

每个钩子都是「进关卡后自动做一件事」的一次性开关，跑完自动退出。

| 模块 | 环境变量 | 做什么 |
|------|----------|--------|
| 破坏 | `REVC_DESTRUCTTEST=1` | 基础：走位、炸墙、12 s 后统计碎块分布 |
| 破坏 | `REVC_DESTRUCT_NUKE=1` | 28 m / 1000 power 核弹 + 全图破碎 + 10 s 复原 |
| 破坏 | `REVC_DESTRUCT_TOWER=1` | 高塔整体沉没（配合 `WATERTEST_POS=-300,1180,12`） |
| 破坏 | `REVC_DESTRUCT_SINK` / `_COLLAPSE` / `_FOOT` | 单测沉没 / 分级坍塌 / 楼基探测 |
| 破坏 | `REVC_DESTRUCT_DRONE=1` | drone 口径（20 m / 300）验证十发规则与收窄范围 |
| 破坏 | `REVC_DESTRUCT_FARSPAWN` / `_FARPROBE` | 8 km 远距离碎块可见性 |
| 破坏 | `REVC_DESTRUCT_PLAYERLAUNCH` | 主角被炸飞轨迹 |
| 破坏 | `REVC_DESTRUCT_POOL` | 压小碎块池，验证淘汰路径 |
| 核弹 | `REVC_NUCLEAR_AUTOTEST` / `_DIST` / `_WAVES` / `_PERIOD` | 核弹特效与多发连爆 |
| 武器 | `REVC_THROWTEST` / `_PRESS` / `_RELEASE` / `_FILL` / `_KEEPALIVE` | 手雷投掷（含对象池压满的失败路径） |
| 武器 | `REVC_BLACKHOLE_AUTOTEST` | 三洞 / 合并 / 吸入 |
| 武器 | `REVC_DRONE_AUTOTEST` / `_RAIN_AUTOTEST` / `_FEED` | 无人机 / 无人机雨 |
| 武器 | `REVC_GUIDED_AUTOTEST` / `_FARTEST` / `_DUMPCOL` | 制导火箭 |
| 渲染 | `-toontest` + `REVC_TOON_*` | 8 个材质球画廊（`run_toontest.py`） |
| 渲染 | `-chartest` + `REVC_CHAR_*` | 卡通角色（`run_chartest.py`） |
| 渲染 | `REVC_CLOUD_DEBUG` / `_DUMP` / `_FREEZE` | 天空云层 |
| 渲染 | `REVC_FXTEST` | 8 km 爆炸粒子 |
| 玩法 | `REVC_ARTILLERY_AUTOTEST` | 调试炮击 |
| 玩法 | `REVC_HITTEST` | 子弹命中车辆探针 |
| 诊断 | `REVC_SHADOWS=1` | 重新启用已终止的太阳阴影（默认关） |
| 诊断 | `REVC_SHUTDOWN_LOG` / `REVC_STATE_DIAG` / `REVC_RAIN_DIAG` | 退出 / 状态机 / 雨诊断 |

完整列表：`grep -rhoE '"REVC_[A-Z0-9_]+"' src/ | sort -u`（当前 133 个）。

---

## §7 卡顿归因方法

`Destruction3D.cpp` 里有一个常驻的帧耗时看门狗，超过 45 ms 打一行：

```
hiccup 47ms chunks=20000 nuke_jobs=5636 upd=3.4 scan=0.8 draw=1.9 merge=0.0 spawn=280 peak=3213 fail=0
```

| 字段 | 含义 |
|------|------|
| `upd` | `CDestruction3D::Update` 全耗时（积分 + 接触检测 + 坍塌 + 合并） |
| `scan` | `Render` 的可见性扫描 + draw list 构建 |
| `draw` | `RwIm3D` 提交（CPU 侧，不含 GPU 时间） |
| `merge` | `MergeRubble` 烘几何（含在 `upd` 内） |
| `spawn` | **卡住那一帧**投放的碎块数；`peak` 是窗口内峰值 |
| `fail` | 池满没放下的碎块数 |

**判读方法**：`upd+scan+draw` 就是破坏系统的份额。实测池满 20000 块、5636 个待处理
作业时这个份额是 **4.7–6.1 ms**；如果 `hiccup` 是 47 ms 而份额只有 5 ms，
剩下 40 ms 在别处（D3D9 上传 / `Present` / 流式加载），
不要去优化碎块——这条经验来自一次真实的误判，详见
[../05-destruction/destruction-system.md](../05-destruction/destruction-system.md) §7.2.16。

计时用 `CTimer::GetCurrentTimeInCycles()`（QPC），**不要用 `GetTickCount()`**：
后者 15.6 ms 粒度，比要测的东西还粗。

---

## §8 历史工程坑（改代码前必读）

| # | 坑 | 后果 | 规避 |
|---|----|------|------|
| 1 | 着色器常量寄存器是**全局设备状态** | 两个模块抢同一个槽 → 整张关卡变白模 | 各模块用私有区间：ToonChar PS c96–c109 / VS c112–c116；BuildingLight3D PS c64–c82 |
| 2 | `RpGeometry` 在同模型所有实例间**共享** | 直接改会炸掉全图同款建筑 | 写时复制：`RpGeometryCreate` 出新几何再 `RpAtomicSetGeometry` |
| 3 | `SetupEntityVisibility` 每帧按 LOD 换几何 | 覆盖雕刻结果 | 受损实体 `HasCustomGeometry()` 时跳过换几何 |
| 4 | `CWorld::TriggerExplosion` **完全不扫建筑** | 爆炸对建筑无效 | 在 `TriggerExplosion` 末尾回调破坏系统 |
| 5 | `CColModel` 也是共享的 | 改碰撞影响全图 | 逐实体 `GetColModel()` 覆盖 |
| 6 | `CWorld::ShutDown` 用全局 `delete` 释放池对象 | Debug 堆断言 | 见 [sky.md](../01-rendering/sky.md) §4 |
| 7 | `m_vecMoveSpeed` 单位是**米/20ms**（≈ ×50 得 m/s） | 速度给错 50 倍 | 写速度前 `/50.0f` |
| 8 | `CPed::ProcessControl` 对空中速度每帧乘 `Pow(0.95, TimeStep)` | 逐帧积分算不准抛物线 | 需要精确轨迹时按能量曲线赋速，别靠累加 |

---

## §9 编码约定

`CODING_STYLE.md` 是上游 reVC 的约定（大括号换行、`nil` 而非 `nullptr`、
成员 `m_` 前缀、全局 `ms_` 前缀）。本项目额外遵守：

- **注释解释"为什么"**，不解释"是什么"。凡是「这里本来会 X，所以改成 Y」的，
  把 X 的症状写清楚（例：`// 冻结在处理器的当前位置会变成一排立着的尖刺`）。
- **魔法数字必须带单位**（`_M` 米、`_MS` 毫秒、`_CM` 厘米、`_PCT` 百分比）。
- **日志用 `Log()`**，格式统一 `key=value`，便于 `grep`。
- 中文注释、ASCII 引号；`.bat/.cmd` 必须纯 ASCII + CRLF（否则 cmd 会乱码报错）。
