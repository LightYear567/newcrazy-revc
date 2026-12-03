# 地形破坏模块总览

爆炸在建筑墙面/地面留下**本次关卡内永久**的破坏，并能让整栋楼坍塌、沉没、甚至
被核弹的冲击波逐栋推平再复原。核心是**写时复制 + 局部球体雕刻**，不做全图预破碎。

---

## §0 TLDR

| 层 | 做什么 | 入口 |
|----|--------|------|
| 雕刻 | 球体切掉墙面三角形 + 补侧壁/背墙/楼板，生成 70 cm 碎屑与 1–5 m 大块 | `CarveEntity()` |
| 坍塌 | 十发火箭/按面积判定 → 失效面带 → 上段落体 → 触地破碎 → 逐段下压 | `DoCollapse()` / `UpdateCollapse()` |
| 沉没 | ≥15 m 的楼不下坠，整栋几何以 **2g/3 加速度**下沉，边沉边吐**实心方块**堆丘 | `SpawnSinkField()` |
| 核爆 | `power ≥ 400` 判定为核爆，破碎环 2.4 R（67 m）+ 影响环 9 R（252 m），波前逐栋推平 | `OnExplosion()` |
| 复原 | 爆炸后 **10 s** 全图恢复：几何、可见性、碰撞、alpha、碎块池 | `RestoreWholeMap()` |
| 合并 | 坍塌收尾把几百块碎块烘成**一份静态几何**，一棵废墟占 1 个 atomic | `MergeRubble()` |

设计细节、37 条踩坑、验证数据全在 [destruction-system.md](destruction-system.md)
（2400+ 行，先读它的 §0 TLDR）。

---

## §1 为什么不能整体预破碎

7,000 个建筑实体**共享少量模型几何**（`CSimpleModelInfo::m_atomics[0]`），
且 90% 的建筑一辈子不会被炸。全量 Voronoi 预破碎的显存与流式成本不可接受。
所以只在被炸的那一刻：

1. `RpGeometryCreate` 复制一份几何（**写时复制**，不改共享的那份）；
2. 在世界空间做球体裁剪，删掉球内三角形；
3. 沿裁剪边界补侧壁、背墙、按 `h/3.3` 估算的楼板；
4. `RpAtomicSetGeometry` 换上去，并给实体挂 `DESTRUCT_FLAG_CUSTOM_GEO`；
5. 同时克隆 `CColModel` 做形状匹配的碰撞覆盖。

---

## §2 关键参数（改手感先看这张表）

| 常量 | 值 | 作用 |
|------|-----|------|
| `RPG_HITS_TO_COLLAPSE` | 10 | 火箭/drone 命中按栋计数，第 10 发无条件整栋失效 |
| `COLLAPSE_HEAP_MAX_CM` | 600 | 废墟堆高上限；不设上限一座 25 m 的楼能堆出 50 m 塔 |
| `COLLAPSE_CLUSTER_CM` | 350 | 聚簇打包距离，一个 chunk 只装互相挨着的 4 块板 |
| `SINK_PILE_HEIGHT_PCT` | 10 | 沉没堆高 = 楼高 × 10 % |
| `SINK_PILE_OVERFLOW_PCT` | 112 | 石场半边长 = 占地半边长 × 112 % |
| `SINK_MAX_CHUNKS` | 2600 | 单栋沉没石块数（实测边长 5.49 m） |
| `SINK_TAIL_MS` | 400 | 咬完最后一层到合并之间的停顿 |
| `MAX_CHUNKS` | 20000 | 碎块池（约 27 MB BSS） |
| `NEAR_CHUNK_CAP` | 8000 | 近景常驻槽，超出部分走 far-LOD 环形槽 |
| `MAX_MERGE_TRIS` | 36000 | 超过则放弃合并（宁可留散块，也不要 40 ms 卡顿） |
| `NUKE_WAVE_MPS` | 700 | 冲击波前缘速度 |
| `NUKE_RESTORE_MS` | 10000 | 核爆后多久复原 |
| `DRONE_CARVE_RADIUS_CM` | 600 | drone 雕刻半径上限（6 m，不是火箭的 20 m） |
| `DRONE_CARVE_ENTITIES` | 2 | drone 单发最多碰 2 栋 |
| `DRONE_CARVE_PIECES` | 24 | drone 单发碎块预算 |

**速度单位**：`m_vecMoveSpeed` 是**米/20ms**，1.0 ≈ 50 m/s。给速度前 `/50.0f`。

---

## §3 症状 → 病因速查

改这个模块前先查表，这些都是已经踩过的坑，不要重新踩。

| 症状 | 病因 | 在哪修 |
|------|------|--------|
| 洞里能看见天空（穿模） | 只删了三角形没补面 | 补侧壁/背墙/楼板；受损 atomic 装双面绘制回调 |
| 碎块浮在胸口高度 | 8 块远隔的板打进一个 chunk，按最低那块落地 | `COLLAPSE_CLUSTER_CM` 聚簇打包 |
| 废墟几秒后消失 | 碎块 `floorZ` 写成 `-1e6`，地面查询失败就掉穿 | 传楼基高度做兜底 |
| 一栋楼的 320 块只剩 1 块 | 池满时按 `dieTime` 淘汰，永久废墟的 `dieTime` 全相等 | 按 `serial` FIFO |
| ≥15 m 的楼"碎成板"而不是下沉 | `staged` 与 `sinking` 都写 `phase`，后写的赢 | `staged = !sinking && ...` |
| 碎块全堆在半空 | 从包围球中心往下探地，停在半腰退台屋面 | `footZ` 沿 XY 外围打三圈 24 条射线取最低 |
| 大建筑免疫爆炸 | 雕过的实体被密度判据反复筛掉，越打越像壳 | 雕过的实体跳过判据 |
| 一排楼能打洞但不能塌 | Downtown 整排楼合并成一个 atomic（199×240 m），十发规则会把半个街区沉下去 | 世界 X/Y 跨度 > 130 m 只留洞 |
| 花坛/路缘板被折叠 | 高度 < 2.5 m 的模型也走坍塌 | 高度阈值，只吃洞 |
| 整张关卡变白模 | 抢了别人的着色器常量槽 | 本模块**不写任何 shader 常量** |
| 复原后建筑还是带洞 | `GetRwObject()` 返回的就是被雕刻的几何（与 atomic 共享） | 首次雕刻时保存 `originalGeo` 并 `addRef()` |
| 复原后半透明 | `CSimpleModelInfo::m_alpha` 全实例共享，隐藏期间没走 `IncreaseAlpha` | 恢复时强制 `m_alpha = 255` + 清 `bDistanceFade` |
| drone 一发拆掉一片楼 | 传 20 m/300 走火箭规则 → 9 栋 × 80 块 | drone 分支钳到 6 m / 2 栋 / 24 块 |
| 核弹波前同时全爆 | 波前时间按「总时长」平均分配 | 恒速前缘 700 m/s + 80 ms 提前量 |

---

## §4 复现 / 回归

```bash
# 基础：走位 + 炸墙 + 12 s 统计碎块分布
REVC_DESTRUCTTEST=1 python build/run_watertest.py

# 核弹 + 全图破碎 + 10 s 复原（最关键的一组）
REVC_DESTRUCTTEST=1 REVC_DESTRUCT_NUKE=1 python build/run_watertest.py

# 高塔整体沉没
REVC_DESTRUCTTEST=1 REVC_WATERTEST_POS=-300,1180,12 REVC_DESTRUCT_TOWER=1 python build/run_watertest.py

# drone 口径（验证十发规则与收窄后的范围）
REVC_DESTRUCTTEST=1 REVC_DESTRUCT_DRONE=1 python build/run_watertest.py

# 8 km 远距离碎块可见性
REVC_DESTRUCTTEST=1 REVC_DESTRUCT_FARSPAWN=1 REVC_DESTRUCT_FARPROBE=1 python build/run_watertest.py
```

**核弹组的基准数字**（当前版本）：

```
nuke done fell=63/64 far=5469/5572 far_pieces=54690 spread=4289ms
nuke restore why=timer damaged=63 hidden=5485
restore probe model=2190 vis=1 flags=0 tris=734 alpha=255
```

**性能判读**：看 `hiccup` 行的 `upd/scan/draw/spawn`，方法见
[../00-project/architecture.md](../00-project/architecture.md) §7。

---

## §5 已知边界

- 破坏**不存档**：`CEntity` 上两个 session-only 字段，退出关卡/读档即还原。
- 核弹的 41–46 ms 尖峰**不在本模块**（实测份额 4.7–6.1 ms），要查渲染上传侧。
- 坍塌浓烟已取消（2026-11-22 决定），`Destruction3D.cpp` 里没有任何烟雾代码。
- 合并后的废墟是临时模型，玩家重生时销毁、楼复原（`OnPlayerRespawn`）。
- 一辆车爆炸会按 `EXPLOSION_CAR` 的 9 m 半径切立面（忠实执行半径的结果，偏重，可调）。
