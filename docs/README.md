# 文档总索引

这是 **newcrazy-reVC**（reVC + 玩法/渲染魔改）的文档入口。文档按**功能模块**分目录，
每个模块目录下有一篇 `README.md` 作为总览（职责 / 入口源码 / 关键参数 / 当前状态），
详细设计、踩坑记录、验证数据放在同目录的具体文档里。

> 约定：每篇技术文档的 **§0 TLDR** 是结论速览，先读它；正文按 §序 展开。
> 文档里的路径一律相对仓库根目录。

---

## 模块地图

| 目录 | 模块 | 入口源码 | 状态 | 总览 |
|------|------|----------|------|------|
| `00-project/` | 工程骨架：目录、构建、测试链路、环境变量 | `build/`、`premake5.lua` | 稳定 | [architecture.md](00-project/architecture.md) |
| `01-rendering/` | 卡通材质、卡通角色、动态天空、远景灯光、爆炸特效 | `src/render/` | 在用 | [README](01-rendering/README.md) |
| `02-performance/` | 万人同屏性能方案（VAT + 实例化 + 帧率治理） | `src/render/Instance.cpp`、`src/control/` | 方案 / 部分落地 | [README](02-performance/README.md) |
| `03-characters/` | 沙滩人群分层、纸片人动画升级 | `src/control/BeachNightlife.cpp` | 在用 | [README](03-characters/README.md) |
| `04-weapons/` | 核弹、空投核弹、无人机雨、黑洞手雷、粘手修复 | `src/weapons/` | 在用 | [README](04-weapons/README.md) |
| `05-destruction/` | 地形破坏：雕刻、坍塌、沉没、核爆全图破碎、复原 | `src/render/Destruction3D.cpp` | 在用 | [README](05-destruction/README.md) |
| `06-vehicles/` | 客机实体化、飞行模型、Voronoi 解体 | `src/vehicles/` | 在用 | [README](06-vehicles/README.md) |
| `07-gameplay/` | 通缉增强、AI 阿帕奇、坦克、蓝圈炸弹、炮击 | `src/control/`、`src/peds/` | 在用 | [README](07-gameplay/README.md) |
| `img/` | 文档引用的截图（核爆、坍塌、废墟堆） | — | — | — |

---

## 按目标找文档

**我要先能跑起来**
→ [00-project/architecture.md](00-project/architecture.md) 的「构建」「运行」「启动直接进关卡」

**我要改渲染 / 觉得画面不像卡通**
→ [01-rendering/README.md](01-rendering/README.md)，再从 `toon-materials.md`（材质）或
`toon-characters.md`（角色）进去

**我要改武器手感 / 加新武器**
→ [04-weapons/README.md](04-weapons/README.md) 的「新增一把武器的接线清单」

**爆炸把楼炸出洞了但楼不塌 / 碎块浮空 / 废墟消失**
→ [05-destruction/README.md](05-destruction/README.md) 的「症状 → 病因速查」，再查
[destruction-system.md](05-destruction/destruction-system.md) 对应 §7.2.x

**帧率掉了，要定位是谁的锅**
→ [00-project/architecture.md](00-project/architecture.md) 的「卡顿归因方法」
（`hiccup` 日志的 `upd/scan/draw/spawn` 四段计时）

**要复现某个模块的效果**
→ 各模块 README 的「复现 / 自动测试」小节，命令都是
`REVC_TEST_EXE=... <环境变量> python build/run_watertest.py` 的形式

**游戏莫名崩溃 / 堆断言**
→ [01-rendering/sky.md](01-rendering/sky.md) §4（`CWorld::ShutDown` 用全局 `delete` 释放池对象）
与 [04-weapons/nuclear-bomb.md](04-weapons/nuclear-bomb.md) §6（爆炸卡死/崩溃）

---

## 文档规范

新增文档时请遵守：

1. **放进对应模块目录**，不要平铺在 `docs/` 根下。跨模块的放 `00-project/`。
2. **文件名用 ASCII slug**（`kebab-case.md`），中文标题写在正文第一行 `#`。
   原因：旧文档用中文文件名，跨文档引用一改名就全断，见下面的迁移表。
3. **必须有 §0 TLDR**，用表格给结论，不要让人读三千字才看到答案。
4. **写清 ≥ / ≤ / 单位**：本工程的坑大半是「0..255 与 0..1 混用」「单位/帧 vs 米/秒」
   这类量纲问题（`m_vecMoveSpeed` 的单位是米/20ms，见 `05-destruction/README.md`）。
5. **结论要带实测数字**（日志行、fps、块数），不要只写「已优化」。

---

## 迁移表：旧路径 → 新路径

2026-12 的整理把原先平铺在 `docs/` 下的 17 篇按模块重新编排，
所有内部引用已机械重写（`build/reorg_docs.py` 可复现）。旧链接按下表跳转：

| 旧文件 | 新路径 |
|--------|--------|
| `地形破坏系统方案.md` | [05-destruction/destruction-system.md](05-destruction/destruction-system.md) |
| `核弹武器方案.md` | [04-weapons/nuclear-bomb.md](04-weapons/nuclear-bomb.md) |
| `空投核弹武器方案.md` | [04-weapons/nuclear-airdrop.md](04-weapons/nuclear-airdrop.md) |
| `无人机雨武器方案.md` | [04-weapons/drone-rain.md](04-weapons/drone-rain.md) |
| `黑洞手雷武器方案.md` | [04-weapons/blackhole-grenade.md](04-weapons/blackhole-grenade.md) |
| `手雷武器粘手修复.md` | [04-weapons/grenade-sticky-fix.md](04-weapons/grenade-sticky-fix.md) |
| `卡通风格材质渲染测试.md` | [01-rendering/toon-materials.md](01-rendering/toon-materials.md) |
| `卡通角色贴图渲染方案.md` | [01-rendering/toon-characters.md](01-rendering/toon-characters.md) |
| `风格化动态天空方案.md` | [01-rendering/sky.md](01-rendering/sky.md) |
| `全地图远景灯光方案.md` | [01-rendering/lighting.md](01-rendering/lighting.md) |
| `动态建筑阴影终止记录.md` | [01-rendering/building-shadows.md](01-rendering/building-shadows.md) |
| `爆炸烟雾8km可见方案.md` | [01-rendering/explosion-vfx.md](01-rendering/explosion-vfx.md) |
| `海滩万人60帧方案.md` | [02-performance/beach-10000-60fps.md](02-performance/beach-10000-60fps.md) |
| `海滩人群修改总结.md` | [03-characters/beach-crowd.md](03-characters/beach-crowd.md) |
| `纸片人动画升级方案.md` | [03-characters/billboard-animation.md](03-characters/billboard-animation.md) |
| `客机修改总结.md` | [06-vehicles/airliner.md](06-vehicles/airliner.md) |
| `通缉增强与阿帕奇修改总结.md` | [07-gameplay/wanted-and-apache.md](07-gameplay/wanted-and-apache.md) |
