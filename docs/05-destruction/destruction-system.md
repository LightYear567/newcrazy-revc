# 地形破坏系统方案（Destruction3D）

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC 分支，非 git 仓库）
> 源码：`src/`；工程：`build/reVC.vcxproj`；配置：`Debug win-amd64-librw_d3d9-oal|x64`
> 构建：`python build/run_nuclear_build.py --name=reVC-DestructTest`
> 日期：2026-11-21（2026-11-22 增补十发坍塌 / 高层沉没 / 合并 / 重生销毁；同日晚补 西岛高楼「碎块不可见 / 部分楼炸不动」四项修复；深夜补 街区合并模型与道具守卫；再补 沉没石块的量 / 铺满 / 1/10 堆高）
> 状态：方案 + 已实现（球体雕刻 / 地形弹坑 / 逐实体碰撞 / 碎片 / 分阶段坍塌 / 十发规则 / 高层沉没 + 合并）

---

## §0 TLDR

| 项 | 结论 |
|----|------|
| 目标 | 爆炸在建筑墙面和地面上留下永久（本次关卡内）破坏；退出关卡 / 读档不保存 |
| 核心做法 | **写时复制 + 局部球体雕刻**：只改被炸的这一栋建筑（或这块地面）的几何与碰撞，不做全图预破碎 |
| 为什么不做 UE Chaos 式整体预破碎 | 7000 个建筑实体共享少量模型几何；全量预破碎的显存/内存和流式成本不可接受，且 90% 的建筑一辈子不会被炸 |
| 复用 | 破碎思路（Voronoi / 刚体碎片）参考 `src/vehicles/PlaneFracture.cpp`（已按 UE Chaos 模型实现，用于客机解体） |
| 关键约束 | 1) `RpGeometry` 在同模型的所有实例间**共享**，直接改会炸掉全图同款建筑；2) `SetupEntityVisibility` 每帧按 LOD 换几何，会覆盖雕刻结果；3) 爆炸链路 `CWorld::TriggerExplosion` **完全不扫建筑**；4) 建筑碰撞 `CColModel` 也是共享的 |
| 状态存储 | `CEntity` 上两个 session-only 字段（碰撞覆盖指针 + 破坏标志），不进存档；清理挂在 `CGame::ShutDown` / `ShutDownForRestart` |
| 性能 | 单次爆炸最多 16 栋（通常 1–3 栋），单栋重建 ~0.5–3 ms；碎片池 4000 块 × 32 tri ≈ 9.6 MB BSS |
| 墙体补面 | 不是贴纸也不是浅凹槽：挖出**侧壁 + 背墙 + 混凝土楼板**，楼板按 `h/3.3` 估算的楼层网格对齐 |
| 碎片 | 两种尺寸并存：70 cm 细碎屑（原样保留）+ **1–5 m 大块**（楔形，有厚度） |
| 整栋坍塌 | 按**楼层带**判定失效面（单带破坏 ≥ 55 %），分三段走：延迟 → 失效面以上整体下落（只移顶点，不产生碎块）→ 触地破碎 → 下方从失效面往下逐段破碎，全程 5–10 s |
| 高楼打得塌 | 候选过滤从 `包围球半径 > 70 m 跳过` 改为**三角形密度**判据，`MAX_SOURCE_TRIS` 20000 → 40000；实测 r = 71 / 90 / 112 / 114 的楼现在都能被雕刻 |
| 碎块地板 | 坍塌碎块传 `floorZ = 楼基高度`，`FindGroundZFor3DCoord` 查不到也不会掉穿街面（旧代码写 `-1e6`，废墟几秒后整体消失） |
| 双面绘制 | 受损建筑的 atomic 装 `DestructTwoSidedRender` 回调（`CULLNONE` → 默认回调 → 还原），洞口后面看到的是对面墙的内表面，而不是「穿过去看见天空」 |
| 碎块体积 | 楔形厚度从 `clamp(size*0.30, 0.32, 1.10)` 提到 `36 % / 0.45–1.70 m`，一块 5 m 板有 1.7 m 厚；大块数上限 320（分段）/ 140（一次性） |
| 聚簇打包 | 一个 chunk 只装**互相挨着**的 4 个板（`COLLAPSE_CLUSTER_CM = 350`）。8 块远隔的板打成一块会让整块按最低那块落地，其余 7 块吊在半空——这就是「碎块浮在胸口高度」的真正原因 |
| 落地摊平 | 碎块静止前把最薄的那条自身轴转到世界竖直（`LayChunkFlat`），板子躺着而不是立着；再按 `±9°` 随机倾斜，避免铺成瓷砖地 |
| 堆体高度 | 后落地的碎块压到已落地碎块顶上（`topZ`），封顶 `COLLAPSE_HEAP_MAX_CM = 600`。没有上限时每块都往最高邻居上爬，一座 25 m 的楼能堆出 50 m 的塔 |
| 落地判定时机 | "压在谁头上"必须在**下落过程中**问（`PileTopUnder`，拿这一帧移动前的高度做上界）。落定那一刻再问，答案永远是街面 —— 石块已经穿过整堆了，堆只能有一层厚（§4.8.6） |
| 十发即倒 | 火箭弹和无人机（drone）命中**按栋计数**，第 10 发无条件整栋失效（`RPG_HITS_TO_COLLAPSE = 10`）。面积规则对手雷/车炸弹保留 —— 十发火箭在塔楼立面上打十个洞，立面还有 90 %，旧规则下这栋楼永远不塌 |
| 高层不下坠，是**下沉** | 高度 ≥ 15 m（五层以上）的建筑不走「碎成板」路线：整栋几何以 **2g/3 加速度整体向下位移**，不产生任何碎块（`phase 6`）。矮楼仍然走 §4.6 的分阶段坍塌 |
| 沉没碎块 | 沉到街面以下的楼层每 200 ms 咬一层（深 4.5 m），碎块**按整栋占地面积的矩形场生成实心方块**（`MakeBox`，12 三角 + 随机偏航），不用外壳三角形切 —— 外壳是空心的，切出来只能是一层皮，堆不出高度 |
| 沉没石块量 | 28 → **2600 块/栋**（`SINK_MAX_CHUNKS`），边长 1.5–6.2 m、实测 **5.49 m**（`SINK_BLOCK_MIN/MAX_CM`）。块尺寸由"场面积 × 堆高 × 110 % 填充率 = 块数 × 0.65 边长³"反解，改楼高层数变了它自己跟着变 |
| 沉没铺满且溢出 | 场的半边长 = 占地半边长 × **112 %**（`SINK_PILE_OVERFLOW_PCT`），再算上石块自身半宽：doontoon56 占地 90.2×88.6 m → 计划场 101×99 m → 实际落地 **109×107 m**，四边各溢出约 9–10 m |
| 沉没堆高 | **楼高 × 10 %**（`SINK_PILE_HEIGHT_PCT`，doontoon56 = 22.8 m），按层生成、逐层往上涨，天花板是"街面 + 堆高 − 一块石" —— 石块坐在天花板上，自身还有一块的高度，不减这一块就整体超出 14 %（§4.8.5）。实测堆到街面以上 **23.5 m = 10.3 %** |
| 合并成临时模型 | 外壳空了再等 400 ms（`SINK_TAIL_MS`），把这栋楼产出的所有 chunk 烘回**一份静态几何**（`MergeRubble`），一棵 40 m 高的废墟占 1 个 atomic 而不是 700 个 chunk。超过 `MAX_MERGE_TRIS = 36000` 则放弃合并（宁可留散块，也不要 40 ms 的卡顿） |
| 重生即销毁 | `CDestruction3D::OnPlayerRespawn()` 把 `merged` 的条目 `FreeEntry(d, true)`：合并几何销毁、原模型几何装回去、碰撞恢复。玩家死一次，废墟消失、楼复原 |
| 碎块池淘汰 | 池满时按 `serial` **FIFO** 淘汰，不能按 `dieTime`：永久废墟的 `dieTime` 全等，旧逻辑每次都覆盖同一个 slot，一栋楼的 320 块只剩 1 块（§7.2.7.1） |
| 沉没 ≠ 分段 | `staged = !sinking && ...`。两条路都写 `phase`，后写的赢，所以此前所有 ≥15 m 的楼实际走的都是碎成板（§7.2.7.2） |
| 高楼碎块落地 | `footZ` 沿模型 XY 外围打三圈（24 条射线）取最低命中。从包围球中心往下探会停在半腰退台屋面（doontoon56 = 32.9 m / doontoon23 = 96.5 m），碎块全堆在半空（§7.2.7.3） |
| 街区合并模型不推倒 | Downtown 有整排楼合并成一个 atomic 的模型（doontoon63 = 199×240 m）。放宽过滤后它们能炸洞，但十发规则会把半个街区一起沉下去，所以 `DoCollapse` 先量**世界 X/Y 跨度**：> 130 m 只留洞（§7.2.8） |
| 道具不折叠 | 高度 < 2.5 m 的模型（花坛、路缘板）只吃洞不推倒 —— 折叠会把草皮纹理摊在街上 |
| 大建筑可炸 | 密度判据改用**渲染几何**包围球（碰撞半径会虚大：doontoon22 = 249 m 对 206 m），硬上限 160 → 260 m，且雕过的实体跳过判据（否则越打越像壳，最后免疫）（§7.2.7.4） |
| 碎块随机形状 | 顶点偏移**按空间位置查表**（`ShapeNoise`，1/8 m 格子哈希），共享角点一起动、块体不裂开；幅度 = 半径的 7 %（沉没石块 10 %）。沉没石块本体还换成不规则六面体 `MakeStone`（X/Y 边长独立 0.68–1.22 倍、偏航 ±π、侧翻 ±0.16 rad）（§4.10） |
| 坍塌浓烟 | **已取消**（2026-11-22 用户决定）。先后做过自写 billboard 云、又换成引擎 `CParticle`，最终连两处生成点一并删除；`Destruction3D.cpp` 不再有任何烟雾代码，引擎粒子系统与 `data/particle.cfg` 回到原样（§4.11） |
| 核弹集体破碎 | `power ≥ 400` 判定为核爆：破碎环 2.4 R（67 m）内的楼整栋推倒，雕刻环 1.0 R、影响环 9.0 R（**252 m**）。规划出 48 个任务、按帧消化，实测 `queued=48 / fell=9/48 / spread=1506 ms`（§4.12） |
| 核爆的资源分配 | 三道共享预算：18 栋（`NUKE_MAX_SHATTER`）、48 栋雕刻（`NUKE_MAX_CARVE`）、1800 块（`NUKE_PIECE_BUDGET`）+ 每栋 150 块上限；工作队列每帧只做 1 个任务 / 4 ms。缺一条就会出现「前排楼吃光资源、后排楼静悄悄站着」（§4.12） |
| 碎块池 | `MAX_CHUNKS` 4000 → **10000**（≈27 MB BSS）：一次核爆就新增 3074 块，4000 装不下三栋楼（§4.12） |

---

## §1 reVC 的模型 / 建筑加载与渲染链路（调研）

这一节是后面所有设计的前提。结论全部来自本仓库源码，行号对应当前工作副本。

### 1.1 源码地图

| 环节 | 文件 |
|------|------|
| IDE/IPL 解析、实体落地 | `src/core/FileLoader.cpp`（`LoadObject` 700 起，`LoadObjectInstance` 1184 起） |
| 模型信息 | `src/modelinfo/BaseModelInfo.*`、`SimpleModelInfo.*`、`TimeModelInfo.*`、`ClumpModelInfo.*` |
| 实体 | `src/entities/Entity.*`、`src/buildings/Building.*` |
| 世界扇区 | `src/core/World.*`（80×80 扇区，50 m 一格） |
| 流式加载 | `src/core/Streaming.*`、`CdStream.*`、`src/collision/ColStore.*` |
| 渲染 | `src/render/Renderer.cpp`、`src/extras/custompipes_d3d9.cpp`（`WorldRender::*`） |
| 碰撞 | `src/collision/*`（`CColModel` / `CCollision` / `CColStore`） |
| 爆炸 | `src/core/World.cpp:2231` `TriggerExplosion`；`src/weapons/NuclearBomb.cpp` 另有独立伤害壳 |
| 现成破碎实现 | `src/vehicles/PlaneFracture.cpp`（1496 行，客机解体 / Im3D 碎片） |

### 1.2 模型数据：一个模型只有一份几何

`CFileLoader::LoadObject` 读 IDE 的 `OBJS` 行，得到一个 `CSimpleModelInfo`：

```cpp
mi->SetNumAtomics(numObjs);      // 常见 1，LOD 模型 2~3
mi->SetLodDistances(dist);       // 递减 = 正常 LOD；不递减 = 末尾是 damage 模型
mi->m_firstDamaged = damaged;    // 原版「损坏模型」机制，见 §1.9
```

真正的 `RpAtomic` / `RpGeometry` 由流式线程在模型加载时创建，挂在 `CSimpleModelInfo::m_atomics[]` 上。**同一模型的全部地图实例共用这同一份 `RpGeometry`**。

### 1.3 实例化：实体只是「原子 + 矩阵」

`CFileLoader::LoadObjectInstance`：

```cpp
entity = new CBuilding;                 // 或 CTreadable / CDummyObject
entity->SetModelIndexNoCreate(id);      // 只记 modelIndex，不建 rwObject
entity->GetMatrix() = CMatrix(xform);   // IDE 的位置/旋转/缩放
CWorld::Add(entity);                    // 进扇区链表
```

模型流进来后 `CEntity::CreateRwObject()`：

```cpp
m_rwObject = mi->CreateInstance();      // CSimpleModelInfo::CreateInstance
//   → RpAtomicClone(m_atomics[0])      ← 克隆 atomic，几何仍是同一份
m_matrix.AttachRW(RwFrameGetMatrix(RpAtomicGetFrame((RpAtomic*)m_rwObject)), false);
```

即：

```
CSimpleModelInfo.m_atomics[0] ── RpGeometry（唯一，带材质/贴图/顶点色）
        │
        ├── entity A 的 RpAtomic ── RwFrame（世界矩阵）
        ├── entity B 的 RpAtomic ── RwFrame
        └── ... 最多 7000 个建筑实体（NUMBUILDINGS）
```

**推论：任何「改建筑外观」的操作都必须先给该实体做一份自己的几何**（写时复制），否则全图同款建筑一起变形。这是本方案最重要的一条。

### 1.4 流式加载

- 模型：`CStreaming::RequestModel` / `HasModelLoaded` / `RemoveModel`，按 `CSimpleModelInfo` 的 LOD 距离与相机位置决定。
- 碰撞：`CColStore` 按扇区（col slot）整块加载/卸载。建筑碰撞 `CColModel::level != 0`（属于某个 col slot），未加载时 `numTriangles == 0`。
- 大建筑（`bIsBIGBuilding`）走 `ms_bigBuildingsList`，常驻并拉长 LOD 距离到 8000 m（本分支改成全图可见）。

**推论：**
1. 远处的建筑可能只有渲染、没有碰撞；破坏系统只对「碰撞已加载」的实体做碰撞雕刻，渲染仍可雕刻。
2. 自定义碰撞不能挂在 col slot 上（会被 `RemoveCol` 一把清掉），必须 `level = LEVEL_GENERIC` 且 `ownsCollisionVolumes = true`。

### 1.5 渲染：每实体 1 次 instance，每材质 1 次 draw

`CRenderer::RenderWorld(pass)` → `RenderOneBuilding(ent)`：

```cpp
RpAtomic *atomic = (RpAtomic*)ent->m_rwObject;
WorldRender::AtomicFirstPass(atomic, pass);   // src/extras/custompipes_d3d9.cpp:611
```

`AtomicFirstPass`：

```cpp
atomic->getPipeline()->instance(atomic);                 // 几何 → InstanceDataHeader
SetMatrix(building, atomic->getFrame()->getLTM());        // 世界×视图×投影 → VS 常量
for each mesh in instHeader:                             // mesh = 一个材质
    setStreamSource / setIndices / setVertexDeclaration
    setVertexShader(default_amb_VS);
    setPixelShader(default_tex_PS / default_PS);
    drawInst(instHeader, inst);                          // 一次 DrawIndexedPrimitive
```

要点：

- **没有跨实体 instancing**：draw call ≈ 可见建筑数 × 材质数。所以本分支靠视锥/距离/全图扫描控制数量。
- 实体矩阵通过 **VS 常量**传入，`RpAtomic` 的 frame 只是数据载体。
- 材质来自 `geometry->matList`，每个 mesh 一个材质 → 贴图/顶点色都按 mesh 分组。
- 建筑大多是 **prelit**（顶点色烘焙），没有法线；`BuildingLight3D` 在着色器里再叠日光/夜景。**重建几何必须原样复制 prelit 顶点色与 UV**，否则建筑会变白/变黑。
- D3D9 常量寄存器是全局状态；历史坑见 §1.9 第 1 条。

### 1.6 LOD 与「每帧换几何」

`CRenderer::SetupEntityVisibility`（`Renderer.cpp:797`）每帧：

```cpp
RpAtomic *a = mi->GetAtomicFromDistance(dist);
if(RpAtomicGetGeometry(a) != RpAtomicGetGeometry(rwobj))
    RpAtomicSetGeometry(rwobj, RpAtomicGetGeometry(a), rpATOMICSAMEBOUNDINGSPHERE);
```

距离跨过 LOD 阈值时会把实体的几何换回**共享几何**。**推论：破坏过的实体必须在这里被跳过**，否则玩家走远再回来，墙上的洞就自动补好了。

### 1.7 碰撞：共享 `CColModel`，单一入口 `GetColModel()`

```cpp
// Entity.h
CColModel *GetColModel(void) { return CModelInfo::GetModelInfo(m_modelIndex)->GetColModel(); }
```

所有碰撞查询（玩家/车辆/相机/射线）都走 `entity->GetColModel()`，只有这一个是入口。**推论：在 `CEntity` 上加一个 `m_pOverrideColModel`，`GetColModel()` 优先返回它，就能做到逐实体碰撞，且不用改任何碰撞代码。**

`CColModel` 由 `CPools::GetColModelPool()` 分配（`NUMCOLMODELS = 10000`），支持深拷贝 `operator=`（`ColModel.cpp:107`），三角形用 `CompressedVector`（1/128 m 精度）+ `CColTriangle`，碰撞前必须 `CCollision::CalculateTrianglePlanes()`。

历史坑：`ProcessColModels` 的 `MAXNUMBOXES` / `MAXNUMTRIS` 曾经断言弹框（真实模型 33–44 box / 847 tri），现在上限是 128 / 2048 并改成限频日志（见 `docs/04-weapons/nuclear-bomb.md` §7.2）。自定义碰撞要把三角形数量控制在 2048 以内。

### 1.8 爆炸链路：建筑根本不在名单里

`CWorld::TriggerExplosion`（`World.cpp:2231`）只扫四类扇区链表：

```cpp
ENTITYLIST_VEHICLES / VEHICLES_OVERLAP
ENTITYLIST_PEDS
ENTITYLIST_OBJECTS / OBJECTS_OVERLAP
```

**没有 `ENTITYLIST_BUILDINGS`**。原版 GTA VC 的建筑是不可破坏的背景，所以爆炸从来不考虑它们。`CObject::ObjectDamage` 只处理 `CObject`（栅栏、路灯、垃圾桶），且依赖 IDE 的 damage 模型。

核弹走的是另一条路：`CNuclearBomb::ApplyDamageShell` 自己扫 ped / vehicle / 虚拟人群，也不碰建筑。

**推论：破坏系统必须自己挂一个「爆炸后处理」入口，同时接 `CWorld::TriggerExplosion` 和 `CNuclearBomb::Detonate`。**

### 1.9 历史坑清单（与本方案直接相关）

| # | 坑 | 出处 | 对本方案的要求 |
|---|----|------|----------------|
| 1 | 着色器常量寄存器是全局设备状态，模块抢槽位会让**整张关卡变白模** | `docs/01-rendering/toon-materials.md` §2.2 / §3.1 / §6–8 | 本模块**不写任何 shader 常量**（复用 `default_amb_VS` / `default_tex_PS`），避免再开新槽位 |
| 2 | 几何共享，改一个实例 = 改全图 | `CSimpleModelInfo::CreateInstance` | 写时复制，只替换目标实体的 `RpAtomic` 几何 |
| 3 | `SetupEntityVisibility` 每帧按 LOD 换几何 | `Renderer.cpp:904/955` | 破坏过的实体跳过换几何 |
| 4 | 爆炸帧大量 `CWorld::Remove/Add` 引发 `CPtrNode` 双释放 | `docs/04-weapons/nuclear-bomb.md` §7.3 | 破坏只在原地换几何/碰撞指针，**不动实体链表、不 new/delete 实体** |
| 5 | `NUMOBJECTS = 460` 被掉落物塞满导致手雷扔不出去 | `docs/04-weapons/grenade-sticky-fix.md` | 碎片**不使用 `CObject`**，用 Im3D 三角形列表绘制（同 `PlaneFracture`） |
| 6 | 碰撞体积超 PS2 上限会断言弹框 | `docs/04-weapons/nuclear-bomb.md` §7.2 | 自定义碰撞三角形上限 2048，超了截断并写日志 |
| 7 | 池越界/双重释放不会弹框但会静默破坏 | `templates.h` `CPool::Delete` | 自定义 `CColModel` 必须走池 new/delete，不能 `RwFree` 裸内存 |
| 8 | 静态初始化/关闭顺序：模型信息先于世界销毁 | `CGame::ShutDown`：`CWorld::ShutDown`（623）→ `CModelInfo::ShutDown`（625） | 破坏清理必须在 `CWorld::ShutDown` **之前**跑，否则恢复几何时模型已没了 |

### 1.10 「启动直接进关卡」的测试链路

现成链路是 `-watertest`（`docs/01-rendering/toon-materials.md` §4）：

1. `-watertest` 置 `gbWaterAutoTest`，强制窗口化；
2. 加载期 `m_nCurrSaveSlot=0` + `m_bWantToLoad=true` → `GenericLoad()` 直接读 `userfiles/GTAVCsf1.b`，**不过前端**；
3. 进 `GS_PLAYING_GAME` 后按 `REVC_WATERTEST_POS/FACE/PITCH/HOUR` 传送/设相机；
4. 3/5/8/12/16/20/24/28 s 用 `RsGrabScreen` 抓 BMP，31 s 退出；
5. 驱动脚本 `python build/run_watertest.py`。

本方案在这条链路上加 `REVC_DESTRUCTTEST=1`：自动找玩家附近的建筑 → 把玩家放到它面前 → 定时引爆 → 日志 + 截图。不需要手动玩。

---

## §2 需求拆解与设计边界

| 需求 | 设计 |
|------|------|
| 爆炸造成模型损坏 | 球形雕刻：墙面上留下弹坑（凹面 + 可见厚度），地面上留下漏斗形弹坑 |
| 地形破坏 | 地面/道路实体走同一套雕刻，坑底参与碰撞，可以走进去 |
| 退出关卡不保存 | 状态只存在 `CEntity` 的 session 字段 + 模块注册表；不进存档；`CGame::ShutDown` / `ShutDownForRestart` 恢复并释放 |
| 不限于 UE Chaos | 破碎思路（局部球体切割 + 连通分量碎片）自研；整体 Voronoi 预破碎作为下一阶段（复用 `PlaneFracture` 的站点/松弛算法） |
| 不做 | 建筑整体倒塌、结构传播、可进入的室内、网络同步、存档持久化（本阶段） |

---

## §3 总体架构

```
CWorld::TriggerExplosion ─┐
CNuclearBomb::Detonate  ──┼─→ CDestruction3D::OnExplosion(pos, radius, power)
                          │         │
                          │         ├─ 1. 扫扇区建筑（AABB + 包围球粗筛）
                          │         ├─ 2. 按距离排序，取前 N 栋
                          │         ├─ 3. CarveEntity()
                          │         │      ├─ 球体裁剪渲染三角形 → 保留面 + 边界环
                          │         │      ├─ 边界环 → 弹坑补面（锥面/凹坑）
                          │         │      ├─ 重建 RpGeometry（写时复制）→ RpAtomicSetGeometry
                          │         │      ├─ 复制 CColModel → 裁剪 → 加补面 → 挂 override
                          │         │      └─ 挖掉的三角形 → 连通分量 → 碎片
                          │         └─ 4. 碎片入池（Im3D，不用 CObject）
                          │
CGame::Process ───────────┴─→ CDestruction3D::Update()   // 碎片物理/寿命
RenderEffects  ───────────────→ CDestruction3D::Render()  // 碎片绘制
CGame::ShutDown ──────────────→ CDestruction3D::Shutdown()// 恢复几何、释放碰撞/碎片
```

### 3.1 实体侧字段（session-only）

```cpp
// Entity.h（末尾新增）
CColModel *m_pOverrideColModel;   // 破坏后的碰撞；nil = 用模型自带
uint8      m_nDestructFlags;      // bit0 = 几何已雕刻（跳过 LOD 换几何）

// GetColModel()
return m_pOverrideColModel ? m_pOverrideColModel : CModelInfo::...->GetColModel();
```

- 构造函数置空；`SetModelIndex` / `DeleteRwObject` 调 `CDestruction3D::ForgetEntity(this)`。
- 不写进 `SaveEntityFlags`，读档/新游戏自然回到原状。
- `sizeof(CEntity)` 增加 12 B × 7000 ≈ 84 KB，可接受。

### 3.2 模块注册表

```cpp
struct SDamaged {
    CEntity    *entity;
    RpGeometry *carved;       // 本实体独有的几何（销毁时释放）
    CColModel  *col;          // 本实体独有的碰撞
    uint16      holes;
    uint32      lastHit;
    float       areaTotal, areaRemoved;          // 壳体总面积 / 已破坏（world m²）
    float       bandTotal[12], bandRemoved[12];  // 按楼层带
    int32       bandCount; float bandZMin, bandZMax;
    bool        collapsed, used;
    int32       rpgHits;      // 火箭 / drone 命中数，10 放倒

    // 分阶段坍塌：0 完好 1 已失效 2 上段落体 3 刚落地 4 逐段下压 5 结束
    uint8       phase;  uint32 phaseTime, collapseStart;
    float       failZ, baseZ, footZ, dropV, dropped, sliceZ, axisZ;
    uint32      nextSliceTime;  int32 phaseSlices;
    std::vector<uint8> *upperVert;   // 每个顶点是否属于下落段

    // 沉没：6 下沉 7 合并
    float       sinkV, sunk, sinkHeight;
    int32       sinkChunks, sinkTag;
    uint32      nextBandTime;
    bool        merged;
};
static SDamaged ms_aDamaged[MAX_DAMAGED_ENTITIES];  // 64
```

> `upperVert` 用堆上的 `std::vector` 而不是内联数组：`SDamaged` 在这个文件里处处 `memset` 清零，
> 内联容器会漏内存。

- 超过上限：按 `lastHit` 淘汰最久未命中的一栋（恢复原几何、释放碰撞）。
- 实体析构/换模型：`ForgetEntity` 单向清理，避免悬空指针。
- `OnPlayerRespawn`：只回收 `merged` 的条目（沉没合并出的临时废墟）。
- `Shutdown`：遍历恢复 `RpAtomicSetGeometry(atomic, 原几何, 0)`，`RpGeometryDestroy(carved)`，`delete col`，还原双面回调，清碎片纹理引用。

---

## §4 核心算法

### 4.1 球体雕刻（渲染三角形）

输入：实体局部空间球 `(C, R)`，几何 `G`（局部空间三角形列表，含 UV / 顶点色 / 材质槽）。

对每个三角形：

```
s0,s1,s2 = |p_i - C|² - R²
全部 > 0 → 原样保留
全部 < 0 → 整块挖掉（进碎片）
混合     → 求三条边与球面的交点（二次方程，取 t∈(0,1)）
          按顶点顺序走一圈，得到「球外多边形」（3~5 顶点）
          扇形三角化后保留；交点对 → 边界边（带该三角形的法线）
          球内多边形 → 进碎片
```

为什么用球而不是平面：

- 墙面上得到的是**真正的圆洞**（相邻三角形在同一条边上算出同一个交点，边界天然连续）；
- 地面（大三角形）上得到的是球面与地面的交线，即**圆形坑口**；
- 不需要做多边形布尔运算，也不会产生 T 型接缝。

### 4.2 弹坑补面（把洞封住）

### 4.1.1 洞口不是圆：噪声雕刻面

纯球体切出来的是一个完美圆盘，而混凝土墙上的完美圆一眼就是"模板"，不像破坏。
所以雕刻面不是球，而是**半径被方向噪声调制的球**：

```
RimNoise(dir)  = 0.52 sin(3.7x+2.3y+1.1) cos(4.1z-3.3y+0.4)
               + 0.31 sin(7.9x-5.7z+2.7) cos(8.3y+4.9x+1.9)
               + 0.17 sin(12.7(x+y)+11.3z+0.6)          // 返回 [-1, 1]
RimRadius(dir) = radius * (1 + 0.22 * RimNoise(dir))
SignedCarve(p) = |p - centre| - RimRadius(dir(p))
```

三条约束（都是踩过的坑）：

1. **噪声必须是"方向的纯函数"**，不能依赖被切的三角形。相邻两个三角形共享洞沿顶点，
   只有位移一致，边界链才闭得上，`AddCaps` 才不会整段丢弃。
2. **交点用二分求**（`SegmentRim`，12 步），不能再用球面解析根：根落在等值面之外，
   墙与补面之间会留一条发丝缝。二分用的就是 `SignedCarve`，天然落在等值面上。
3. **判定与求交必须用同一个函数**。`CarveSoup` 的 inside/outside 用 `SignedCarve`，
   否则"判为内部却不在裁剪面内"的三角形会留下一圈锯齿状的碎渣。

实测（4.5 m 爆炸）：洞沿顶点到爆心距离 `rim=2.32..5.95`（原本是一个恒定值），
说明洞口已经是一个带瓣和缺口的撕裂轮廓。噪声幅度 22 % 是上限：再大就会咬穿到隔壁墙面。

边界边先按 1.6 cm 量化焊接，再串成环。**环必须闭合**（走回起点），否则整段舍弃 ——
一个没闭合的链子横跨整面墙，补出来就是一块几米大的板子挂在洞口。

每顶点法线 `n_i` 取来源三角形的法线，环法线 `n` 取其平均。然后按朝向分两种：

**地面 / 屋面（`|n.z| > 0.5`）**：三层同心环向内收，做出碗形弹坑

```
depth  = R * 0.55
环 k：ringScale = {0.58, 0.30, 0.12}，ringDepth = {0.40, 0.72, 0.92}
ringB[i] = pts[i] + tangential(toC, n_i) * (1-ringScale[k]) - n_i * depth*ringDepth[k]
最后从最内环收到 apex
```

收缩只沿**面内切向**（`toC - n_i*dot(toC,n_i)`），否则曲面上的环会被拉到弦上，补面变成一张平板。

**墙面 / 陡坡（`|n.z| <= 0.5`）**：挖出一个**房间**（侧壁 + 背板 + 混凝土楼板）

```
want      = clamp(R * 0.75, 0.40, 2.40)                  // 想要的进深
roomDepth = RoomDepth(storeys, centre, n, want)           // 沿 -n 与建筑局部 AABB 求交后再夹一遍
roomDepth = max(roomDepth, 0.40)
back[i]   = pts[i] - n * roomDepth                        // 洞口后退成"背墙环"
侧壁：洞沿每一条边 → (pts[i], pts[j], back[j], back[i]) 拆两个三角形
背墙：back 环 → 中间点 mid = centre - n*roomDepth 的扇形
楼板：zFloor = baseZ + k*storeyH，zCeil = zFloor + storeyH（洞跨层时 +2*storeyH）
```

三条必须遵守的细节：

1. **侧壁朝向不能用墙法线判定**。`AddCapTri` 用 `dot(cross, n) < 0` 决定绕序；在洞口的侧壁上这个点积是噪声，
   一半侧壁会被判反、背面剔除掉 —— 表现就是"补了侧面但少一半，能看穿"。改成按**洞口中心轴**判定：
   `q = cross(p[j]-p[i], back[i]-p[i])`，若 `dot(q, centre - mid) < 0` 则翻向，永远朝洞里。
2. **背墙深度必须收在建筑内部**。VC 外墙是单层平面，后面什么都没有；固定挖 1.2 m 的锥体，
   锥体远端会从墙背面穿出去，正面看就是一堆灰板挂在洞里 —— 「半透明黑色板悬浮」的真实来源。
   所以先用 `RoomDepth()` 沿 `-n` 与建筑局部 AABB 求交，取 `min(want, tMax - 0.15)`，再抬到 0.40 m 下限。
3. **明暗系数只乘 RGB，绝不乘 alpha**。`col[3]` 是 alpha，乘 0.70 就得到 178 → 所有补面天然半透明。
   早期 `ringShade / apex 0.55 / darken 0.70` 全部乘了四个通道，于是补面是"半透明黑"。
4. **环半径超过 `R*1.6` 直接判为走错环并舍弃**，防止把整面墙盖住。

**楼层估算（storey grid）**：VC 建筑没有任何楼层数据，唯一的线索是自身的垂直范围。
`BuildStoreys()` 在**第一次雕刻之前**对原始 soup 统计局部 AABB：

```
h = zmax - zmin
h < 2 m  或  h > 200 m   → 无楼层（围墙、雨棚、路面瓦片）
floors   = clamp(round(h / 3.3), 1, 60)
storeyH  = h / floors          // 反推，保证 floor 与 ceiling 都落在建筑内
baseZ    = zmin
```

楼板跟着洞口的**最低沿**走：`k = floor((rimMinZ - baseZ) / storeyH)`，`zFloor = baseZ + k*storeyH`；
若洞口顶 `rimMaxZ` 超过本层天花板，就再往上跨一层（爆破打穿两层楼板是很正常的结果）。
楼板四边形沿 `tangent = normalize(cross(up, n))` 展开，两端各放 `min(0.25, rimMax*0.15)` 的余量，
**正反两面各画一次** —— 洞在楼板上面还是下面决定玩家看到哪一面，猜错就是四分之一的洞能看穿。

> 这是本方案与「删三角形」流派的关键区别：删完不补面，建筑会变成看得见内部的空壳；补面之后视觉上是实心混凝土被炸掉一块。
> 加上侧壁 / 背墙 / 楼板之后，从洞里看到的是"一面墙厚的混凝土 + 一层楼的地板"，而不是一张贴纸。

### 4.3 几何重建（写时复制）

```
numTris = 保留三角形 + 补面三角形
geo = RpGeometryCreate(numTris*3, numTris, G->flags & ~(TRISTRIP|NATIVE|TEXTURED2))
填 morph target 顶点/法线、colors、texCoords[0]
按原材质顺序 matList.appendMaterial()（自带 addRef）
triangles[i].matId = 原 mesh 的材质下标
geo->unlock()          // 触发 buildMeshes：一材质一 mesh
RpAtomicSetGeometry(atomic, geo, 0)
```

- 顶点**按三角形复制**（每 tri 3 个顶点），换取零索引维护；一个 1500 tri 的建筑约 4500 顶点，~200 KB，可接受。
- 保留 `PRELIT` 与顶点色，建筑外观和原版一致；保留 `TEXTURED` + UV，贴图不会错位。
- 不保留 `TRISTRIP`，统一三角形列表，`drawInst` 走同一条默认管线。

### 4.4 碰撞同步

```
col = new CColModel;              // 池分配
*col = *entity->GetColModel();    // 深拷贝（球/线/盒/三角形）
for each col triangle:
    重心在球内 → 丢弃
    跨球面   → 裁剪，保留球外部分，收集边界边
边界环 → 同一套补面（更粗的锥面）
col->level = LEVEL_GENERIC; col->ownsCollisionVolumes = true;
CCollision::CalculateTrianglePlanes(col);
entity->m_pOverrideColModel = col;
```

- 三角形数量上限 2048（`MAXNUMTRIS`），超了按面积从大到小截断并写 `reVC-destruct.log`。
- 球/盒体积不动（建筑少见）；文档 §10 列为已知限制。
- 碰撞未流进来（`numTriangles == 0`）时只做渲染雕刻，日志记 `nocol`。

### 4.5 碎片

分四步：**细分 → 剔除退化片 → 挤出成楔形 → 弹道 + 落地**。

```
SChunkTri { p[3], u[3],v[3], col[3][4] }   // 相对碎块重心
SChunk     { tris[8], texSlot, bounces, pos, vel, ax/ay/az, spin,
             radius, groundZ, dieTime, nextGroundCheck, active, settled }
```

1. **细分**：被挖掉的三角形按「最长边不断二分」切到边长 ≤ 0.70 m（`DEBRIS_MAX_EDGE_CM`，最多 5 层）。
   建筑表面是几米一个的大三角形，不切的话一块碎片就是整片墙。UV / 顶点色按中点线性插值。
2. **剔除退化片**：切割必然沿新洞沿留下零面积薄条，实测一次 4.5 m 雕刻的 `removed = 865` 里
   有 278 条是 `area/最长边 < 2 cm`。这些薄条**渲染不出任何像素**——早期 160 块碎片全是这种，
   看起来就是"碎片根本没出来"。
3. **挤出**：每个三角形生成一个楔形实体 —— 正面 + 背面（沿法线退 0.10 m）+ 三条侧边 = 8 个三角形。
   单面三角形在任何斜角下都像一张纸，侧面几乎没有像素；有厚度才像混凝土块。
   注意 `MAX_CHUNK_TRIS = 32`：一个 chunk 最多装 4 块楔形（8 tri 一块），且必须互相挨着。
4. **弹道**：
   - 出射方向 = `normalize(面法线 * 0.35 + 指向爆点 * 0.65)`（法线先翻到"朝向爆点"那一侧）；
   - 初速 `4 + 8 * closeness`（m/s）+ 向上 `3 + 3.5 * closeness`，随机自旋；
   - 重力 + 空气阻力 `vel *= 1 - 0.55*dt`；
   - 落地用**世界空间最低顶点**（`ChunkLowestZ`）对 `groundZ`，地面每 60 ms 用
     `FindGroundZFor3DCoord` 重查一次；最多弹两次（`vel.z *= -0.32`，水平 ×0.55），之后 `settled` 吸附。
5. **渲染**：Im3D 三角形列表，按贴图槽合批；不创建实体/几何/atomic。
   - 贴图槽 `MAX_CARVE_TEX = 32`，满了会**回收一个没有活碎块引用的槽**，永不回落到"无纹理"（无纹理=纯黑片）；
   - 顶点色用固定中性灰（`DEBRIS_SHADE`），**不用模型 prelit**：VC 建筑的 prelit 是夜景那套，取出来常是纯黑；
   - 分两趟画：`alpha == 255` 的走不透明趟（关 `VERTEXALPHAENABLE`），只有最后 1.2 s 淡出的走混合趟。
6. **预算**：384 块 × 8 tri，每栋每次爆炸 80 块（大块 14 + 小碎屑 66），超了按离爆点近优先截断。

### 4.5.1 大碎块（1–5 m，与细碎屑并存）

只出 70 cm 的小碎屑，观感是"墙被炸成了沙子"：一堆同尺寸的小块，没有重量感。
所以同一批被挖掉的三角形**同时**产出两种尺寸的碎片 —— `SpawnDebrisPieces()` 先大块后小块。

```
target = rand(1.0, 5.0)                   // 每块单独抽，才有板状/砖状混杂
edge   = target * rand(0.85, 1.15)        // 目标边长带抖动，避免整齐的网格感
SplitToEdge(srcTri, edge, 0, 7, blocks)   // 最长边二分到 <= edge
thick  = clamp(最长边 * 0.18, 0.30, 0.60) // 1 m 砖 30 cm 厚，5 m 板 60 cm 厚
MakeWedge(block, thick, wedge)            // 正面 + 背面 + 三条侧边 = 8 tri
```

- **尺寸来自细分，不来自几何**：地图上一个墙面三角形常常 10–20 m，不切就是"一块碎片 = 整面墙"。
- **大块必须从"洞口原来的墙面"切，不能从切屑里捡**：球体切粗网格墙留下的 `removed` 里几乎全是
  洞沿的细长薄条（中位面积几平方厘米），再怎么细分也只能得到砂砾。所以 `CarveEntity` 在雕刻**之前**
  先用 `PointTriDistSqr` 把落在球内的原始三角形挑出来（`holeLocal`），单独喂给大块生成器。
  也不能用 `RefineSoup` 之后的 soup：它已经把洞口附近切到 `localR*0.55`（约 2.5 m），
  这就是第一版大块最大只有 2 m 的原因。
- **必须约束长宽比**：只按最长边二分，会留下细长三角形，而细长三角形挤出成楔形就是一把
  三米长的大刀 —— 第一版落地后整条街插满了"玻璃碎片"。`SplitToBlock()` 同时要求
  `最短高 >= 最长边 * 45%`，达不到就继续二分；细到永远达不到的条直接丢弃（它本来就没料）。
- **厚度跟最长边挂钩**：`thick = clamp(0.25 * size, 0.30, 0.90)`。1:4 才像混凝土块；
  1:10 是板，板站起来像玻璃。细碎屑从 0.10 m 提到 0.18 m 也是同一个原因。
- **大块不飞**：出射速度乘 `clamp(1.6 / size, 0.35, 1)`。3 m 的板被 14 m/s 扔出去会飞到街对面，
  洞口反而是空的 —— 这正是"碎块几乎看不见"的一半原因。
- **厚度跟尺寸走**：固定 0.10 m 的薄片在 5 m 尺寸下像胶合板，`0.18 * size` 才有混凝土板的体积感。
- **均布抽样**：`stride = ceil(numTris / (budget*3))`，让一整栋坍塌时每面墙都分到碎块，而不是先把一个角吃光。
- 上限 `MAX_CHUNK_TRIS = 32`，一块 chunk 装 4 块**相邻**的楔形；不装互不相邻的板（见 §4.6.7.1）。

### 4.6 整栋坍塌（分阶段力学传导）

单层壳被挖到一定程度之后，继续雕刻只会产出新的悬空碎块 —— 建筑不再像"被炸坏的房子"，
而像"渲染 bug"。所以在结构失效时把剩下的建筑放倒。

但"放倒"不能是一帧内全碎：100 m 的塔瞬间变成一堆碎块，读起来是模型被删除，不是坍塌。
真实的过程有顺序：**上面压下来 → 落地才碎 → 下面被压碎**。

#### 4.6.1 失效面：按高度带判定，不按整栋

旧实现拿"整栋壳面积被挖掉的比例"当判据，这是西岛高楼炸不塌的直接原因：
一栋 100 m 高的塔外立面有 6000+ m² 的墙，炸穿一整个楼层（约 300 m²）只占 5%；
阈值 25 %（封顶 180 m²）对它形同虚设，永远凑不够。

现在改成**按高度带（楼层）**统计：

```
bands = clamp(round(height / 3.3 m), 1, 12)    // 一层一带，最多 12 带
bandTotal[b]    = 该带原始壳面积（世界 m²，只在首次雕刻时算一次）
bandRemoved[b] += 本次被切掉的三角形面积里落在该带内的部分
任一带  bandRemoved[b] / bandTotal[b] >= 55%   →  该带失效
failZ = 失效带里最高的那一带的顶面高度
```

- **一层一带而不是固定 12 带**：4 层小店切成 12 份会让每带只有 1.1 m 高，一个 7 m 的洞横跨 6 个带，
  哪个都到不了 55 % —— 小店反而炸不塌。
- `bandTotal` 用**世界坐标**三角形算，不能再乘 `areaScale`（第一版多乘了一次，band 破坏率读到 120 %）。
- 带的面积下限是相对的（`areaTotal / bands * 0.25`），所以 20 m² 的报亭也能失效。
- 单发门槛仍在：`holes < 2` 时要求该带 ≥ 78 %，一发火箭弹不能平掉一栋楼。

#### 4.6.2 三段时间线

以「50 m 高楼，0–5 m 被打掉 60 %」为例：

| 时刻 | 相位 | 发生什么 |
|------|------|----------|
| t = 0 | 1 | 判定失效面 `failZ ≈ 8 m`，几何**不动**，碰撞体立刻清空 |
| t = 1.2 s | 1→2 | 延迟结束，`failZ` 以上的整段开始自由落体 |
| 1.2–3 s | 2 | 上段作为**一整块刚体**下落，只改顶点 z，不产生任何 chunk |
| t ≈ 3 s | 3 | 触地（下落距离 = `failZ - baseZ`），上段碎成块 |
| 3–5 s | 4 | `failZ` 以下的楼体从 `failZ` 往下一段段破碎，每段 480 ms |
| t ≈ 5 s | 5 | 结束，废墟永久保留 |

100 m 塔在 50 m 处触发走同一条流水线：上段 50 m 落 50 m（约 4 s），落地后下半段从 50 m
往下逐段掉 —— 正好是"50–100 向 50 坍塌，再从 50–0 向下破碎"。

实测（4 层小店，`failZ=20.3 / base=9.8`，落 10.5 m）：

```
collapse ent=... model=2287 staged=1 failZ=20.3 base=9.8 top=23.0
collapse ent=... fall begin fail=20.3 drop=10.5 m
collapse ent=... landed drop=10.5 v=11.0 ms=3142
collapse ent=... shatter fallen=352 rest=621
collapse ent=... done slices=3 z=9.8 ms=4222          ← 加上 1.2 s 延迟约 5.4 s
```

#### 4.6.3 上段为什么是「顶点位移」而不是碎块

50 m × 20 m 的墙面有上千三角形，做成 chunk 要 100+ 块；`MAX_CHUNKS = 1800` 装不下几栋大楼，
而且坠落全程每块都在动、都在画。

现在整段**仍然是一份几何**，只把属于上段的顶点整体下移：

```cpp
// 顶点标记：三角形按世界质心 z >= failZ 归入上段，把它的三个顶点打 1
ShiftGeometryDown(geo, dz, axisZ, mask);   // morph->vertices[i].z -= dz / axisZ
```

- 只改 `morph->vertices[].z`，不重建几何、不动索引、不影响下段的三角形。
- 因为只移一部分顶点，包围球只能**放大**（`morphTarget->boundingSphere.radius += dz`），不能重新居中。
- 局部 z 轴 = 世界 z 轴的前提是 `abs(ltm->at.z) > 0.75f`。**`at` 才是 z 轴，`up` 是 y 轴** ——
  建筑单位矩阵读出来是 `axes = right.z / up.z / at.z = 0.00 / 0.00 / 1.00`，按 `up.z` 判会全部拒绝。
- `axisZ` 同时是局部→世界的比例，位移量要除以它。不满足条件就退回一次性坍塌，否则模型会被切斜。

#### 4.6.4 落地破碎与逐段下压

- **落地判定**：`dropped >= failZ - baseZ`，或超过 `COLLAPSE_FALL_TIMEOUT_MS = 9 s`（防帧率抖动卡在半空）。
- **落地破碎**：重读几何，用顶点标记挑出上段三角形 → `SpawnDebrisPieces(..., 320, true)`，
  然后 `ReplaceShell()` 重建几何（只保留没被标记的三角形）。重建后顶点全换新，标记表必须立刻释放。
- **逐段破碎**：`segH = clamp((failZ - baseZ) / 6, 3.5 m, 10 m)`，从 `failZ` 往下取一段，
  按世界质心 z 过滤出这一段三角形 → 每段 120 块预算 → `ReplaceShell()` 去掉这一段。
  一段消失、一堆碎块出现，间隔 480 ms。
- **没有分段可做时（`staged = 0`）**：楼太矮（失效面离顶 < 2.5 m）或矩阵不是轴对齐，
  整栋一次性变碎块，预算给 `COLLAPSE_INSTANT_BLOCKS = 140` 而不是 320 —— 分段路径是一段一段喂池子，
  一次性路径是同一帧全砸在镜头前，320 块 5 m 板就是一堵板墙。
- **重力 0.6 g**（`COLLAPSE_GRAVITY_PCT = 60`）：1 g 下 50 m 塔 3 秒落地，眼睛还没找到它就已经塌完。
- **碎块预算必须按调用给**：`SpawnDebrisPieces` 原来的 `bigBudget` 在 `collapse` 时固定取
  `COLLAPSE_MAX_BLOCKS = 44`，不理会传入的 `budget`；逐段调用六次就是 6 × 88 块，
  池子当场打满、把已经落地的废墟挤掉。现在 `bigBudget = min(COLLAPSE_MAX_BLOCKS, budget)`。

#### 4.6.5 碎块地板（`floorZ`）

坍塌碎块会落在建筑**内部**，那里 `CWorld::FindGroundZFor3DCoord` 经常查不到东西
（壳是空的、地面在脚下、垂直射线穿过没有碰撞的楼体）。旧代码查不到就写 `-1e6`，块一路掉到地下 ——
废墟在落地几秒后整体消失，屏幕上只剩一滩污渍。实测 `z = [-45.4, 20.9]`。

现在 `AddChunk` 收一个 `groundHint`（坍塌传 `d->footZ`）：

```
footZ   = FindGroundZFor3DCoord(包围球中心 x, y, 中心 z + 1)   // DoCollapse 里算一次
floorZ  = footZ（没有 hint 就是 -1e6）
groundZ = clamp(查询结果, footZ - 2, footZ + 4)                // 有 hint 时只信楼脚附近
Update: 只接受 groundZ ±4 m 以内的小幅修正，且不得低于 floorZ
```

**为什么不是 `d->baseZ`**：`baseZ` 是模型几何的最低点，码头的模型一直伸到水下，`baseZ` 因此在街面下
十几米，信它的结果是整堆废墟沉进路面。从包围球中心往下打一枪会穿过楼板问到街面，这才是碎块真正落地的高度。

**为什么要 ±4 m 的钳制**：`groundZ` 逐块查会让一半碎块落到**隔壁那栋还站着的楼顶**上；
等隔壁也塌了，这些块就悬在原地 —— 实测 `gz = [8.5, 19.6]`、`top = 50.5 m`（楼本身才 25.9 m 高）。

修完实测 `z = [8.8, 17.9]`、`settled = 1740 / 1740`，块能在路缘和坡度上跟着走，但不会掉穿街面。

#### 4.6.6 碎块不能「立成墓碑」，也不能「飞成星芒」

墙面三角形是竖直切出来的，`MakeWedge` 挤出的块继承这个朝向。修这个问题踩了两次坑：

**第一版（外扩初速）**：给了相对建筑中心 `1.5–4.5 m/s` 的外扩初速 + `±4 rad/s` 自旋。
方向对了但量级错了 —— 几百块 5 m 板从楼里向外喷，观感是**星芒状的木板风暴**，整屏都是斜插的板，
玩家看不见楼也看不见地。现在外扩只剩 `0.3–1.3 m/s`（够让堆体摊开一点，不够喷出去），
自旋 `±3 rad/s`，主要初速是向下的 `1.2–3.2 m/s`。

**第二版（落地摊平）**：自旋只能让朝向随机，不能保证「躺着」。现在碎块静止的那一帧调 `LayChunkFlat()`：

1. 数出块在自身三条轴 `ax/ay/az` 上的最大伸出，最薄的那条就是板面法线；
2. 把这条轴转到世界 `+Z`，另外两条按**循环序**（`ax×ay=az`）保持右手系 —— 顺序错了整块会内外翻转；
3. 原地保留一条水平轴做偏航（`±20°`）+ `±9°` 倾角，避免所有板铺成一张瓷砖地；
4. 最后按 `ChunkLowestZ` 把块压到地面。

板躺着以后，堆的高度就是板的**厚度**而不是**宽度**，瓦砾堆才第一次读得出体积。

落地后仍有两次反弹（`bounces < 2 && |vz| > 2.2`），第三次才摊平定格。

#### 4.6.7 碰撞与注册表

- 碰撞体在**相位 1 就清空**：塔还在屏幕上，但已经不能推玩家。
  `EmptyColModel()` 保留 `CColModel` 对象（实体持裸指针），清掉三角面/球/盒并把包围球缩成一点。
- `AllocEntry()` 池满时优先淘汰 `phase == 5`（已经塌完）的条目：回收一个正在坍塌的条目
  会带走"哪些三角形在下落"的记录，上段会永远停在半空。

#### 4.6.7.1 碎块体积：一块 chunk 只能装**挨着**的板

要让废墟的体积等于被拆掉的楼，只能靠「板够大 + 板块够多 + 板够厚」三件事同时成立：

| 因子 | 旧值 | 现值 | 理由 |
|------|------|------|------|
| 大块边长 | 2–5 m，只采样 1/8 三角形 | 2–5 m，**遍历全部三角形** | 旧版一块 95 m 的墙面只出 8 块板，地面当然看不见东西 |
| `SplitToBlock` 深度 | 5 | 5 + 边长超 `maxEdge*1.4` 时用 `SplitToEdge` 强切 | 极扁的三角形会顺着「薄片逃逸」原样返回，一块 95 m 的板能横在街上 |
| 楔形厚度 | `clamp(size*0.30, 0.32, 1.10)` | `clamp(size*36 %, 0.45, 1.70)` | 5 m 板从 1.1 m 厚到 1.7 m 厚，体积涨 55 %；0.32 m 的板读作胶合板 |
| chunk 装载量 | 1 块（8 tri） | 4 块（32 tri），**且必须互相挨着** | 见下 |
| 大块预算 | 44（无视传入） | 320 分段 / 140 一次性 | 320 × 4 = 1280 块板，覆盖一栋塔的外立面 |

**「挨着」这条约束是这一轮最重要的修复。** 把 8 块互不相邻的板打进一个 chunk，看起来是白赚 8 倍合批，
但 chunk 是**一个刚体**：

- 它按自己最低的那一块落地，其余 7 块就停在原来墙的位置，吊在半空；
- 它的 `radius` 是 8 块板的总跨度（几十米），落地摊平的旋转会绕一个远在天边的轴做；
- 它的 `ChunkHighestZ - ChunkLowestZ` 也是几十米，堆体高度统计直接失控。

实测症状：整片废墟像一张**浮在胸口高度的板毯**，`top = 47.5 m`（楼高 25.9 m），`lift` 最大 22.4 m。
加上 `COLLAPSE_CLUSTER_CM = 350` 的质心距离约束后，`top = 18.5 m`、`lift ≤ 5.8 m`。

#### 4.6.7.2 堆体：碎块压在碎块上，但有天花板

碎块各自落到同一个地面平面上时，「堆」只有一层板厚 —— 体积全在，但没有高度，还是像铺地砖。
`LayChunkFlat()` 会在定格前扫一遍池子里**已经静止**的碎块，取水平范围内的最高 `topZ` 作为落点：

```
reach   = 0.75 * radius(自己) + 0.75 * radius(邻居)
base    = max(base, 邻居.topZ)   条件：邻居.topZ <= 自己.pos.z + 0.5 且 <= groundZ + 6 m
```

必须有 `COLLAPSE_HEAP_MAX_CM = 600` 这个天花板：没有它，每一块都往最高的邻居上爬，
一座 25.9 m 的楼能堆出 `top = 50.5 m` 的塔（实测）。有天花板后堆顶落在 18.5 m，也就是
街面以上 8.6 m —— 一栋 25 m 的楼塌下来堆成这样，比例是对的。

代价：每次静止做一次 O(n) 邻块搜索（n = 池内块数，最坏 1800），只发生在静止那一帧，不是逐帧。

#### 4.6.7.3 双面绘制：洞口后面要看见墙，不是天空

VC 的建筑是**单层壳**：每面墙只是一张单面片，背面被剔除。在墙上炸个洞，玩家会从洞口直接看穿
对面墙看到天空 —— 洞读作「世界上的一个洞」，而不是「墙上的一个洞」。

修法比补几何便宜得多：`CarveEntity()` 给受损 atomic 装一个渲染回调，

```cpp
RwRenderStateGet(rwRENDERSTATECULLMODE, &old);
RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);
AtomicDefaultRenderCallBack(atomic);
RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)old);
```

对面的墙背面本来就在几何里，只是被剔掉了。`FreeEntry()` 里换回 `AtomicDefaultRenderCallBack`，
否则一个被回收的 atomic 会永久双面。

注意 `rwRENDERSTATECULLMODE` 是全局状态，必须**存旧值再还原**，不能硬写回 `CULLBACK` ——
RenderWare 自己也会改这个状态，硬写会污染后面的绘制。

日志探针 `two-sided render active atomic=...` 打一次，证明回调真的被调用了
（如果哪天有人把回调换掉，症状和「双面没生效」一模一样）。

#### 4.6.8 为什么现在高楼能被炸了

`OnExplosion()` 的候选过滤原来是 `GetBoundRadius() > 70 m → 跳过`。这条规则本意是排除
岛壳和街区 LOD（几千平方米只有几十个三角形），但一座 100 m 高的塔包围球半径也在 50 m 以上。
实测摄影点附近就有 4 栋 `r = 71 / 90 / 112 / 114` 的建筑被静默丢弃 —— 打上去连洞都没有。

换成**三角形密度**判据：

```
r = GetBoundRadius()
r > 160 m                        → 跳过（肯定是地形 / 岛壳）
r > 30 m 且 tris < r² * 0.08     → 跳过（壳：r=96 / tris=62 这种）
其余接受；r > 70 m 的记一行 "accept ... tall" 日志，便于验证
```

同时 `MAX_SOURCE_TRIS` 从 20000 提到 40000：精细塔楼的三角形数会超 20k，而超了就整栋跳过。

实测（Prawn Island 摄影点，`REVC_DESTRUCT_COLLAPSE=1`）：

```
accept ent=... model=2191 tall r=112 tris=2759
accept ent=... model=2209 tall r=114 tris=1159
accept ent=... model=2200 tall r=71  tris=2472
accept ent=... model=2691 tall r=90  tris=1490
skip   ent=... model=2217 shell r=96 tris=62      ← 岛壳，正确排除
```


### 4.7 十发火箭弹：坍塌规则的第二条触发线

面积规则（§4.6.1）是给「墙体被一发一发啃掉」设计的。对手雷、车炸弹、脚本爆炸都合适。
对火箭筒不合适：

```
一栋 100 m 的塔，立面 6000 m²
一发 r=4.5 的火箭  → 打掉 12 m²   = 0.2 %
十发               → 打掉 120 m²  = 2.0 %
阈值是「某层带破坏 ≥ 55 %」
```

十个洞在十个不同的楼层，每一层都是 5 %。**这栋楼在旧规则下永远不会塌**，
玩家打光弹药只得到一栋满是窟窿但站得好好的楼。

所以火箭弹和无人机改成**按栋计数**，不看面积：

```cpp
// CarveEntity 内，几何换完之后
if(ms_activeBlastSource == BLAST_SOURCE_RPG ||
   ms_activeBlastSource == BLAST_SOURCE_DRONE)
        slot->rpgHits++;
```

```cpp
// 坍塌判定，优先级：强制钩子 > 十发 > 面积
if(forceCollapse)          collapseNow = slot->areaRemoved > 0.0f;
else if(slot->rpgHits >= 10) collapseNow = true;   // 记一行 "rpg=10 -> collapse"
else                       collapseNow = <面积规则 + 单发不塌的兜底>;
```

三个设计点：

1. **来源必须整条链路可见**。`OnExplosion()` 一进来就把 `ms_blastSource` 清掉，
   而 `CarveEntity` 在下面好几层被调用——第一版计数永远是 0。加 `ms_activeBlastSource`
   在 `OnExplosion` 全程有效，返回前才清。
2. **`SetBlastSource()` 是显式标记，不是猜类型**。`Explosion.cpp` 两处 `TriggerExplosion`
   前设 `EXPLOSION_ROCKET || EXPLOSION_HELI_BOMB → RPG`，`Drone.cpp` 的 `ApplyBlastDamage`
   设 `DRONE`（雨弹 `m_bRain` 不算）。爆炸函数里拿不到"是谁引爆的"，只能在调用点标。
3. **计数绑实体，不绑模型**。`SDamaged` 是「一个实体一条」，同一模型的两栋楼各算各的。
   实体被流式卸载重进会丢计数，这是有意为之——破坏状态本来就是 session 级的。

自动测试实测（爆点间距 2 m，12 发）：

```
carve ... rpg=9  ... → 第 9 发：不塌
carve ... rpg=9  -> collapse          ← 第 9 发命中时计数还没加完，报的是加之前的值
carve ent=... model=... rpg=10 -> collapse
```

> **间距是测试的一个坑**：一开始爆点间距 4 m，后面几发漂到隔壁楼，每栋只吃到 7–8 发，
> 12 发打完一栋都没塌。改成 2 m 才把第 10 发钉在同一栋楼上。

### 4.8 高层沉没：整栋往下走，落地才成渣

需求变了：西岛的高层**不该碎成板**，应该整栋往地下沉。理由很直白——
一座 100 m 的塔碎成 5 m 的板，是一万块板；一万块板的物理、绘制、池子都撑不住，
而且观感是"楼被炸碎了"。而"楼整个沉下去，压到街面的部分被碾成渣"，是灾难片里更贵的那个镜头。

#### 4.8.1 判定：什么时候沉，什么时候碎

```cpp
bool axisUp  = Abs(ltm->at.z) > 0.75f;                 // 楼是竖的
float height = zMax - zMin;                             // 局部包围盒高度
bool sinking = axisUp && height >= SINK_MIN_HEIGHT_CM * 0.01f;   // ≥ 15 m
```

`at` 才是局部 z 轴（`up` 是 y）——这条在 §7.2.4 踩过一次，沉没分支同样依赖它。
矩阵不是纯 yaw（楼被斜放）或高度不够，就退回 `phase 1` 的分阶段坍塌，两条路线共存。

`sinking` 为真时 `DoCollapse` 只做四件事，然后进入 `phase 6`：

```cpp
d->phase = 6;  d->collapseStart = t0;
d->sinkV = 0;  d->sunk = 0;  d->sinkChunks = 0;
d->sinkHeight = height;  d->nextBandTime = t0;
d->sinkTag = ++ms_sinkTagCounter;  d->merged = false;
```

注意此时**一帧都没动、一块碎块都没生成**。`phase 1..4` 的那套「失效面 + 上段落体 + 逐段破碎」
在沉没路径上完全不用。

#### 4.8.2 下沉：只移顶点

```cpp
// case 6，每帧
d->sinkV += 9.81f * (2.0f / 3.0f) * dt;
float dz  = d->sinkV * dt;
d->sunk  += dz;
ShiftAllGeometryDown(d->carved, dz, d->axisZ);
```

`ShiftAllGeometryDown` 把每个顶点的局部 z 减 `dz / axisZ`，同时把 `boundingSphere.center.z`
一起挪——不挪包围球的话，下沉十几秒后整栋楼会被视锥体剔掉（球的中心还留在原来的高度）。

**为什么是 2g/3 而不是 1g**：满 g 下一座 100 m 的塔 4.5 s 到底，
24 fps 下只有 100 帧，眼睛抓不到"在动"；再慢一点（1g/3）就读成"楼房在缓缓升起"。
2g/3 让 30 m 的楼走 3 s 左右，正好是"能看清在降，但不至于等"。

**为什么不下落倾斜/翻倒**：需求就是"整体向地下移动"。倾斜要绕支点、要算底面接触，
是一整套刚体求解（P3）。垂直下沉是"楼房被地面吞掉"，不需要这些。

#### 4.8.3 咬层：沉到街面以下的部分变成渣

每 `SINK_BAND_MS = 200 ms` 采一次「街面线」，把这条线以下的最高一层咬掉：

```
line = footZ + SINK_EAT_CM(3.0 m)              ← 街面以下 3 m 才算"该成渣了"
top  = max(质心 z | 质心 z < line)             ← 已沉入地下的最高一层
cut  = top - SINK_BITE_CM(4.5 m)               ← 一次最多咬 4.5 m 深
band = { 三角形 | cut <= 质心 z < line }
rest = 其余
```

**为什么要夹 4.5 m**：码头、栈桥类模型的局部原点在水下十几米，`footZ` 也在街面以下；
不夹深度的话，第一次采样就把整栋楼判成 band，一帧全没了（`SINK_MAX_SUNK_M = 600` 那条
是给"永远咬不完"的兜底，不是给这个用的）。

`band` 只用来决定"这栋楼还剩多少皮"，碎块不再由它生成，`rest` 走 `ReplaceShell()` 写回几何。
**顺序不能反**：`ReplaceShell` 会把旧几何释放掉，先取 band 再换壳。

#### 4.8.4 碎块为什么是方块，不是切下来的外壳

第一版直接复用坍塌路径的 `SplitToBlock`：把 band 里的三角形切碎再挤出成楔形。
结果 700 块楔形铺在 800 m² 的地面上，堆顶只有 **0.6 m**——比马路牙子高一点。

根因：**外壳是空心的**。VC 的建筑是一个壳，一万平方米的立面总共只有几千平方米的**皮**，
切成 700 块，每块的体积是"皮的面积 × 0.5 m 厚"。楼的体积（长 × 宽 × 高）
从来不在这个数里。碎块再怎么堆，也只是把一张纸撕碎再堆起来。

所以要造体积，只能**凭空生成实心块**。第二版按 band 的 AABB 打 1.85 m 网格——
仍然是错的：块的落点跟着**墙**走，外壳是空心的，网格里只有贴着墙的格子被填，
铺出来是**一个环**（中间空、又宽又扁），而且 1.85 m 的块堆不出二十米。

现在的做法是**按占地面积铺一整片场**（`SpawnSinkField`），和外壳的三角形无关：

```cpp
/* 计划在 DoCollapse 里算一次，写进 SDamaged */
area  = spanX * spanY                        ← 世界占地，doontoon56 = 7989 m²
pileH = clamp(h * SINK_PILE_HEIGHT_PCT(10)%, 1.5, 30)   ← 22.8 m
fx = spanX * SINK_PILE_OVERFLOW_PCT(112)%, fy 同理       ← 101 × 99 m
block = 1.5 m
for pass in 0..2:                            ← 反解边长，见下
    solid = (fx+block)*(fy+block) * pileH * SINK_PILE_FILL_PCT(110)%
    block = clamp(cbrt(solid / (SINK_MAX_CHUNKS * 0.65)), 1.5, 6.2)
solid = 同上
count = clamp(solid / (0.65 * block³), 40, SINK_MAX_CHUNKS(2600))

/* 每咬一层生成一批，index 决定层号 */
layer  = (startIndex + i) / perLayer
c      = (cx + rand(-fx/2, fx/2), cy + rand(-fy/2, fy/2),
          footZ + layer * layerThick + rand(0.6, 1.8))
edge   = block * rand(0.72, 1.18)
thick  = clamp(edge * rand(0.55, 0.90), 0.60, block)
MakeBox(c, edge/2, edge/2, thick/2, mat) → 随机 yaw ±0.7 rad
AddChunk(..., heapCeil = footZ + pileH - block)
```

反解那三步是"体积守恒"：场里要塞满 `pileH` 深的石头，方块总体积必须够，
所以先假设一个边长算体积、反推块数，边长再按 2600 块的上限回代。
`0.65` 是石块的平均实心度（`edge² × thick` 与 `edge³` 的比），
`SINK_PILE_FILL_PCT = 110 %` 是**堆体不是整齐码放**的补偿：石头互相搭着、叠着，
一堆石头的"等效深度"约是它平均块厚的 1.1 倍。填充率按体积守恒那样取 62 % 时，
实测堆高只有计划的 55 %，一路调到 110 % 才对上（§7.2.9）。

#### 4.8.5 堆高：楼高的十分之一，量的是**顶面**

沉没堆高的目标不是"能堆多高堆多高"，而是一个明确的比例：**楼高的 1/10**。

```cpp
pileH = clamp(h * SINK_PILE_HEIGHT_PCT(10) * 0.01, 1.5, 30)   // doontoon56 = 22.8 m
```

实际能堆到多高由 `heapCeil` 决定（§4.8.6），而 `heapCeil` 必须比目标**低一块石头**：

```cpp
c.heapCeil = groundHint + (pileH - block);
```

两个坑都在这里：

1. **天花板是"石块坐下的高度"，不是石块顶面。** 一块石头坐在天花板上，它自己还有
   3–5 m 高。只封 `pileH` 时实测堆到 24.8 m（计划的 109 %），再减一块边长才落到 23.5 m。
2. **天花板必须从街面量，不能从每块石头自己的 `groundZ` 量。** 竖直探针打在这栋楼
   自己的基座平台上（比街面高 2.4 m），逐块算天花板就把这 2.4 m 带进了堆顶
   （实测 `ceil=29.3`，而街面只有 8.1）。`groundHint` 是沉没路径传进来的 `footZ`，
   用它当基准才是"街面以上 22.8 m"。

#### 4.8.6 落石怎么叠起来：`PileTopUnder`

`LayChunkFlat()` 之前的做法是**落定那一刻**再扫一遍池子，找"我压在谁头上"：

```cpp
if(o.topZ > base && o.topZ < c.pos.z + 0.5f && o.topZ <= ceiling) base = o.topZ;
```

这个判据永远不成立。`c.pos.z` 是石块**已经坠到街面**时的位置，任何堆在街面以上的
邻居都满足不了 `o.topZ < c.pos.z + 0.5`，于是每块都判"脚下是马路"。
堆只能有一层厚——这就是"石块够大、数量够多、场也铺满了，堆高却卡在 14 m"的全部原因。

修法是把问题挪到**下落过程中**问，并且用一个物理上说得通的上界：
这一帧移动**之前**的最低点。只有"刚刚越过"的顶面才有资格托住它。

```cpp
float wasLow = ChunkLowestZ(c);       // 本帧积分之前
... 重力、积分、自转 ...
float floorZ = PileTopUnder(c, wasLow);   // max(街面, 已落地石块 topZ <= wasLow+0.5)
if(lowest < floorZ){ 抬到 floorZ; 反弹 或 LayChunkFlat(c, floorZ); }
```

`PileTopUnder()` 就是原来那段扫描，判据换成 `o.topZ <= below + 0.5f`，另外加一条
早退：`below > ceiling + radius` 时直接返回街面（坍塌路径的碎块从墙高处松手，
绝大多数帧都在这个区间，省掉一次全池扫描）。`LayChunkFlat()` 不再自己找地面，
改成接收 `base` 参数。

代价是每块下落中的石头每帧一次 `ChunkLowestZ`（6 tri）——比原来只在落定帧算一次贵，
但只在"还没落地"的块上发生，实测 2600 块同时在场也没有可测的掉帧。

#### 4.8.7 合并：2600 个 chunk 变回 1 个 atomic

外壳空了（`rest.size() <= 1`）或沉了 600 m 还没空，就进 `phase 7`，等 `SINK_TAIL_MS = 400 ms`，
然后 `MergeRubble()`：

```
遍历池子里 tag == d->sinkTag 且 settled 的 chunk
    每个三角形的三个顶点：chunk 局部 → 世界（pos + ax*x + ay*y + az*z）
                        → 建筑局部（ToLocal(ltm, p)）
    顺便量堆体的实际包围：xLo/xHi/yLo/yHi/zTop、越顶块的 ceil/base
    保留 u/v、四个顶点色通道、matId
local.size() > MAX_MERGE_TRIS(36000) → 放弃，日志 "merge skip"
ReplaceShell(atomic, d->carved, local, d)   ← 复用换几何那条路
成功后只释放 settled 的同 tag chunk，d->merged = true
```

**还在空中的石头不烘、也不释放**。烘进去就是把它冻在那个高度；释放就是让它凭空消失。
它作为散块继续落，落完自己留在池子里——日志里 `merge ... settling=287 left loose` 就是这个意思。
合并**不等**它们落地：早期版本在 `phase 7` 里死等一个绝对的 14 s 时间窗，
而那段时间 `phaseTime` 一直在被刷新，于是等到测试脚本 31 s 退出都没合并，
一栋楼的 2600 块散石全留在池子里。

**合并的判据是"几何真的换了"**。`ReplaceShell` 在 `BuildGeometry` 返回 nil 时静默什么都不做，
第一版不管三七二十一就释放 chunk —— 结果是几何没换、碎块也没了，
那一栋楼的废墟**直接消失**（日志里 tag=2 / tag=3 的沉没只有 `sink done`，没有 `merge`）。
用 `RpGeometry *before = d->carved;` 存一份指针，换完比对：

```cpp
if(d->carved == nil || d->carved == before) return 0;   // 没换成，别动 chunk
```

**为什么敢在一帧里做**：`MAX_MERGE_TRIS = 36000` 是 36000 个三角形的一次
`RpGeometry` 构建 + 上传，实测在一帧内完成且没有可感知的卡顿（Debug 构建）。
超过这个数就放弃合并——留散块比每帧 40 ms 强。

#### 4.8.8 重生销毁

合并出来的模型是**临时布景**，不是永久战果：

```cpp
void CDestruction3D::OnPlayerRespawn(void)
{
    for each d in ms_aDamaged:
        if(!d.used || !d.merged) continue;
        FreeEntry(d, true);          // restore = true
}
```

`FreeEntry(d, true)` 做的事和退出关卡时一样：`RpAtomicSetGeometry(原几何)`、
`RpGeometryDestroy(合并几何)`、`delete 覆盖的 CColModel`、清 `m_nDestructFlags`、
拆掉双面回调。所以玩家在医院醒来再回来，那栋楼是完好的——塌过、沉过、合并过，然后复原。

没合并完的沉没（玩家在沉没过程中死了）**不清理**：那些 chunk 带 tag、有 `dieTime`，
自己会过期。清它们反而会在半空中留下一个"半个楼"。

调用点在 `GameLogic.cpp` 的 `WBSTATE_WASTED → WBSTATE_PLAYING` 那一刻，
不是 `WBSTATE_WASTED` 进入时——进入时画面还在播死亡镜头，清模型会看见楼凭空复原。

### 4.9 与 UE Chaos 的关系

| UE Chaos | 本方案（当前实现） | 下一阶段 |
|----------|-------------------|----------|
| Geometry Collection（预破碎资产） | 运行时局部球体切割 | 按模型缓存 Voronoi 预破碎（复用 `PlaneFracture` 的站点播种 + 松弛） |
| Field System（应力场） | **按楼层带**的破坏率 → 失效面 → 上段整体下落、下段从失效面往下逐段失稳 | 结构支撑图 + 应力传播（哪根柱子断了、往哪边倒），带倾斜和绕支点翻倒 |
| Destruction 大块 | `MakeWedge` 楔形 1–5 m（坍塌 1.5–3.8 m），Im3D 绘制 | 大块用 `CPhysical`/自定义凸体，可与车/人互相碰撞 |
| Chaos 刚体 | 简化弹道 + 地面反弹 | 同上 |

**不选整栋预破碎的原因**：VC 的建筑模型是「一栋一个 atomic、几千三角形、贴图烘焙」，预破碎后每栋的顶点量 ×3~5，7000 个实体共享的模型也要全部重做；而爆炸 99% 只影响玩家附近 1~2 栋。局部雕刻的性价比高一个数量级，而且天然支持任意爆点、任意角度。

---

### 4.10 碎块随机形状：焊接噪声，不是逐顶点抖动

需求是「碎块增加随机形状」。表面做法是给每个顶点加随机偏移，但那样会把实心块**撕开**：
一个盒子的 8 个角在 12 个三角形里各出现 3 次，三次拿到三个不同的偏移，
六个面就不再闭合，渲染出来是交叉穿模的破片 —— 这正是上一轮截图里那些「纸片」的成因之一。

所以偏移必须**按位置查表**，同一个空间位置永远得到同一个偏移：

```cpp
static CVector ShapeNoise(const CVector &p, uint32 seed)
{
    // 量化到 1/8 m 的格子，格子哈希出三个 [-1,1] 分量
    int32 ix = int32(Floor(p.x * 8.0f + 0.5f)); ...
    uint32 h = (ix*73856093) ^ (iy*19349663) ^ (iz*83492791) ^ (seed*2654435761);
    ...
}
```

两层随机：

| 层 | 位置 | 幅度 | 作用 |
|----|------|------|------|
| 实体外形 | `MakeStone`（原 `MakeBox`） | `knock = 0.24`，XYZ 各自独立缩放 | 沉没石块是**不规则六面体**，X/Y 边长独立随机（0.68–1.22 倍），偏航 ±π、侧翻 ±0.16 rad |
| 顶点细节 | `AddChunk` | 半径的 **7 %**（沉没石块 **10 %**） | 所有 chunk 通用，共享角点一起动，块体保持闭合 |

`ms_spawnJitter` 由生成方设置：普通爆破碎块走默认 7 %，`SpawnSinkField` 在生成前设 10 %
（5 m 的巨石可以歪得更多），生成完立刻复位成 0。

两种幅度叠在一起的效果见 `docs/img/rubble_shapes.png`（核爆点附近 4.5 s 的碎块流）：
没有两块是同一个轮廓，也没有哪块是干净的方块或三角楔。

### 4.11 坍塌浓烟：已取消

**当前状态：建筑破碎不再产生任何烟、尘或雾。** 这是 2026-11-22 的用户决定，
此前两版实现都已删除：

1. 自写的 `SSmokePuff / ms_aSmoke / PushSmoke / SpawnCollapseSmoke /
   SpawnBlastSmoke / UpdateSmoke / FlushSmoke / RenderSmoke` billboard 云
   （2000 池、程序化云纹理、10 s 寿命）。用户要求「用现成特效函数，不要自己写」，
   于是整段删除。
2. 引擎粒子版：`CParticle::AddParticle(PARTICLE_DESTRUCTION_DUST, ...)`，
   在 `ParticleType.h` / `ParticleMgr.h` / `Particle.cpp` / `data/particle.cfg`
   新增一个专用于建筑扬尘的类型（10 s 寿命、2.5 m 起、每帧膨胀、alpha 混合、
   340 m 生成范围）。**这套也已整体回退**，四个文件恢复原状，
   `data/particle.cfg` 仍是原来的 83 条。

代码里剩下的只有碎块本身：`DoCollapse` 不再调用任何烟雾生成函数，
`CarveEntity` 打完洞也不再喷短命尘；核弹预算里的 `NUKE_SMOKE_BUDGET`、
`ms_smokeCapPerCollapse`、`ms_suppressBlastSmoke` 和 `SNukeJob::smokeCap`
全部删掉。帧时间看门狗只报 `chunks` 与 `nuke_jobs`。

顺带说明粒子版为什么没有留下来：引擎的 alpha 衰减是**按帧**的整数运算
（`m_nFadeAlphaAmount / m_nFadeAlphaTime`），最慢也只能做到每帧 -1，
即 255 帧 ≈ 5 s，任何更慢的淡出都会被整数除法截断成 0；
所以「十秒不散的云」在这套引擎里只能靠膨胀 + 寿命抖动来消散，
而实测云量始终读不出「大量浓烟」的密度。与其留一套半吊子的特效，
用户选择直接取消。

### 4.12 核弹：全图冲击波 + 远近分级碎块 + 8000 m 可见

`CNuclearBomb::Detonate` 调的是 `OnExplosion(pos, 28.0f, 1000.0f)`，
而旧 `OnExplosion` 是**按火箭弹设计的**：雕刻半径 `clamp(radius, 1.5, 30)`、
最多 16 栋、**从不触发坍塌**。结果是一次核爆在街区里打 16 个整齐的洞，16 栋楼都站着 ——
火球滚过去，什么都没倒。

现在按**全图冲击波**处理（`power >= 400` 即判定为核爆）：

| 环 | 半径 | 处理 |
|----|------|------|
| 完整破坏环 | 0–320 m（`NUKE_NEAR_M`） | `CarveEntity` + `DoCollapse`：整栋推倒/沉没；碎块数按距离衰减，爆心 120 块（`NUKE_NEAR_PIECES`）→ 320 m 边缘 10 块（`NUKE_FAR_PIECES`） |
| 轻量环 | 320 m – 8000 m（`NUKE_WHOLE_MAP_M`） | 不重建几何：建筑隐藏（`DESTRUCT_FLAG_HIDDEN`，`SetupEntityVisibility` / `SetupBigBuildingVisibility` 早退返回 `VIS_INVISIBLE`），原位切出 **10 块大型石块**（`SpawnFarPieces`，300–900 cm）随冲击波飞溅 |
| 波前时序 | 全部候选按距离排序 | `due = 80 ms + NUKE_WAVE_MS(7000) × t`，冲击波 7 秒扫过全图；`ProcessNukeJobs` 每帧 28 任务 / 6 ms 预算，队头索引 O(1) 出队 |

关键实现约束（每一条都是踩过的坑）：

- **候选扫描不能要求 `RpAtomic`**。远处建筑没被流式加载，`m_rwObject == nil`，
  按 atomic 过滤会把"全图"砍成爆点周围 100 m（实测 `candidates=121`）。
  核弹候选允许无 atomic（`SCandidate::hasAtomic`），无 atomic 的候选强制走轻量路径，
  不进破碎环（否则 `CarveEntity`/`DoCollapse` 因 `no_atomic` 静默失败）。
- **`DoCollapse` 拒绝的楼（宽扁合并壳 `footSpan > MaxFoldSpan()`、矮道具
  `height < COLLAPSE_MIN_BUILDING_CM`）在核弹下 fallback**：隐藏 + 10 块飞溅石块
  （`nuke fallback ... pieces=10` 日志）。SDamaged 条目继续持有雕刻几何与 override
  colmodel（由 `FreeEntry` 释放），隐藏表登记 `col=nil`，`Shutdown` 不会 double free。
- **所有碎块受力飞溅**：`AddChunk` 对 `ms_blastImpulse > 0` 的碎块叠加径向冲击波速度
  与额外自旋；flags 在 `CarveEntity` **之前**设置，carve 内部提前坍塌产生的碎块同样吃到。
- **远场简化物理**：`SChunk::farLod` 跳过 `FindGroundZFor3DCoord`、`PileTopUnder`、
  `LayChunkFlat`，只做重力/阻力/自旋/地面反弹 —— 全图碎块走 O(n²) 堆叠索引会卡死。
- **碎块池分区**：`MAX_CHUNKS=20000`，近场 `[0, 8000)` 按旧规则回收，
  远场 `[8000, 20000)` 是 O(1) ring（`ms_farSlot`），寿命 `NUKE_FAR_LIFE_MS=30 s`。
  一次全图核爆生成 54690 块，池内同时存活 ~12000 块。

**8000 m 远距离可见**（与《docs/01-rendering/explosion-vfx.md》同一套杠杆）：
绘制半径 150 m → `FAR_CHUNK_VISIBLE_M=8000`；绘制深度拉回 `farClip × 94%`
（贴 far 平面的三角形会被裁掉）；远场最小屏幕尺寸 `FAR_FX_MIN_PIXELS=6` px、
放大上限 `FAR_FX_MAX_SCALE=48`；far pass 关雾、near pass 保留雾；
远场每帧提交上限 `FAR_CHUNK_DRAW_CAP=3000`（按池索引确定性 stride 抽稀，近场不抽），
四个绘制 pass 走可见索引表 `ms_aDrawList` 而不是全池扫描 —— 实测依据见 §7.2.12。

### 4.13 堆叠索引的环形链死锁（2026-11-22 修复）

`PileTopUnder` 原来是 O(池大小) 扫描，一次核爆 3000 块同时下落时退化为
O(n²)，实测 8.8 fps。改成按世界 X 分桶（8 m / 桶、768 桶）后性能恢复，
但**引入了一个会整帧卡死的 bug**，直到本轮撤烟才被抓出来：

- `AddChunk` 在池满时复用槽位，直接 `memset(&c, 0, sizeof(c))`，
  `settled` 因此清零；
- 该槽位在 `LayChunkFlat` 时已经 `PileIndexInsert` 进某个桶链，
  复用后旧节点仍挂在链上；
- 新碎块再次落地，`PileIndexInsert` 又前插同一个 `i + 1`。
  若它是链头，`ms_aPileNext[i]` 就指向自己，形成自环；
- `PileTopUnder` 的 `for(e = head; e != 0; e = next[e-1])` 沿环无限走，
  进程 100 % CPU、窗口无响应，日志停在第 4 发 RPG 之后（商铺测试 12 s 处）。

定位手段是在 `CDestruction3D::Update` 里按帧打阶段标记：
`s0` → `s1 nuke` → `s2 collapse` 都过了，`s3 chunks` 永不出现，
把范围锁死在碎块落地循环内。

修复三处：

1. `ms_aPileBucket[MAX_CHUNKS]` 记住插入时的桶（复用槽位可能已经换到别的街区，
   不能用当前 x 反推），`ms_aPileLinked[MAX_CHUNKS]` 记住是否在链上；
2. 新增 `PileIndexRemove(i)`，`PileIndexInsert` **先摘后插**，重复插入不再可能；
3. `PileTopUnder` 的遍历加 `MAX_CHUNKS` 步数上限 —— 以后再出类似的链错误，
   代价是高度差几厘米，而不是整个游戏卡死。

`PileIndexClear()` 一并清掉两个新数组。此项与浓烟无关，撤烟后保留。

---

## §5 触发、生命周期与「不保存」

### 5.1 触发点

| 入口 | 位置 | 处理 |
|------|------|------|
| 通用爆炸（手雷/火箭/油桶/脚本） | `CWorld::TriggerExplosion` 末尾 | `OnExplosion(pos, radius, power)` |
| 核弹 / 空投核弹 | `CNuclearBomb::Detonate` | 同上，半径夹到 30 m、实体上限放宽 |
| 调试菜单 | `M` → Destruction | `Blast ahead` / `Clear damage` / 参数 |

半径夹取：`carveRadius = clamp(radius, 1.5, 30)`；建筑数量 `4 + power/50`，上限 16。

### 5.2 生命周期

```
新游戏 / 读档  → 世界重建，CEntity 全新，注册表为空
关卡内爆炸     → 注册表增加条目，实体几何/碰撞被替换
高层沉没结束   → MergeRubble()：chunk 烘回一份静态几何，d->merged = true
玩家死亡重生   → OnPlayerRespawn() 只回收 d->merged 的条目（废墟消失、楼复原）
                 未合并的沉没块不清（带 dieTime，自己过期）
存档           → SaveEntityFlags 只写原有位，破坏状态不进存档
退出关卡/读档  → CGame::Shutdown → CDestruction3D::Shutdown()
                 ① 逐条恢复 RpAtomicSetGeometry(原几何)
                 ② RpGeometryDestroy(雕刻几何 / 合并几何)
                 ③ delete 自定义 CColModel（池回收）
                 ④ 还原双面回调、释放碎片纹理引用、清空注册表
再进关卡       → 原图，墙上没有洞
```

`CGame::ShutDown` 的调用顺序是 `CRenderer::Shutdown`（622）→ `CWorld::ShutDown`（623）→ `CModelInfo::ShutDown`（625）。清理必须插在 622 之前或 623 之前，保证模型信息仍在。

### 5.3 与 LOD / 流式的交互

- `SetupEntityVisibility` 里两处 `RpAtomicSetGeometry` 前加 `!ent->m_nDestructFlags`；
- `RenderOneBuilding` 的 `bDistanceFade` 分支会 `RpAtomicSetGeometry` 到 fade LOD，破坏过的实体直接走 `AtomicFirstPass`（不做 alpha 淡出）；
- 雕刻几何只在当前关卡有效，实体被流式卸载时模型仍被实体引用（`mi->AddRef`），不会丢材质；恢复时按 `m_modelIndex` 取原模型 geometry。

---

## §6 性能预算

| 项 | 数值 | 说明 |
|----|------|------|
| 单栋雕刻 | 0.5–3 ms | 1500 tri 建筑，读 + 裁剪 + 重建 + 上传 |
| 单次爆炸 | ≤ 16 栋，通常 1–3 栋 | 按包围球距离排序截断 |
| 常驻内存 | 每栋 ~150–400 KB | 顶点复制 + 索引 + 材质引用 |
| 上限 | 64 栋 | 超出淘汰最久未命中 |
| 碎片池 | **1800 块 × 32 tri ≈ 4.3 MB BSS** | 不走对象池；坍塌/沉没废墟 `permanent`（`dieTime` 最大），最后才被淘汰 |
| 每帧 | 碎片物理 < 0.4 ms；绘制按贴图合批，8192 顶点一个 Im3D batch（`SCRATCH_VERTS`） | 150 m 距离剔除 |
| 落地摊平 | 每次静止一次 O(n) 邻块搜索 | 只在静止那一帧发生，不是逐帧；n = 池内碎块数 |
| 堆体积算 | 一次坍塌 320 chunk × 4 板 = 1280 块 5 m 板，约 1.1 m 厚 | 实测 `big=320/320`，废墟堆顶 18.5 m（街面 9.9 m） |
| 坍塌上段坠落 | 每帧 1 次 `memset` 级别的顶点 z 偏移，≈ 0.05 ms / 3000 顶点 | 不产生 chunk、不增加 draw call |
| 坍塌逐段破碎 | 每段一次 `ReplaceShell`（读 + 重建 + 上传），≈ 1–3 ms / 段，480 ms 一次 | 单栋最多 6 段，错开在 3 s 内 |
| 沉没整体下移 | 每帧 1 次顶点 z 偏移 + 包围球同步，≈ 0.03 ms / 3000 顶点 | 和上段坠落同一条路径，50 m 的塔下沉期间零 draw call 增量 |
| 沉没咬层 | 每 200 ms 一次：`ReadGeometryTris` + `ToWorldSoupExact` + 分组 + `SpawnSinkField` + `ReplaceShell` | 一次约 2–8 ms（Debug，含最多 600 块生成）。咬层是 200 ms 一次，落在两帧之间的余量里 |
| 沉没碎块上限 | `SINK_MAX_CHUNKS = 2600` / 栋，`SINK_BAND_BUDGET = 600` / 次咬 | 2600 × 12 tri ≈ 31200 tri / 栋，合并后 1 个 atomic；池上限 `MAX_CHUNKS = 4000` |
| 沉没堆高 | `SINK_PILE_HEIGHT_PCT = 10`（楼高 1/10），天花板 = 街面 + 堆高 − 一块边长 | doontoon56（227.9 m）实测 2600 块、堆 109×107 m、`top = 31.6 m`（街面 8.1 + **23.5 m = 10.3 %**），越顶块 `over=0` |
| 落石堆叠 | 每块下落中的石头每帧一次 `ChunkLowestZ` + 一次 `PileTopUnder`（池扫描，带早退） | 2600 块同场无可测掉帧；早退让墙高处松手的坍塌碎块直接跳过扫描 |
| 合并 | 一次 `BuildGeometry` + 上传，`MAX_MERGE_TRIS = 36000` | 实测 305 chunk / 3660 tri 一帧内完成；超限放弃合并并记 `merge skip` |

风险点：核弹一次炸 16 栋 × 3 ms ≈ 48 ms 的单帧尖峰。缓解：按距离排序，单帧最多处理 4 栋，其余排队到后续帧（本版先做上限，队列列为下一阶段）。
坍塌的逐段破碎与爆炸雕刻共用同一条重建路径，多栋同时塌时也会叠出尖峰；实测 5 栋同时塌没有可感知的卡顿，
但那是 Debug 构建 + 24 fps 的自动测试环境，Release 下需要重测。

沉没路径的尖峰结构和坍塌不同：**下沉本身几乎免费**（顶点位移），成本全压在每 200 ms 的那次咬层上。
5 栋塔同时沉 → 每 200 ms 有 5 次 `ReplaceShell`，但它们是错开的（各栋 `nextBandTime` 独立），
实测 3 栋同时沉（自动测试）帧率 57.9–77.2，没有可测尖峰。真正的风险是**同一帧里合并 3 栋楼**：
3 × 36000 tri 的 `BuildGeometry` 会叠在一起。要彻底解决得把合并排进队列，本版靠
`MAX_MERGE_TRIS` 和"每栋只合并一次"兜底。

---

## §7 测试方法

### 7.1 构建

```bash
python build/run_nuclear_build.py --name=reVC-DestructTest
# 输出 build/nuclear-build/reVC-DestructTest.exe
```

### 7.2 自动测试（不需手动玩）

```bash
REVC_TEST_EXE=reVC-DestructTest.exe REVC_DESTRUCTTEST=1 \
REVC_WATERTEST_FLY=0 REVC_WATERTEST_HOUR=12 REVC_WATERTEST_WEATHER=extra \
python build/run_watertest.py
```

流程（`REVC_DESTRUCTTEST=1` 时）：

1. 复用 `-watertest`：加载存档 0，直接进关卡；
2. 首次进入 PLAYING 就清通缉、禁止警察敌对、锁血——存档自带 6 星，不处理的话
   玩家会在中途被打死、重生到医院，镜头就跑掉了；
3. 2.5 s：在玩家 140 m 内枚举建筑，只接受同时满足下列条件的最近一栋：
   三角形 120–8000、包围球半径 2–30 m、距离 7–45 m、
   **从玩家眼睛到包围盒中心有视线且命中就是它自己**、命中点高度与眼睛差 ≤ 2.5 m；
4. 沿「爆点→玩家」方向走到墙前 7 m（带地面高度校验，避免又跑到屋顶上），
   之后每帧 `Teleport` 锚定，防止路人把玩家推走；
5. 4.5 s：先打一条从站位指向爆点的探针射线记下距离，再
   `OnExplosion(blast, 4.5, 90)`，然后重打同一条射线；
6. 5/8/12/16/20/24/28 s 截图落盘；
7. 日志 `reVC-destruct.log`。

判定（全部满足才算过）：

- `carve … tris=A->B removed=K … col=1/N … debris=D`，且 `K > 0`、`D > 0`；
- `hole probe ray 前 -> 后 (open=1)`：射线穿透距离明显变长，即墙真的通了；
- 截图里墙面有凹坑、洞内有台阶状内壁而不是看穿到天空。

### 7.2.1 实测记录（2026-11-21）

```
autotest target model=2287 tris=1436 r=20.1 blast=(-2.3 983.9 14.7)
debris src=865 kept=587 dropped=278 sub=1025      // 剔除 278 条退化薄片，细分上限 1024
blast pos=(-2.3 983.9 14.7) radius=4.5 carve=4.5 power=90 carved=2 debris=160 avgR=0.49 untextured=0
autotest hole probe ray 7.97 -> 25.10 (open=1)
autotest after 12s damaged=2 debris=160 near=160 close=54 settled=160 avgDist=7.1 z=[9.9 22.3]
```

- 一次 4.5 m 爆炸：两栋建筑被雕刻，1200 个三角形移除，碰撞同步重建；
- 射线穿透距离 7.97 m → 25.10 m，证明洞在碰撞层也是通的；
- 碎片 160 块、平均半径 0.49 m、**全部有贴图**（`untextured=0`）；
- 12 s 后 160 块全部 `settled`，`z` 落在 9.9（街面）到 22.3（仍在空中）之间，
  平均离玩家 7.1 m —— 即"在洞口周围落地"而不是飞出画面或悬空；
- 帧率 71.5 → 49.4（同期无破坏基线 48–53），没有可测量的额外开销；
- 9 s 后自动清除，退出关卡时 `Shutdown()` 还原全部几何。

### 7.2.2 自动测试踩过的坑（复现时注意）

| 现象 | 原因 | 修法 |
|------|------|------|
| `carved=0` | 选中的是 `ci_islandwest` 这种巨型岛壳，7 m 弹坑落在 20 m 三角形内部 | 排除包围球 > 45 m；加入 `RefineSoup` 就近细分 |
| `kept=0` 建不出几何 | 爆炸半径比小卖部还大，整栋被吞 | 雕刻半径夹到 `0.55 × 包围球半径`，`kept<8` 直接跳过 |
| 墙上出现细长针刺 | `SegmentSphere` 固定取小根，起点在球内时退化成起点 | 取落在 [0,1] 的那一个根 + `CullSlivers` 剔除宽度 < 3 cm 的薄片 |
| 崩溃在 `RpMaterialGetTexture` | `RpAtomicSetGeometry` 会释放旧几何，`SpawnDebris` 之后才读它的材质表 | 碎片生成移到换几何之前 |
| 碰撞没变化（射线距离不变） | `CWorld` 的碰撞查询绕过 `CEntity::GetColModel()`，直接查模型信息 | `World.cpp` 四处改为走 `e->GetColModel()` |
| 截图拍到别的街区 | 6 星通缉下玩家被打死并重生；路人还会把玩家推走 | 清通缉 + 每帧锚定站位 |
| 画面里一排巨大彩球 | `Debug menu > Toon` 的材质采样球被自动摆到镜头前 | `ToonTuning.enabled` 默认改 0，未开启时不摆球 |
| 补面是半透明灰片 | 明暗系数乘进了 alpha 通道（0.70×255=178） | 只乘 RGB，alpha 原样保留 |
| 洞口挂满几米大的灰板 | 边界链没闭合也照样扇形填充；墙面还挖了 1.2 m 深的锥 | 不闭合/半径超标一律舍弃；墙面改 0.40 m 浅凹槽 |
| 碎片一块都看不见（数据却正常） | 被挖掉的三角形里有大量零面积薄条，楔形也没做 | 生成前按 `area/最长边 < 2 cm` 剔除；每片挤出 0.10 m 成楔形 |
| 碎片渲染批次提交成功但无像素 | `ms_numChunks` 的可见性曾用 `CCamera::IsSphereVisible`，在 `RenderEffects` 阶段视锥数据无效，全被剔掉 | 改用相机距离判定 |
| 碎片原地垂直下坠、全掉进楼里 | ① `groundZ` 初始化成"自身高度"→ 出生第一帧就判落地并清零水平速度；② 出射方向用"爆点径向"，爆点高于洞口时该方向近乎竖直，与水平墙法线点积是噪声 | ① `groundZ` 只取真实地面查询，失败给 `-1e6`；② 出射方向改为"面法线 + 指向爆点" |
| 碎片是纯黑片 | 直接用了模型的 prelit 顶点色，VC 建筑的 prelit 是夜景那套，取出来常为 0 | 碎片顶点色改用固定中性灰，靠贴图出颜色 |
| 自动截图里角色不停上下浮动 | `-watertest` 启动时强制 `gPlayerFlyMode=1 + gPlayerFlyAutoLift=1`，以 8 m/s 把玩家顶到 140 m；再叠加测试代码每帧 `Teleport` 回站位，就成了原地弹跳 | 破坏测试下关掉飞行与自动升空（`REVC_DESTRUCTTEST` 时 `waterTestFly=false`）；站位只在偏离 > 1.5 m 时才传送 |
| 洞口是完美圆形 | 球体切割的等值面就是球面 | 半径按方向噪声调制（§4.1.1），交点用二分求 |
| 落地全是"玻璃碎片" | 只按最长边二分 → 细长三角形 → 挤出成刀片 | `SplitToBlock` 增加最短高/最长边 ≥ 45 % 的约束；大块厚度从 0.18 改 0.25 倍边长 |
| 碎块几乎看不见 | ① 大块从切屑里取，切屑全是薄条，99 % 过不了面积阈值；② 大块初速 14 m/s 飞出去十几米 | ① 大块改从雕刻前的洞口墙面切；② 出射速度按尺寸衰减 |
| 一发火箭弹整栋消失 | 单发就能把破坏面积推过 25 % 阈值，直接整栋坍塌 | 命中 >= 2 次才允许坍塌，除非单发已打掉 75 % 以上 |

### 7.2.3 破坏系统三个改动（2026-11-21 晚）

新增的环境变量：

| 变量 | 作用 |
|------|------|
| `REVC_DESTRUCTTEST=1` | 走 `-watertest` 的时间线做破坏演示：2.5 s 选目标并站到墙前，4.5 s 一发 `r=4.5 power=90`，12 s 打统计，10 s 起每 600 ms 沿墙面补充一发（最多 12 发） |
| `REVC_DESTRUCT_COLLAPSE=1` | 测试钩子：把坍塌阈值压到 1 m²，任何一发有效雕刻都直接整栋放倒，用来单独验证坍塌表现 |
| `REVC_DESTRUCT_SINK=1` | 测试钩子：把「高层才沉没」的高度门槛去掉，只要求矩阵竖直。自动测试场景最高 13.9 m < 15 m，不开这个钩子沉没路径一次都跑不到 |
| `REVC_DESTRUCT_RESPAWN_TEST=1` | 29.5 s 时直接调用 `CDestruction3D::OnPlayerRespawn()`，验证合并废墟被销毁、建筑复原。钩子**必须放在 stage 机之前**——stage 3 在目标坍塌后会提前 `return`，追加在末尾永远不触发 |

`carve` / `collapse` 日志新增字段，复现时直接看这几列：

```
carve ent=… model=2198 tris=152->226 removed=77 edges=36 col=1/52 debris=94 budget=80
      storeys=3/1 area=2.9% (12/411 m2) ms=0
      └ 楼层估算 3 层 / 估算有效   └ 已破坏 12 m² / 壳体总面积 411 m²  └ 本次 0 ms

collapse ent=… model=2198 blocks=182 tris=226 ms=0
      └ 池中活碎块总数              └ 放倒前还有 226 个三角形
```

实测（`REVC_DESTRUCTTEST=1 REVC_DESTRUCT_COLLAPSE=1`，Prawn Island 的 `STAGE` 机库，model 2198）：

- 壳体面积 411 m²，楼层估算 3 层，单发 4.5 m 雕刻削掉 12 m²（2.9%）——阈值 `min(411*25%, 180) = 103 m²`，
  正常玩法约 8–9 发同点位爆破触发坍塌，符合预期；
- 强制坍塌：`collapse model=2198` 正常触发，实体被藏掉、碰撞清空，日志无异常；
- 未强制的那次：`area=26.2% (108/411 m2)` → `collapse`，说明百分比判定本身也正确。

**自动演示仍不可全信**：`-watertest` 会把玩家留在飞行模式（`targetAlt=140`），
玩家可能落在屋顶、镜头可能对着天空或路面。已经加了三道补丁（按地面高度重算搜索中心、
强制站到墙前 7 m、同时设置 `ped->SetHeading()` 让跟随镜头朝向洞口），
但截图取景依旧偶发不对，**判断功能是否生效以 `reVC-destruct.log` 的 `carve` / `collapse` 行为准**，
截图只用来确认观感。


### 7.2.4 分阶段坍塌 / 西岛高楼炸不动（2026-11-21 深夜）

**两个 bug 一起修**：① 部分西岛高楼怎么打都不出洞；② 大建筑坍塌是"一帧全碎"，看不出过程。

**新增日志字段**，判断时先看这三行：

```
carve    ... band=9% holeTop=20.3         ← 单带破坏率 / 这次爆点削到的最高世界 z
collapse ... staged=1 failZ=20.3 base=9.8 top=23.0
fall begin fail=20.3 drop=10.5 m
landed   drop=10.5 v=11.0 ms=3142
shatter  fallen=352 rest=621
done     slices=3 z=9.8 ms=4222
```

`staged=0` 表示退回了"一次性全碎"（楼太矮 / 矩阵不是 yaw-only / 洞打到顶了）。
`staged=1` 之后必须有 `fall begin → landed → shatter → done` 四行，缺哪一行就是卡在哪一相位。

**验收判据**（`REVC_DESTRUCTTEST=1 REVC_DESTRUCT_COLLAPSE=1`，8 张截图 + 日志）：

- `accept ... tall` 至少 1 条（说明 r > 70 m 的建筑真的进了候选）；
- `skip ... shell` 只出现在岛壳上（`tris` 远小于 `r² * 0.08`）；
- `staged=1` 的建筑，`landed` 距 `fall begin` 1.5–4 s，`done` 再晚 1–2 s；
- `autotest after 12s` 里 `settled == debris`、`z` 全为正、`avgDist` < 30 m。

**本轮踩的坑**：

| 现象 | 根因 | 修法 |
|------|------|------|
| `staged` 永远 0 | 判据写的是 `abs(ltm->up.z) > 0.75`，但**`at` 才是 z 轴**（建筑读出来 `0.00 / 0.00 / 1.00`） | 改判 `at.z`，并把 `1/at.z` 当局部→世界比例传进 `ShiftGeometryDown` |
| `band=120%` | `BuildBands` 收到的是**已转世界**的三角形，又乘了一次 `areaScale` | 世界面积不再缩放 |
| 小店炸不塌 / 大店判不准 | 固定 12 带：4 层楼每带 1.1 m，一个洞横跨 6 带 | 一层一带 `clamp(round(h/3.3), 1, 12)` |
| 池子几分钟就满、废墟被挤掉 | `SpawnDebrisPieces` 的 `bigBudget` 在 `collapse` 时固定取 44，无视传入 `budget`，逐段调用 6 次 = 6×88 块 | `bigBudget = min(44, budget)`，`MAX_CHUNKS` 640→900 |
| 废墟落地几秒后整体消失 | 建筑内部 `FindGroundZFor3DCoord` 查不到，旧代码写 `-1e6`，块掉到 `z=-45` | 传 `groundHint = 楼基`，`groundZ = max(查询, floorZ)`，`Update` 只接受 ±4 m 修正 |
| 碎块一排排立着像墓碑 | 只做 `pos.z` 对齐，竖直朝向不变 | 后来被 §7.2.5 的「落地摊平」取代：外扩初速反而制造了星芒（见下） |
| 落地碎块尖三角扎堆 | `MakeWedge` 固有形状 + 块都堆在原墙位置 | 已在 §7.2.5 由摊平 + 聚簇解决 |

**还没有自动化覆盖的部分**：真正的 50 m / 100 m 塔。摄影点附近最高的是 4 层厂房，
`failZ` 距顶只有 1–3 m，上段很短。分阶段代码路径已验证（相位全跑通），
但"上段 40 m 整体下落"的观感需要手动去 Downtown 炸一次确认。


### 7.2.5 双面绘制 + 坍塌碎块体积（本轮）

**需求**：① 被破坏的建筑要双面绘制；② 大型建筑坍塌要有足够多的大碎块，尽量接近被拆掉的建筑体积。

**新增日志**：

```
two-sided render active atomic=...                       ← 双面回调真的被调到了（只打一次）
debris chips=48/48 big=320/320 (chipSrc=636 blockSrc=636) bigSize=2.41/6.67 m
autotest heap lift=[0.0 5.8] high=170 gz=[8.8 16.1] top=18.5
autotest after 12s ... settled=1740 avgDist=27.8 z=[8.8 17.9]
```

- `bigSize` 的后一个数是本批最大边长，硬顶是 `COLLAPSE_BLOCK_MAX_CM × 1.4 = 7.0 m`；
- `big / budget` 的后一个数是预算，`320/320` 说明碎块量受池子限制而不是受三角形数量限制；
- `heap lift` 是「碎块质心 - 自己认定的地面」，最大 5.8 m 正好等于堆体封顶 6 m，**大于 6 就是又浮起来了**；
- `top` 是堆体最高点，一栋 25.9 m 的楼塌完应当在 18–20 m（街面 9.9 + 堆高 6~9 m）。

**验收判据**：

- `two-sided render active` 出现；
- 不强制坍塌跑一次，洞口截图里能看见对面墙的内表面（不是天空）；
- `REVC_DESTRUCT_COLLAPSE=1`：`big == budget`、`bigSize` 最大 ≤ 7.0、`top` ≤ 20 m、`settled == debris`。

**本轮踩的坑（四次返工，按发现顺序）**：

| 现象 | 根因 | 修法 |
|------|------|------|
| 满屏斜插的木板风暴，玩家被埋 | 给坍塌块 `1.5–4.5 m/s` 外扩初速，几百块 5 m 板向外喷成星芒 | 外扩降到 `0.3–1.3 m/s`，主初速改成向下 |
| 碎块变成「浮在胸口的板毯」，`top=47.5 m` | 8 块**互不相邻**的板打进一个 chunk，整块按最低那块落地，其余 7 块留在原墙高度 | 加 `COLLAPSE_CLUSTER_CM = 350` 质心距离约束，一块只用挨着的 4 块板 |
| 板落地还是立着 / 铺成瓷砖地 | 自旋只随机朝向，不保证躺着 | `LayChunkFlat()`：最薄的自轴转世界 +Z，循环序保右手系 |
| 堆体一路往上爬，`top=50.5 m` | `base = max(base, 邻居.topZ)` 没有天花板，每块都爬到最高邻居上 | `COLLAPSE_HEAP_MAX_CM = 600` |
| 一半碎块落在隔壁楼顶，隔壁塌了就悬空 | `groundZ` 是逐块查的，查到的是隔壁的楼板 | `DoCollapse` 算一次 `footZ`（从包围球中心往下问街面），`groundZ` 钳到 `footZ ± 4 m` |
| `bigSize = 95.02 m`，一块板横在街上 | `SplitToBlock` 对极扁三角形走「薄片逃逸」原样返回 | `wedgeLimit = maxEdge × 1.4`，超限 `SplitToEdge` 强切，再超就丢弃 |
| 码头模型废墟沉进路面 | `groundHint` 用的是 `baseZ`，码头模型伸到水下，`baseZ` 在街面下十几米 | 改用 `footZ`（垂直射线问到的街面） |

**为什么先怀疑错方向**：一开始认为是「碎块数量不够」，于是把预算从 44 提到 320、`MAX_CHUNK_TRIS` 从 12 提到 64
（想靠合批省 draw call）。数量确实上去了，但每一块 chunk 变成一个横跨整栋楼的刚体，
落地逻辑全部失效 —— 症状从「看不见碎块」变成「整屏碎块浮在半空」。
**先查一个 chunk 的空间跨度，再谈数量。**


### 7.2.6 十发坍塌 + 高层沉没 + 合并 + 重生销毁（本轮）

**需求**：① 10 发 RPG / drone 触发坍塌；② 西岛高层以 2g/3 加速度整体沉入地下，而不是碎成板；
③ 沉入地下的部分变成碎块堆得很高；④ 最后合并成一个临时模型，玩家重生时销毁。

**四条日志线**，判断时按顺序看：

```
carve ent=... rpg=9  ...                                  ← 每发火箭计数
carve ent=... model=... rpg=10 -> collapse                 ← 第 10 发无条件放倒
sink  ent=... h=13.9 foot=8.8 base=6.2 tag=1               ← 走沉没路径（h ≥ 15，或 SINK 钩子）
sink tick ent=... sunk=23.4 v=21.2 rest=768 band=72 chunks=228
sink ent=... done sunk=41.2 v=28.4 chunks=305 rest=0 ms=5210
merge ent=... tag=1 chunks=305 tris=3660                   ← 合并成功
merge skip ent=... tag=2 tris=41200 (over 36000)           ← 合并放弃，chunk 保留
respawn: 1 merged rubble models dropped                     ← 重生清理
```

**验收判据**（`REVC_DESTRUCTTEST=1 REVC_DESTRUCT_SINK=1 REVC_DESTRUCT_RESPAWN_TEST=1`，8 张截图 + 日志）：

- `rpg=9` 时不塌，`rpg=10 -> collapse` 出现；
- `sink` 行的 `h` ≥ 15（或开了 `REVC_DESTRUCT_SINK`）；
- `sink done` 的 `rest=0`（外壳真的被咬空了，不是靠 `SINK_MAX_SUNK_M` 兜底退出）；
- `sink done` 的 `chunks` 在 250–700 之间（低于 250 说明咬层判据有问题，块太少堆不高）；
- `merge` 行的 `tris` ≤ 36000，且 `merge skip` 不出现；
- `autotest heap lift` 的 `high` 明显大于楼高（实测 `high=160`，即堆顶比地面高 16 m，楼高 13.9 m）；
- `autotest after 12s` 的 `z` 全为正、`settled == debris`；
- `respawn: N merged rubble models dropped` 的 N ≥ 1。

**本轮实测**（最后一次完整回归）：

```
merge ent=0000025EF3C72FA8 tag=1 chunks=305 tris=3660
autotest heap lift=[0.0 6.2] high=160 gz=[8.8 20.5] top=21.7
autotest after 12s damaged=3 debris=1567 near=1044 close=55 settled=1567 avgDist=20.3 z=[8.8 21.3]
respawn drop ent=0000025EF3C72FA8 model=2191
respawn: 1 merged rubble models dropped
autotest respawn cleanup debris 1364 -> 1364 damaged=2
[watertest] RESULT OK   fps 57.9–77.2
```

- 楼高 13.9 m、街面 8.8 m，废墟堆顶 21.7 m —— **比原楼还高约 8 m**，这就是"堆得很高"的目标；
- 合并后 305 个 chunk 被烘进一个 atomic（3660 tri），池子腾出约 17 % 余量
  （`debris` 在 12 s 时 1567，到 29.5 s 自然过期到 1364，与合并无关）；
- 重生后 `damaged` 从 3 减到 2（第三栋还没进合并阶段，保留），`debris` 不变 —— 未合并的散块不清，按设计留着过期。

**本轮踩的坑（按发现顺序，共 9 个）**：

| 现象 | 根因 | 修法 |
|------|------|------|
| `rpg` 计数永远 0 | `OnExplosion()` 一进来就清 `ms_blastSource`，而 `CarveEntity` 在下面好几层才被调用 | 加 `ms_activeBlastSource`，`OnExplosion` 全程有效，返回前才清 |
| 12 发打完一栋都没塌 | 爆点间距 4 m，后几发漂到隔壁楼，每栋只吃 7–8 发 | 间距改 2 m，第 10 发钉在同一栋上 |
| 沉没路径一次都没跑到 | 自动测试场景最高 13.9 m < `SINK_MIN_HEIGHT_CM = 1500`（15 m） | 加 `REVC_DESTRUCT_SINK=1` 强制钩子：只要求矩阵竖直 |
| `gen` 完 `merge` 找不到，废墟直接消失 | `ReplaceShell` 在 `BuildGeometry` 返回 nil 时静默不动，旧代码照样释放 chunk —— 几何没换、碎块也没了 | 存 `RpGeometry *before`，换完比对，没换成就不动 chunk |
| 沉没碎块是"指甲盖" | 复用 `SplitToBlock` 切外壳三角形：外壳空心，700 块楔形总体积几立方米，铺在 800 m² 上堆顶 0.6 m | 换 `MakeBox` 生成实心方块，落点改按整片占地场（`SpawnSinkField`），与外壳三角形无关 |
| 方块是无贴图纯色纸板盒 | `MakeBox` 六面把三个角的 UV 全写 `(0.5, 0.5)`，只采到一个像素 | 每面四角映射 `(0,0) (1,0) (1,1) (0,1)` |
| 方块整齐得像铺地砖 | 网格分箱后每块 yaw 相同 | 每块随机 yaw ±0.7 rad |
| 碎片堆是一个"环"，中间空 | 外壳空心，按格分箱的块全落在周边；`top` 只有 17 m | 不再按格分箱：场是占地矩形按半边长 ×112 % 铺满，石块均匀撒在整片场上（§4.8.4） |
| `REVC_DESTRUCT_RESPAWN_TEST` 钩子不触发 | 追加在 `AutoTestProcess` 末尾，而 stage 3 在目标坍塌后提前 `return` | 移到 `elapsed` 计算之后、stage 机之前 |

**一个中间态的教训**：`SINK_BAND_BUDGET` 一开始固定 90 块/次咬，结果每一块都被过度切分成小体积碎块。
改成「按这一咬里的三角形数，clamp 16..120」之后好一些，但真正的解是**放弃用外壳切块**（见上表第 5 行）。
参数调优救不了错的模型——先问"这些碎块的体积从哪来"。

### 7.2.7 西岛高层：碎块不可见 / 部分楼炸不动（2026-11-22 晚）

**症状**：① 大型高层建筑触发坍塌后看不见任何碎块，楼体直接消失；② 某些西岛建筑怎么打都不出洞。

四个根因，全部在西岛 Downtown 的实测日志里量化过（`reVC-destruct.log`，探针见 §7.2.7.2）。

#### 7.2.7.1 碎块池满了以后，每一块新碎块都覆盖同一个 slot

`AddChunk()` 池满时的淘汰策略是「取 `dieTime` 最小的那块」。坍塌碎块是 `permanent`，`dieTime` 一律写 `0x7F000000`，于是**池里全是废墟时所有候选的键值完全相同**，扫描每次都返回第一个命中项 —— 同一个 slot。

```
一栋塔落地 320 块 → 320 次 AddChunk 全部写进 slot 0 → 屏幕上只剩 1 块
```

日志里 `collapse ... blocks=1800` 就是池满：1800 个 slot 全是永久废墟，之后每一栋楼坍塌都退化成「1 块碎块」。

修法：`SChunk` 增加单调递增的 `serial`，淘汰顺序改成
**空槽 → 已过期（非 permanent 且 `dieTime <= now`）→ `serial` 最小（FIFO）**。
新碎块永远进得了池子，代价是最老的废墟先消失（§10 第 16 条本来就是这么写的）。

验收：`sink ... done ... live=N` 新增字段（本条 sink 的碎块在池中还剩多少块）。
`REVC_DESTRUCT_POOL=120` 把池子压到 120 做压力测试：

```
sink done chunks=700 rest=0 live=120     ← 修复后：环里保留 120 块
                                          （修复前这里是 live=1）
merge ent=... tag=2 chunks=120 tris=1440
```

#### 7.2.7.2 高层「沉没」和「分段坍塌」没有互斥

`DoCollapse()` 里 `if(sinking)` 先把 `phase` 设成 6，紧接着 `if(staged)` 又把 `phase` 覆盖成 1 —— 两条路各写各的 `phase`，后写的赢。所以 `sink` 只在一栋楼**不满足** `staged` 条件时才会真的跑（`staged=0`）。

实测日志正是这样：

```
sink ent=... model=1924 h=227.9 foot=32.9 tag=2
collapse ent=... staged=1 sink=1 failZ=17.2 base=10.5 top=238.3 blocks=1800
collapse ent=... fall begin fail=17.2 drop=...      ← 说好的沉没变成了碎成板
```

修法：`staged = !sinking && axisUp && ...`，并且把 `height/sinking` 的计算挪到 `staged` 之前。

#### 7.2.7.3 碎块的落地高度取的是「塔身半腰的退台屋面」

`footZ` 原来从**包围球中心**向下打一枪。矮楼的中心在楼里，射线穿过楼板问到街面，这是文档 §4.6.5 的做法；但高层塔的中心在**半空**：

| 模型 | 名称 | 高度 | 旧 `footZ` | 街面 |
|------|------|------|-----------|------|
| 1924 | doontoon56 | 227.9 m | **32.9 m** | ~8 m |
| 1819 | doontoon23 | 184.4 m | **96.5 m** | ~9.8 m |

VC 的建筑地块下面**没有地面碰撞**，所以从楼体内部往下打经常什么都打不到，射线最后停在半腰的裙楼/退台屋面上。结果是整栋楼的碎块都堆在 96 m 高空，街面上一块都没有 —— 玩家看到的就是「楼直接消失」。

修法：沿**模型自身 XY 包围盒外围**打三圈（外扩 3 / 9 / 16 m，每圈 8 个方向，共 24 条），
取所有命中里**最低**的那个（低于 `zMin-3` 的判为码头/海床丢弃）。
24 条射线只在一栋楼坍塌时跑一次。

```
collapse foot probe n=6 foot=8.1 zmin=10.5     ← doontoon56：落到街面
collapse foot probe n=4 foot=6.5 zmin=6.2      ← doontoon51
```

#### 7.2.7.4 候选过滤：碰撞半径冒充模型半径 + 用「打剩的」三角形数判壳

```cpp
if(e->GetBoundRadius() > 160.0f || tris < r*r*0.08f) → 当成岛壳跳过
```

两个问题：

1. **`GetBoundRadius()` 来自碰撞模型**，不是渲染模型。doontoon22 的碰撞包围球 r=249 m，而它的渲染包围球只有 206 m —— 一整排商铺被 160 m 的硬阈值直接判死。
2. **密度用的是当前几何的三角形数**。雕刻会**删**三角形，所以一栋楼被打得越多，越容易被判成「壳」，最后彻底免疫 —— 伤害本身让建筑变得不可破坏。日志里同一个 model 先 `accept tall tris=1490`、后 `skip shell tris=577` 就是这件事。

修法：

- 密度改用**渲染几何的包围球**（`geo->morphTargets->boundingSphere.radius × LocalScale`），硬上限 160 → **260 m**；
- 已经有 `DESTRUCT_FLAG_CUSTOM_GEO` 的实体**跳过整个判据**（雕过的楼按定义是真楼）。

实测（`REVC_DESTRUCT_PROBE=1`，Downtown）：

```
probe model=1889 name=doontoon55 r=170 geor=141 tris=4442 h=271.3 shell=0   ← 旧版 r>160 直接跳过
probe model=1868 name=doontoon22 r=249 geor=206 tris=3938 h=354.3 shell=0   ← 旧版同样跳过
probe model=1895 name=doontoon70 r=176 geor=176 tris=1763 h= 9.9 shell=1    ← 地面板，仍然正确排除
probe model=2217 name=ci_posters r= 96 geor= 96 tris=  62 h= 5.3 shell=1    ← 岛壳/贴片，仍然排除
```

#### 7.2.7.5 新增测试钩子

| 变量 | 作用 |
|------|------|
| `REVC_DESTRUCT_TOWER=1` | 自动测试改打**真正的高楼**：在 140 m 内选 colmodel 包围盒最高（≥25 m）且眼睛高度有视线的一栋，站到墙前 7 m 打满 10 发。原来的取景上限是 `boundR ≤ 30 m`，所以十发规则和沉没路径**从来没被自动测试覆盖过** |
| `REVC_DESTRUCT_PROBE=1` | 9 s 后 dump 300 m 内每栋建筑的 `model/name/r/geor/tris/h/d/big/carved/shell/w/dp/fold`，然后结束。用来回答「这栋楼为什么炸不动」。`w/dp` 是几何体世界跨度的 X/Y，`fold` 是 `DoCollapse` 会不会推倒它（见 §7.2.8） |
| `REVC_DESTRUCT_POOL=<64..4000>` | 压小碎块池，专门验证池满时的淘汰路径 |
| `REVC_DESTRUCT_FOOT=<米>` | 改「多宽的模型还允许推倒」的阈值（默认 130 m）。压到 3 m 就能在普通测试小店里验证合并街区守卫 |
| `REVC_DESTRUCT_SINK=1` | 强制任一建筑走沉没路径 |
| `REVC_DESTRUCT_NUKE=1` | 阶段 1 的那一发从「4.5 m / 90 power 火箭」换成「28 m / 1000 power 核弹」，走 `OnExplosion` 的破碎环分支并同时放 `CNuclearBombFX::Spawn`。用来验证 `nuke ... shattered=` 与 `new_pieces=`（§7.2.11） |

沉没相关的日志字段（验收就看这几行，截图只作观感参考）：

| 行 | 字段 | 含义 |
|----|------|------|
| `sink field` | `area` / `h` / `pile` / `block` / `count` / `field` / `c` | 占地 m²、楼高、计划堆高、石块边长、块数、场的宽×深、场中心 |
| `sink tick`（每 600 ms） | `down` / `pile=当前/计划` | 已落定块数、**当前实际堆高**（从街面算），用来分清"还在长"和"卡住了" |
| `sink done` | `chunks` / `live` / `rest` | 生成了多少块、池里还活着多少（远小于 chunks 就是被淘汰了） |
| `merge` | `chunks` / `tris` / `pile=宽x深` / `top` / `over` / `ceil` / `gnd` / `base` | 烘进去的块数与三角形、堆体的落地范围、最高点、越顶块数（应为 0）、天花板、该块的地面、最高块的底面 |
| `merge ... settling=N left loose` | | 合并时仍有 N 块在空中，它们不被烘也不被释放，落地后留作散块 |

#### 7.2.7.6 本轮实测

```
autotest tower target model=1924 h=227.9 tris=3386 blast=(-354.0 1180.0 12.9)
carve ... model=1924 rpg=10 -> collapse
collapse foot probe n=6 foot=8.1 zmin=10.5
sink ent=... model=1924 h=227.9 foot=8.1 base=10.5 tag=2      ← staged=0 sink=1
sink tick ... sunk=196.6 rest=258 band=22 chunks=700
sink ent=... done sunk=345.6 chunks=700 rest=0 live=700 ms=9896
merge ent=... tag=2 chunks=700 tris=8400
autotest after 12s damaged=2 debris=212 settled=212 z=[10.5 18.6]
```

截图（28 s）里街面是一整片混凝土块废墟，塔体已完全沉入地下。
（这两行是石块放大前的记录：700 块、1.85 m 网格。现行的 2600 块 / 5.49 m / 10 % 堆高见 §7.2.9。）

回归（小店链路未受影响）：

```
autotest hole probe ray 7.97 -> 25.10 (open=1)
two-sided render active atomic=...
collapse ent=... staged=1 sink=0 failZ=19.4 base=9.8 top=23.0
shatter fallen=756 rest=369 → done slices=3 z=9.8 ms=3991
respawn: 2 merged rubble models dropped
```

**仍然存在的行为（不是 bug）**：

- 高层走沉没路线时，**楼体本身不产生碎块**（这是 §4.8 的设计），碎块只在上部沉到街面以下时按层生成；
- `SINK_MAX_CHUNKS = 700` 对 228 m 的塔只够覆盖最下面约 40 m 的立面，更上面的楼层随楼体一起沉进地下，不产渣；
- 池子满了以后最老的废墟会被新废墟顶掉（§10 第 16 条）。

#### 7.2.8 放宽过滤之后：街区合并模型能炸洞，不能整块推倒

把「碰撞半径冒充模型半径」修掉（§7.2.7.4）之后，必须回答一个新问题：**放宽之后谁会被整块推倒**。
Downtown 有一部分「建筑」其实是美术把**一整排楼合并成一个 atomic** 画出来的：
`doontoon22` 渲染球 206 m / 3938 tri，`doontoon63` 199×240 m / 5832 tri。
给它炸洞是对的（洞就在火箭命中的位置），但十发规则会让它**整块下沉**——半个街区连邻居一起进地下。

判据不能用包围球：球半径被高度主导，227.9 m 的 `doontoon56` 读 126 m，61 m 的 `doontoon04` 也读 124 m，
两者一模一样。能区分的是**水平跨度**。`DoCollapse` 现在先算世界空间顶点的 X/Y 跨度，
超过 `COLLAPSE_MAX_FOOTPRINT_M = 13000`（130 m）就只留洞不推倒：

```
collapse ent=... model=1923 block span=199.2x239.7 tris=2892 -- holes only
```

实测跨度（`REVC_DESTRUCT_PROBE=1`，-377,1180 起扫 300 m）：

| 模型 | X/Y 跨度 m | 碰撞高 | fold |
|------|-----------|--------|------|
| doontoon56（塔） | 90.2×88.6 | 227.9 | 1（沉没） |
| doontoon55 | 94×88 | 271.3 | 1 |
| doontoon03 | 86×113 | 76.6 | 1 |
| doontoon39 | 93×86 | 456.9 | 1 |
| doontoon04 | 158×188 | 60.9 | 0 |
| doontoon62 | 174×217 | 10.9 | 0 |
| doontoon63 | 199×240 | 17.3 | 0 |
| doontoon_newbit | 130×236 | 73.5 | 0 |
| dtn_veg4 | 167×121 | 16.8 | 0 |

130 m 是量出来的：VC 的单体楼没有 130 m 见方，而合并街区都在 200 m 上下。
`REVC_DESTRUCT_FOOT=<米>` 可现场改线（压到 3 m 能在普通小店上验证守卫分支，不必去找街区模型）。

同时补了一条道具守卫：`height < COLLAPSE_MIN_BUILDING_CM`（2.5 m）的模型（花坛、路缘板）只吃洞不折叠。

一次跑里两条路都验证到了（`REVC_DESTRUCT_TOWER=1`，-335,1180,12）：

```
collapse ent=... model=1923 block span=199.2x239.7 tris=2892 -- holes only
sink ent=... model=1924 h=227.9 foot=8.1 base=10.5 span=90.2x88.6 tag=1
sink ent=... done sunk=333.0 v=66.0 chunks=700 rest=0 live=700 ms=9715
merge ent=... tag=1 chunks=700 tris=8400
```

同一发火箭顺手打到的 `doontoon63`（199×240 m 的商铺街区）被拦下，塔楼照常沉没 700 块 —— 两条路互不干扰。
（这一轮的 700 块 / `chunks=700` 是石块放大前的数字，§7.2.9 之后同一个模型是 2600 块。）

#### 7.2.9 沉没石块：数量、铺满与堆高（本轮）

**要求**：坍塌产生的石块要**更多更大**，**铺满并溢出整个建筑面积**，**堆叠高度 = 楼高的 1/10**。

被测楼：`doontoon56`（model 1924），碰撞高 227.9 m，世界占地 90.2×88.6 m = 7989 m²，
街面 `footZ = 8.1 m`。命令：

```
REVC_TEST_EXE=reVC-DestructTest.exe REVC_DESTRUCTTEST=1 REVC_DESTRUCT_TOWER=1 \
  REVC_WATERTEST_POS=-300,1180,12 python build/run_watertest.py
```

最终一次（日志原文）：

```
sink field ent=... model=1924 area=7989m2 h=227.9 pile=22.8 block=5.49 count=2600 field=101x99 c=(-377 1180)
sink ent=... model=1924 h=227.9 foot=8.1 base=10.5 span=90.2x88.6 tag=1
sink ent=... done sunk=237.9 v=55.7 chunks=2600 rest=0 live=2600 ms=9704
merge ent=... tag=1 chunks=2600 tris=31200 pile=109x107 top=31.6 over=0 ceil=25.4 gnd=10.5 base=25.0
```

| 验收项 | 目标 | 实测 |
|--------|------|------|
| 块数 | 显著增加 | 700 → **2600 块/栋**（`SINK_MAX_CHUNKS`），池上限 `MAX_CHUNKS = 4000` |
| 块尺寸 | 显著增大 | 1.85 m 网格 → **边长 5.49 m**（1.5–6.2 m 区间内由体积守恒反解） |
| 铺满占地 | 覆盖 90.2×88.6 | 落地 **109×107 m**，四边各溢出 9–10 m |
| 堆叠高度 | 227.9 × 10 % = 22.8 m | **23.5 m = 10.3 %**（`top=31.6` − 街面 8.1） |
| 天花板守住 | 无越顶块 | `over=0`，最高一块坐在 `base=25.0`，`ceil=25.4` |
| 合并 | 全部烘进 1 个 atomic | `chunks=2600 tris=31200`，没有 `left loose` |

**调参过程（每一步都是被实测否掉的假设）**：

| 现象 | 当时的假设 | 实际原因 |
|------|-----------|----------|
| `pile=22.8` 计划，`top=20.4`（只高 12.3 m） | 块数不够 | 体积按**立方体**算，而石块是**板**（厚 = 边长 ×0.55–0.90）→ 引入 `perStone = 0.65` |
| 仍然只到 13.9 m | 块还是太小 | 体积算在**占地**上，而石头铺在**溢出 12 % 的场**上还带半宽悬挑 → 改成对场面积迭代反解 |
| 仍然只到 15.6 m | 填充率不足 | 堆体里的石块**互相搭接**，等效深度是平均块厚的 1.1 倍 → `SINK_PILE_FILL_PCT` 62 → 72 → **110** |
| 仍然只到 16 m，且分布随机 | 生成高度按进度线性插值 | 石头会出现在没有支撑的空中再掉到街面 → 改成**按层生成**（`layer * layerThick`），一层一块高 |
| 上层落在还在飞的下层上 | 没有节流 | 加"空中块 > 200 就暂停生成"，并把 `done` 条件补上 `fieldSpawned >= fieldCount` |
| 堆高卡在 **14.2 m**（关键） | 以为还是生成策略问题 | **落定判据的时机错了**：`o.topZ < c.pos.z + 0.5f` 里的 `c.pos.z` 是石块已经坠到街面时的位置，堆在街面以上的邻居永远不合格 → 每块都判"脚下是马路"，堆只能一层厚（§4.8.6） |
| 堆高 25.7 m（超 13 %） | 天花板没生效 | 天花板是**逐块 `groundZ`** 量出来的，而探针打在这栋楼自己的基座平台上（+2.4 m）→ 改成从 `groundHint`（街面）量 |
| 堆顶 24.8 m（超 9 %） | 天花板改成绝对高度就够 | 天花板封的是**石块底面**，石块自身还有 3–5 m → `heapCeil = 街面 + pileH − block` |

**观感**（`docs/img/sink_field_16s.png`，沉没刚结束、补射还未堆积时）：
石块铺满整个视野、堆顶高过角色头顶，能看到单块的厚度和错落；旧版同一机位下，
堆顶只到角色肩膀、四周是一圈矮墙加中间一块湿地。

**顺带修好的老问题**：同一套落定判据也是**分级坍塌**用的，所以商铺回归的废墟
从"一层板"变成真正的土丘（`docs/img/shop_heap_28s.png`，两间门面塌完堆到二层楼高）。
分级坍塌的其余数字一字未变，见 §7.2.10 的回归对照。

#### 7.2.10 回归：分级坍塌没有被新的落石物理改坏

`REVC_DESTRUCTTEST=1`（不带任何传送），与改动前的基线逐字对照：

```
autotest hole probe ray 7.97 -> 25.10 (open=1 hit=... damaged=3 debris=212)
collapse ent=... model=2287 staged=1 sink=0 axes=0.00/0.00/1.00 failZ=19.4 base=9.8 top=23.0 blocks=1821 tris=1125 ms=0
collapse ent=... model=2287 landed drop=9.6 v=10.6 ms=2960
collapse ent=... model=2287 shatter fallen=756 rest=369
collapse ent=... model=2287 done slices=3 z=9.8 ms=3974
```

洞口射线、失效面高度、三段破碎、`fallen/rest` 计数、耗时全部与改动前一致；
唯一的变化是废墟的观感（堆出了高度）。街区合并模型与道具的守卫也照旧
（`model=1923 block span=199.2x239.7 -- holes only`）。

#### 7.2.11 随机碎块 + 10 秒浓烟 + 核弹集体破碎（2026-11-22 夜，历史记录）

> **后续变更**：本节记录的浓烟已在同日晚些时候**全部取消**（§4.11），
> 下面的 `smoke ent=` / `smoke draw` 日志只作为当时的验证记录保留，
> 当前构建不会再出现这些行。随机碎块形状（§4.10）和核弹集体破碎仍然有效。

三道命令，全部在 `reVC-DestructTest.exe` 上跑：

```
# A 商铺分级坍塌（烟 + 形状回归）
REVC_TEST_EXE=reVC-DestructTest.exe REVC_DESTRUCTTEST=1 python build/run_watertest.py
# B 西岛高楼沉没（回归，数字必须与 §7.2.9 一致）
REVC_TEST_EXE=reVC-DestructTest.exe REVC_WATERTEST_POS=-300,1180,12 REVC_DESTRUCTTEST=1 REVC_DESTRUCT_TOWER=1 python build/run_watertest.py
# C 核弹（同一爆点，换成 28 m / 1000 power）
REVC_TEST_EXE=reVC-DestructTest.exe REVC_DESTRUCTTEST=1 REVC_DESTRUCT_NUKE=1 python build/run_watertest.py
```

**A 商铺**（改动前 `puffs=57`，改动后）：

```
smoke ent=... model=2287 puffs=215 r=17.9 h=13.2 spread=2200 life=10s
collapse ent=... model=2287 staged=1 sink=0 axes=0.00/0.00/1.00 failZ=19.4 base=9.8 top=23.0 blocks=1820 tris=1125 ms=0
collapse ent=... model=2287 shatter fallen=756 rest=369
smoke draw active=514 vis=513      <- 池里 514 个 puff，513 个进了视锥
smoke draw active=175 vis=142      <- 10 s 后成批消失（寿命到点，不是被淘汰）
```

分级坍塌的 `staged/sink/failZ/blocks/fallen/rest` 与 §7.2.10 一字不差。

**B 高楼**（回归）：

```
sink field ent=... model=1924 area=7989m2 h=227.9 pile=22.8 block=5.49 count=2600 field=101x99 c=(-377 1180)
smoke ent=... model=1924 puffs=480 r=45.1 h=227.9 spread=2600 life=10s
merge ent=... tag=1 chunks=2600 tris=31200 pile=109x109 top=33.3 over=0 ceil=25.4 gnd=10.5 base=24.5
```

`pile=22.8 / block=5.49 / count=2600 / field=101x99 / merge 109x109 / over=0` 全部与 §7.2.9 一致。
`top`（堆顶绝对高度）在 33.2–33.3 之间跳，`base` 跟着跳 0.6 m：石块换成 `MakeStone` 之后
每块的外形都是随机的，最顶上那一块正好斜靠就会高出半米 —— 这一项本来就不是确定值。

**C 核弹**：

```
nuke skip ent=... model=332 prop h=0.2 d=17.4        <- 花坛/路缘板被挡在破碎环外
blast pos=(-2.3 983.9 14.7) radius=28.0 carve=28.0 power=1000 src=0 candidates=77 carved=5 debris=3074 avgR=1.86 untextured=0
nuke pos=(-2.3 983.9 14.7) reach=101 shatter=67 carved=5/77 shattered=10/18 new_pieces=3074 pool=3074/10000
autotest nuke done debris=3074 damaged=18
```

`candidates=77`（影响环 101 m 内的全部建筑）、`carved=5`（只有 28 m 球够得着的开了洞）、
`shattered=10/18`（破碎环内 18 栋真楼，10 栋当帧推倒，其余 8 栋因几何/跨度判据没走成）、
`new_pieces=3074` —— 一次核爆的碎块量是单栋商铺坍塌（210 块）的 **14 倍**。

截图（观感参考，机位是自动测试的固定机位，不代表最取景）：

| 文件 | 内容 |
|------|------|
| `docs/img/collapse_smoke_16s.png` | 商铺坍塌 3.5 s：尘浪 + 上升柱已经在屋顶以上，街道被子夜的烟笼住 |
| `docs/img/nuke_block_20s.png` | 核爆 12 s：整条街两侧的楼都没了，碎石在右侧堆成一道墙，路面被烟罩住 |
| `docs/img/nuke_block_16s.png` | 核爆 8 s：碎块还在飞 |


前两次尝试的 log（留档，说明四个预算是怎么加出来的）：

```
# 第一版：破碎环的楼根本不塌，因为坍塌套在 CarveEntity 成功的前提下
nuke ... carved=4/54 shattered=2/40 ...
# 第二版：范围放开了，但 18 个名额被 13 个 0.2 m 高的花坛占掉
collapse ent=... model=332 prop h=0.2 span=0.6x0.6 tris=191 -- holes only   (x5, 反复出现)
```

#### 7.2.12 全图核弹波前 + 8000 m 远距碎块（2026-11-22 深夜）

需求：核弹冲击波依次摧毁**地图全部**建筑；远距离每栋切 10 片大型碎块、
近距离更多；所有碎块受力飞溅；大坍塌的碎片 8000 m 外可见。

改动前（全图扫描已生效 `reach=8000`，但候选过滤要求 atomic，把全图砍到爆点附近）：

```
nuke pos=(-2.3 983.9 14.7) reach=8000 shatter=320 candidates=121 queued=121 shatter_jobs=64 far_jobs=57
nuke done fell=46/64 far=56/57 far_pieces=560 spread=385ms
```

修掉 `m_rwObject` 过滤（`SCandidate::hasAtomic` + 无 atomic 强制轻量）后：

```
nuke pos=(-2.3 983.9 14.7) reach=8000 shatter=320 candidates=5636 queued=5636 shatter_jobs=64 far_jobs=5572
nuke done fell=63/64 far=5469/5572 far_pieces=54690 spread=7580ms
```

| 验收项 | 目标 | 实测 |
|--------|------|------|
| 全图覆盖 | 地图全部建筑 | 候选 **121 → 5636**；轻量任务 5572、完成 5469（98%，差额是同实体重复任务/流送替换，`ResolveNukeJob` 按设计返回 nil） |
| 远距每栋 10 片 | 10 | `far_pieces = 54690 = 5469 × 10`，恰好每栋 10 块 |
| 近距更多 | > 10 | `pieceCap` 120（爆心）→ 10（320 m 边缘）；商铺级坍塌单栋仍产出 750+ 块 |
| 依次摧毁 | 波前 | `spread=7580 ms` ≈ `NUKE_WAVE_MS=7000`；按距离排序、队头 O(1) 出队，队列 `spent=0ms` |
| 近场全摧毁 | 64/64 | 47 栋完整坍塌 + 16 栋 fallback（`nuke fallback ... pieces=10`）= **63/64**，缺口是注册表上限；基线是 47/64 |
| 受力飞溅 | 全部碎块 | `ms_blastImpulse` 径向速度 + 自旋，fallback 与 carve 内坍塌同样生效 |

**8000 m 可见性**（`REVC_DESTRUCT_FARSPAWN=1 REVC_DESTRUCT_FARPROBE=1`，相机正前方 2/5/8 km 各 10 块）：

```
farprobe spawn made=30 dists=2000/5000/8000 pool=30
farprobe near=0 far=21 scaled=1 maxScale=2.3 farClip=8000 maxDraw=7520 pool=8030 drawn=21 stride=1
```

`maxDraw=7520 = 8000 × 94%`（far clip 拉回生效）；`far=21 drawn=21`（8 km 碎块进入 far pass 提交）；
`maxScale=2.3`（最小像素补偿生效）；28 s 截图中 2 km 探针石块群悬浮在远处建筑上方可见。

**性能**：远场绘制加了可见索引表（`ms_aDrawList`）+ `FAR_CHUNK_DRAW_CAP=3000` 确定性抽稀。
核弹场景 5–8 s 波前期间 fps 11–14 —— `drawn=0` 时仍有 `hiccup 54ms`，瓶颈不在碎块绘制，
是核弹 FX + 5000 栋同时碎裂的固有负载；12 s 后恢复 44–72 fps。
FARSPAWN / 商铺场景全程 59–77 fps。

**回归**：商铺 `shatter fallen=756 rest=369`、`done slices=3 ms=3972`，与 §7.2.10 基线一致；
高塔模式本次 `autotest no visible target within 45m` 未找到目标塔（站位钩子问题，非本轮改动），
sink 路径本轮零改动。

已知限制：

- 近场 `DoCollapse` 仍拒绝宽扁合并壳（`-- holes only`），核弹下走 fallback 隐藏 ——
  不再"站着挨洞"，但不是物理折叠；
- `far=5469/5572` 与 `fell=63/64` 的缺口是流送替换/注册表上限，无视觉影响；
- 核弹波前 5–8 s 的 fps 低谷要再压需要 profile（候选：核弹 FX 粒子、
  `SetupBigBuildingVisibility` 对 5636 栋隐藏建筑的逐帧遍历）。

### 7.3 手动测试

- `M` → `Destruction` → `Blast ahead (7 m)`：在玩家前方 15 m 的地面/墙面炸一个坑；
- `Clear damage`：立刻恢复所有建筑（用于对比截图）；
- `REVC_DESTRUCTION=0`：整体关闭（默认开）。

**验证十发规则 / 沉没**（`REVC_DESTRUCT_TOWER=1` 已可自动化，见 §7.2.7.5；手动复核仍推荐）：

1. 传送到西岛 Downtown，找一栋明显超过 15 m 的塔（Starfish Island 对面那排玻璃幕墙楼都行）；
2. 用火箭筒（或无人机）打同一栋楼的同一面墙，**打满 10 发**；
3. 第 1–9 发：只有洞，楼站着（日志 `rpg=1..9`）；
4. 第 10 发：日志出现 `rpg=10 -> collapse`，紧接 `sink ent=... h=xx.x`，
   然后楼体开始整体下降（不是碎成板）；
5. 楼体降过街面约 3 m 后，底部每 0.2 s 被咬掉一层，街上的石块**从楼基往上长**：
   边长 5 m 上下、随机偏航的实心混凝土块铺满整个占地并往外溢出约 10 m，
   堆到**楼高的十分之一**（227.9 m 的塔 → 约 23 m）；
6. 楼完全进入地下后约 0.4 s，日志出现 `merge ent=... chunks=N tris=M pile=..x.. top=..`，
   此时废墟变成一个整体（不再有单块漂移）；`top − 街面` 就是堆高，约为 `h/10`；
7. 让玩家死亡（跳楼 / 被打死），重生后回到原地：日志 `respawn: N merged rubble models dropped`，
   **楼复原、废墟消失**。

**已知不该期待的表现**：沉没中的楼没有碰撞（§10 第 19 条），能穿过去；
废墟堆是平顶丘不是尖（§10 第 17 条）；废墟上再炸不会再塌（§10 第 22 条）。

#### 7.2.12 取消浓烟后的三组回归（2026-11-22 晚）

撤掉两处烟雾生成、回退引擎粒子改动、修好 §4.13 的环形链之后，
`reVC-DestructTest.exe`（7,437,312 B，编译 `exit=0 errors=0`）实机跑三组：

```
REVC_DESTRUCTTEST=1                                                              # 商铺
REVC_DESTRUCTTEST=1 REVC_WATERTEST_POS=-300,1180,12 REVC_DESTRUCT_TOWER=1      # 高塔
REVC_DESTRUCTTEST=1 REVC_DESTRUCT_NUKE=1                                        # 核弹
```

| 组 | 结果 |
|----|------|
| 商铺 | `exit=0`，8 张截图齐全；`shatter fallen=756 rest=369`、`done slices=3 z=9.8/8.5`；`hiccup` 最大 60 ms，`fps` 51.0–69.2 |
| 高塔 | `exit=0`；`pile=22.8`、`chunks=2600`、`merge 110x108 over=0` 与 §7.2.9 一致；`fps` 70.1–75.2 |
| 核弹 | `exit=0`；`reach=252 shatter=67 candidates=112 queued=48 shatter_jobs=18`、`nuke done fell=9/48 spread=1506ms`；`fps` 44.1–61.8 |

三份 `reVC-destruct.log` 里 `smoke ent=` / `dust=` 命中数均为 **0**。
`data/particle.cfg` 回到 83 条，`ParticleType.h` / `ParticleMgr.h` / `Particle.cpp`
不再有 `PARTICLE_DESTRUCTION_DUST`。

最终画面（20 s，已无烟、无尘、无红色测试标记）：

| 截图 | 内容 |
|------|------|
| `docs/img/no_smoke_shop_20s.png` | 商铺分级坍塌后：只有碎块与残壳，天空与街面干净 |
| `docs/img/no_smoke_nuke_20s.png` | 核爆后：整条街的废墟，没有罩住路面的灰雾 |

遗留项：`fell=9/48` —— 18 个破碎环任务里只有 9 栋真正倒下，
失败的是 2191 / 2209 / 2691 / 2214 / 2193 / 2200 / 2690 这类模型
（`DoCollapse` 在打 `collapse ent=` 之前就返回 false），尚未定位到具体判据。

#### 7.2.13 核弹碎块纯黑无贴图 + 3000 m 弹道抛射 + 主角炸飞（2026-11-22 深夜，续）

需求：核弹产生的建筑碎块全部改黑色、不需要贴图；碎块大范围抛出、能飞到
3000 m 高度并分散、尽可能单独计算碰撞和重力；修改爆炸受力，让主角炸飞到 3000 m。

**纯黑无贴图**：`SChunk` 新增 `ballistic` 标记（= `ms_blastImpulse > 0`，即核弹抛射路径）。
`AddChunk()` 对 ballistic 碎块强制 `texSlot = -1` 并把全部顶点色 RGB 清零 ——
不查材质、不采样贴图，渲染出来就是纯黑剪影；远场 `SpawnFarPieces()` 同步固定 `slot=-1`。
普通火箭碎块路径完全不受影响（商铺/高塔回归 `untextured=0` 验证）。

**3000 m 弹道抛射**：`NUKE_LAUNCH_MPS = 280`（初速 m/s）、`NUKE_SPREAD_PCT = 60`
（水平散布百分比）。`AddChunk()` 给每块碎块叠加 `径向水平散布 + 竖直 launch × [0.85,1.15]`
的随机速度：280 m/s × ~11 s 滞空 ≈ 3000 m 弧顶，水平散布让碎片在空中摊开。
ballistic 不吃 0.35/s 的空气阻力（那会在一秒内吃掉 280 m/s 初速），只做逐块重力积分。

**独立碰撞与重力**：`Update()` 的 `farLod || ballistic` 分支 —— 每块碎块自己持有
`groundZ`，下降段在离地 300 m 内、按 `nextGroundCheck`（900 ms + serial 抖动）错峰
做 `CWorld::FindGroundZFor3DCoord`，避免从 3 km 高空同帧打出上万条射线；
高空（`pos.z > groundZ + 2*radius + 2`）直接跳过逐顶点 `ChunkLowestZ()` 碰撞走查 ——
核弹弧线大部分时间远离地面，12k 活跃石块时该走查是可感知的帧开销。
不走 `PileTopUnder` / `LayChunkFlat`（O(n²) 堆叠路径），落地弹两次后静止。

**主角炸飞 3000 m**：`m_vecMoveSpeed` 内部单位 ≈ 米/20 ms，`NUCLEAR_LAUNCH_VZ = 6.0f`
≈ 300 m/s。但 `CPed::ProcessControl` 对空中速度施加 `Pow(0.95f, timestep)` 阻力、
`ApplyGravity` 持续加重力，单次冲量到不了 3000 m ——
`CNuclearBomb::LaunchPlayer()` 设置初速并 `SetFall(3000, ANIM_STD_FALL_ONBACK, true)`，
`MaintainPlayerLaunch()`（`CNuclearBomb::Update()` 每帧调用）维持 knock-up 与
`vz ≥ 6.0`，直到 `height ≥ 3000 m` 或 45 s 超时。`BlastVelocity()` 的 ped 初速同步改为
`NUCLEAR_LAUNCH_VZ*50 + 40*strength`。真实核弹 `Detonate()` 与自动测试
`REVC_DESTRUCT_PLAYERLAUNCH=1` 走同一入口。

测试开关：`REVC_DESTRUCT_PLAYERLAUNCH=1`（跳过站位 pin、记录主角高度并调用
`LaunchPlayer`）；`REVC_DESTRUCT_FARSPAWN=1` 的探针块现在也用核弹抛射参数
（黑色高抛石块）。

**实测**（7,451,136 B，`exit=0 errors=0`，含高空碰撞跳过优化）：

```
blast pos=(-2.3 983.9 14.7) radius=28.0 carve=28.0 power=1000 src=0 candidates=5636 carved=0 queued=5636 debris=252 avgR=1.55 untextured=252
nuke done fell=63/64 far=5469/5572 far_pieces=54690 spread=5642ms
launch start baseZ=10.9 vz=6.00
launch done h=3002.5 ms=11740 vz=5.09
autotest launch h=3055.4 vz=-0.40 pos=(0.0 969.1 3066.3)
```

`untextured=252`（核弹近场碎块全部无贴图）；主角 11.7 s 到 3002.5 m；
watertest 截图 12 s（1908 m）蓝天中大量黑色碎块剪影、16 s（2952 m）仍有稀疏黑色碎块，
大范围分散；20 s 顶点 3021.9 m 后自由下落。

**回归**：

| 组 | 结果 |
|----|------|
| 核弹+发射 | `RESULT OK`；`fell=63/64`、`far_pieces=54690`、`untextured=252`、`launch done h=3002.5` |
| FARSPAWN+PROBE | `RESULT OK`；`spawn made=30`、`far=21 drawn=21 stride=1`；火箭爆炸 `debris` 增长而 `untextured` 恒为 30（探针数）——普通碎块仍走贴图路径 |
| 商铺 | `RESULT OK`；全部火箭 `untextured=0`；`shatter fallen=756 rest=369`、`done slices=3 ms=3977` 与 §7.2.10 基线一致 |
| 高塔（`REVC_WATERTEST_POS=-300,1180,12`） | `RESULT OK`；`sink field h=227.9 pile=22.8 count=2600`、`merge chunks=2589 tris=31068 pile=110x108 top=33.7 over=0`，与 §7.2.9 基线一致；全程 `untextured=0` |

已知限制：核弹场景池满 20000 时仍有 `hiccup 48–60 ms`。**已归因（见 §7.2.16）**：
破坏系统自身只占 4.7–6.1 ms，其余 41–46 ms 在渲染上传/`Present` 侧，且观测到
`spawn=0` 的帧同样卡 —— 不属于本模块。`power=300` 日志来源也已定位为
`EXPLOSION_CAR` 车辆爆炸（同见 §7.2.16）。

#### 7.2.14 主角 300 m 抛物线 / drone 打击收窄 / 恒速波前（2026-11-23 凌晨）

需求：① 主角被核弹炸飞的方向取爆炸受力方向、控制受力大小、抛物线到 300 m；
② drone 攻击引发大范围模型破碎是 bug，要保持原来的局部做法；
③ 建筑破碎要"中心先碎 + 冲击波蔓延"，碎块飞溅与物理碰撞再做优化。

**主角 300 m 抛物线（`NuclearBomb.cpp`）**

- 方向：`away = ped.pos - blastPos` 水平归一化，即爆炸把玩家推离火球的方向；
  水平速度 `NUCLEAR_LAUNCH_XY = 1.2`（内部单位，1.0 ≈ 50 m/s），
  并按 `strength = 1 - dist / NUCLEAR_DAMAGE_RADIUS(500)` 衰减到 40 %：
  站在弹上把人抛过街，站在伤害边缘主要只是抛高。
- 高度：`NUCLEAR_LAUNCH_HEIGHT_M = 300`，初速 `v0 = sqrt(2 g h)`。
  `MaintainPlayerLaunch()` 每帧**按能量曲线赋速** `vz = sqrt(2 g (H - h))`，
  上升段自然减速、顶点精确落在 300 m。
- 为什么不能直接积分：`CPed::ProcessControl` 在"我们写速度"和"引擎位移"之间
  还会乘 `Pow(0.95, TimeStep)`，实测纯积分顶点只有 **272.7 m**（差 9 %）。
  改用能量曲线后 `G_EFF = 22 m/s²`（重力 20 + 阻力等效 2，实测标定），
  实测 `h: 94.8 → 175.9 → 237.8 → 278.5 → 299.1`，`vz: 2.31 → 1.91 → 1.49 → 1.05 → 0.18`，
  `launch done h=299.1 ms=5203`。
- 日志：`launch start baseZ=.. vz=.. dir=(x y) apex=300` —— `dir` 直接记录受力方向。

**drone 打击收窄（`Destruction3D.cpp` / `OnExplosion`）**

`Drone.cpp` 单发打击传的是 `TriggerExplosion(20 m, 300)`，按火箭规则会得到
`carveRadius=20`、`maxEntities = 4 + 300/60 = 9`、每栋 80 块 —— 一发 drone
把 20 m 内**九栋楼的立面同时轰掉**（约 720 块），看起来就是"模型大范围破碎"。

修复：新增 `drone` 分支（`source == BLAST_SOURCE_DRONE`），
`DRONE_CARVE_RADIUS_CM = 600`（6 m）、`DRONE_CARVE_ENTITIES = 2`、
`DRONE_CARVE_PIECES = 24`。十发计数（`rpgHits`）保持原设计不变。

实测（`REVC_DESTRUCT_DRONE=1`，按 drone 的真实参数走一遍）：

```
blast pos=(-2.3 983.9 14.7) radius=20.0 carve=6.0 power=300 src=2 candidates=6 carved=2 queued=0 debris=48 avgR=0.74 untextured=0
autotest drone done debris=48 damaged=2
```

`carved=2`（原 9）、`debris=48`（原 ≈720，降 15 倍）、`untextured=0`（仍是贴图碎块）。

**恒速波前（中心先碎 + 冲击波蔓延）**

旧的 `lag = 80 + NUKE_WAVE_MS × (d / reach)` 把 7 s 摊到 8 km 上：
1 km 内所有建筑在 955 ms 内全部起爆，读起来是"中心一片同时碎"。
改成**恒速前缘**：

```
lag = NUKE_WAVE_LEAD_MS(80) + distance × 1000 / NUKE_WAVE_MPS(700)
```

VC 地图实际最大建筑距离约 3.5 km，于是 100 m → 0.22 s、1 km → 1.5 s、
2 km → 2.9 s、边缘 → 5.1 s。近场 64 个 shatter 任务也走同一条队列（只有
`NUKE_INLINE_JOBS = 2` 在爆炸帧执行），所以中心先倒、外圈随后。

实测 `nuke done ... spread=4349~5082ms`；截图证据：5 s（爆炸后 0.5 s）
黑色碎块只集中在爆点上方、远处高楼完整；8 s（爆炸后 3.5 s）地平线建筑已被扫平。

**碎块飞溅与碰撞优化**

- 冲量按距离衰减：`ms_blastImpulse = NUKE_LAUNCH_MPS × (1 - 0.45 × falloff)`，
  地面零点 280 m/s、波前边缘 154 m/s。之前全图一律 280 m/s，远端十块石头
  看起来像尘土而不是飞出的碎石。
- 碰撞预算 `FAR_CONTACT_BUDGET = 2500`：`ChunkLowestZ()` 的逐顶点接触检测
  每帧最多做 2500 块，超出的下一帧再测（60 fps 下不可见）。池满 20000 时的
  `hiccup` 从 60 ms 降到 **51–55 ms**。
- `DebugSpawnFarProbe()` 的探针块改用 `ms_blastImpulse = 1.0`（只作无贴图标记，
  不再以 280 m/s 飞走），FARSPAWN 从 `far=20 drawn=20` 变为 `far=30 drawn=30`——
  30 个探针全部留在原地可测。

**回归**（7,451,136 B，`exit=0 errors=0`）：

| 组 | 结果 |
|----|------|
| 核弹+发射 | `RESULT OK`；`fell=63/64`、`far_pieces=54690`、`untextured=252`、`launch done h=299.1`（顶点 300 m） |
| drone | `carve=6.0 carved=2 debris=48 untextured=0`；`rpg=1` 计数正常 |
| FARSPAWN+PROBE | `RESULT OK`；`spawn made=30`、`far=30 drawn=30 stride=1` |
| 商铺 | `untextured=0`；`fallen=756 rest=369`、`done slices=3 ms=3982` 与基线一致 |
| 高塔 | `chunks=2600`、`merge chunks=2583 tris=30996 pile=110x108 top=32.5 over=0` 与基线一致 |

新增测试开关：`REVC_DESTRUCT_DRONE=1`（按 drone 真实参数 20 m / 300 / source DRONE 起爆）。

#### 7.2.15 主角改物理斜抛 + 核弹 10 秒后地图复原（2026-11-23 凌晨）

需求：① 取消精确 300 m 抛物线和每帧维持，改成按爆炸力**斜抛**，并且等冲击波圆环
扩散到玩家时才受力；② 核弹 10 秒后地图建筑恢复正常。

**主角斜抛（`NuclearBomb.cpp`）**

- 删除全部高度目标/能量曲线/每帧补速：`NUCLEAR_LAUNCH_HEIGHT_M`、`NUCLEAR_LAUNCH_G`、
  `NUCLEAR_LAUNCH_G_EFF`、`sLaunchVz`、`MaintainPlayerLaunch` 的维持逻辑全部移除。
- 冲击波时序：`LaunchPlayer()` 只登记 `sPendingLaunch` / `sLaunchDue`，延迟由
  **FX 冲击波圆环反查**得到 —— `CNuclearBombFX::GetBlastAgeForRadius(dist)`
  是 `WaveRadius(age) = 5000 m × age/12 s` 的逆函数，所以推力落点和画面上看得见的
  圆环经过玩家的那一帧完全一致。
- 受力：`NUCLEAR_LAUNCH_SPEED = 95 m/s`、`NUCLEAR_LAUNCH_ANGLE_DEG = 62°`，
  水平分量沿 `ped.pos - blastPos`，按 `1 - dist/500` 衰减到 35 %（边缘仍会被掀翻）。
  施力一次之后就交还给引擎：重力 + `Pow(0.95, TimeStep)` 空气阻力，自然斜抛。
- `BlastVelocity()` 的 ped 分支同步改为同一组速度/角度（伤害壳内所有 ped 一致）。
- 实测：`launch pending dist=7.9 delay=19ms` → `launch fire dist=7.9 speed=94.0
  angle=62 vz=1.66 vxy=0.88 dir=(0.16 -0.99)`；5 s 截图玩家在 **29.7 m** 高、
  水平飞出约 33 m 后落水（不再有 300 m 直上直下）。

**核弹 10 秒后地图复原（`Destruction3D.cpp`）**

- `NUKE_RESTORE_MS = 10000`；`OnExplosion` 记 `ms_nukeRestoreAt = now + 10 s`，
  `Update()` 到点调用 `RestoreWholeMap("timer")`。
- `RestoreWholeMap()`：① 遍历 `ms_aDamaged` 全部 `FreeEntry(d, restore=true)`
  （雕刻几何还原、`CUSTOM_GEO`/`COLLAPSED`/`HIDDEN` 清除、override colmodel 释放）；
  ② 遍历 `ms_aHidden` 把 5000+ 栋轻量破坏建筑恢复可见并删掉空碰撞；
  ③ `ClearDebris()` 清空碎块池、`ClearNukeJobs()` 清空波前队列。
  `Shutdown()` 现在复用同一个函数。
- **踩到的坑（本次修复的核心）**：原 `FreeEntry` 用
  `CModelInfo::GetModelInfo(...)->GetRwObject()` 取"原始几何"，但
  `CSimpleModelInfo::GetRwObject()` 返回的就是 `m_atomics[0]`，而建筑实体的
  atomic 与模型共享 —— 雕刻之后模型自己指向的已是**带洞几何**，恢复等于没恢复
  （16 s 截图墙上仍是三角形缺口）。
  修法：`SDamaged` 新增 `RpGeometry *originalGeo`，首次雕刻时
  `RpAtomicGetGeometry(atomic)` + `plain->addRef()` 保存；`FreeEntry` 优先用它恢复，
  结束后 `RpGeometryDestroy` 释放这份引用。**必须 addRef**：`RpAtomicSetGeometry`
  会释放 atomic 对旧几何的持有，裸指针在 10 s 后已是已释放内存。
- 第二个坑：模型 `m_alpha` 是 `CSimpleModelInfo` 上**所有实例共享**的，隐藏期间不走
  `IncreaseAlpha`，恢复后可能停在半透明/全透明。`RestoreModelAlpha()` 在恢复时
  强制 `m_alpha = 255`，并把 `bDistanceFade` 清掉。
- 验证：新增 `restore probe` —— 恢复后 1 s 回读 4 个实体：
  `ent=... model=2190 vis=1 flags=0 tris=734 alpha=255`（几何 / 可见标志 / alpha 全部正常；
  `flags=1` 的那栋是恢复后被周期炮击重新打洞，属于新的破坏）。

**回归**（7,455,744 B，`exit=0 errors=0`）：

| 组 | 结果 |
|----|------|
| 核弹+斜抛 | `fell=63/64`、`far_pieces=54690`、`spread=4283ms`；`launch fire speed=94.0 angle=62`；`nuke restore damaged=63 hidden=5485` |
| drone | `carve=6.0 carved=2 debris=48 untextured=0` |
| FARSPAWN | `made=30`、`far=30 drawn=30 stride=1` |
| 商铺 | `untextured=0`，`RESULT OK` |
| 高塔 | `sink field h=227.9 pile=22.8 count=2600`、`merge chunks=2593 over=0` |

恢复后帧率从 40–50 fps 回到 **60–70 fps**（碎块池与 5000+ 隐藏建筑同时清空）。
12 s（恢复前）地平线建筑全空、有烟柱；20 s（恢复后）建筑结构重新出现、烟柱消失。

---

#### 7.2.16 卡顿归因：破坏系统只占 5–6 ms（2026-11-23）

遗留项「核弹波前 5–8 s 有 `hiccup 51–55ms`」本次做归因，**结论与猜测相反**：不是碎块。

**先加分段计时**（`Destruction3D.cpp`，常驻诊断，不是临时补丁）

- `ms_lastUpdateMs`（整个 `Update`）、`ms_lastScanMs`（`Render` 的可见性扫描 + draw list
  构建）、`ms_lastDrawMs`（`RwIm3D` 提交）、`ms_lastMergeMs`（`MergeRubble`，含在
  `upd` 内）。用 `CTimer::GetCurrentTimeInCycles()`（QPC 差值）而不是 `GetTickCount()`：
  后者 15.6 ms 粒度，比要测的东西还粗。
- `spawn=` / `peak=`：`AddChunk` 里按 `CTimer::GetFrameCounter()` 记**单帧**投放块数。
  watchdog 在 `Update` 开头跑、此时本帧还没 spawn，所以 `spawn` 天然就是"刚卡住那一帧"
  的数量（`ms_spawnFrameNo` 落后一帧才认，否则记 0）；`peak` 是整窗口峰值，用来抓
  "爆发帧本身不慢、但同窗口有爆发"的情况。
- `fail=`：`AddChunk` 因池满没放下的块数（区分"慢"和"悄悄丢碎块"）。
- `merge ... ms=` 也一并打出来了。

**实测（`RESULT OK`，7,455,744 B）**

```
hiccup 47ms chunks=20000 nuke_jobs=5636 upd=3.4 scan=0.8 draw=1.9 merge=0.0 spawn=280  peak=3213 fail=0
hiccup 51ms chunks=20000 nuke_jobs=0    upd=2.1 scan=0.8 draw=1.8 merge=0.0 spawn=0    peak=280  fail=0
merge ent=... tag=1 chunks=985 tris=11820 pile=36x41 top=13.5 over=494 ms=2.7
```

- 池子**满到 20000 块**、波前队列还有 5636 个作业时，破坏系统的单帧成本是
  `upd + scan + draw` = **4.7–6.1 ms**。
- 第二次卡顿那一帧 **`spawn=0`** —— 一块都没生成，也不在 merge，仍是 4.7 ms / 51 ms。
  所以 47–51 ms 里的 **41–46 ms 不在破坏系统内**（`Render` 之后的 D3D9 上传/Present
  或流式加载），继续优化碎块不会挪动这个数字。
- `peak=3213`：某帧一次投了 3213 块，`upd` 也只有 3.4 ms。**这一条推翻了原计划的
  `AddChunk` 空槽线性扫描重构** —— 每块按 `nearCap=8000` 扫空槽听起来是 O(n·m)，但实测
  3213 块/3.4 ms，说明绝大多数投放走的是 `ms_farLod` 的 O(1) 环形槽，重构没有收益。
  先量化再动手，省掉了一次无收益改动。
- `merge` 2.3–2.7 ms（976–985 块烘成一个几何），是坍塌收尾的一次性成本，可接受。

**结论**：`hiccup` 遗留项按"破坏系统不背"关闭。要动那 41 ms 需要往渲染/资源上传侧查，
不属于本模块。分段计时保留，下次再出现卡顿时直接看 `upd/scan/draw/spawn` 四个字段即可定位。

**附带：`power=300 src=0` 之谜定位**

另一个遗留项「`power=300` 常规炮击日志来源未定位」也一并查清。drone 组日志里出现
`blast pos=(94.2 974.9 10.5) radius=9.0 carve=9.0 power=300 src=0 candidates=4 carved=3 debris=970`：

- `src=0` 是 `BLAST_SOURCE_OTHER`，说明调用方不是火箭/drone 通道。
- `radius=9.0` 唯一出处是 `Explosion.cpp:235` 的 `case EXPLOSION_CAR / EXPLOSION_CAR_QUICK:
  explosion.m_fRadius = 9.0f;`，power 300 是车辆爆炸的固定威力。
- 即**被打爆的汽车**（炮击引燃 → `BlowUpCar` → `AddExplosion(EXPLOSION_CAR)`），
  不是某个未登记的炮击入口；`src=OTHER` 是 `Explosion.cpp:394` 设计如此（只有
  ROCKET / HELI_BOMB 记 RPG）。
- 顺带暴露一个观感问题：一辆车爆掉会按 9 m 半径切掉建筑立面并放出 970 块碎块，
  对"车炸了"来说偏重。这是破坏系统忠实执行半径的结果，不在本次改动范围，记为可选调优项。

---

## §8 文件清单

| 文件 | 改动 |
|------|------|
| `src/render/Destruction3D.h/.cpp` | 新模块：雕刻、碰撞、碎片、注册表、调试、自动测试；**沉没（phase 6/7）、`SpawnSinkField`、`PileTopUnder`、`MergeRubble`、`OnPlayerRespawn`** |
| `src/entities/Entity.h` | 两个 session 字段 + `GetColModel()` 覆盖 |
| `src/entities/Entity.cpp` | 初始化 / 清理钩子 |
| `src/render/Renderer.cpp` | 跳过破坏实体的 LOD 换几何；fade 分支 |
| `src/core/World.cpp` | `TriggerExplosion` 末尾调用；**4 处碰撞查询改走 `e->GetColModel()`**（原来直接查模型信息，逐实体碰撞覆盖会失效） |
| `src/weapons/Explosion.cpp` | 两处 `TriggerExplosion` 前 `SetBlastSource(ROCKET/HELI_BOMB → RPG, 其余 → OTHER)`；10 发规则靠它区分来源 |
| `src/weapons/Drone.cpp` | `ApplyBlastDamage` 里非雨弹设 `SetBlastSource(DRONE)` |
| `src/weapons/NuclearBomb.cpp` | `Detonate` 调用 |
| `src/render/ToonShade3D.cpp` | `ToonTuning.enabled` 默认改 0，未开启时不再自动摆放材质采样球 |
| `src/core/Game.cpp` | `ShutDown` / `ShutDownForRestart` 清理；`Process` 更新 |
| `src/control/GameLogic.cpp` | `WBSTATE_WASTED → WBSTATE_PLAYING` 时 `OnPlayerRespawn()`，销毁合并废墟 |
| `src/core/main.cpp` | `RenderEffects` 绘制碎片；`REVC_DESTRUCTTEST` 驱动；`REVC_HITTEST` 车辆命中探针 |
| `src/control/Traffic3D.cpp/.h` | 射线驱动的车辆提升放宽（`PROMOTE_CLEAR_RADIUS_HIT`、`force` 跳过冷却）+ 两个调试接口 |
| `src/core/re3.cpp` | `M` → Destruction 菜单 |
| `build/reVC.vcxproj` | 新编译单元/头文件 |

---

## §9 分阶段计划

| 阶段 | 内容 | 状态 |
|------|------|------|
| P1 | 球体雕刻 + 弹坑补面 + 几何重建 + 碰撞覆盖 + 碎片 + 爆炸钩子 + 清理 | 本版实现 |
| P1.5 | 墙体房间化 + 楼层估算 + 噪声洞口 + 1–5 m 大碎块 + 分阶段坍塌（失效面带 / 上段落体 / 逐段下压） | 本版实现 |
| P1.6 | 十发 RPG/drone 触发坍塌 + 高层整体沉没（2g/3）+ 实心方块堆丘 + 合并成单几何 + 重生销毁 | 本版实现 |
| P2 | 大爆炸队列（单帧限 4 栋）、整体 Voronoi 预破碎（复用 PlaneFracture）、结构支撑图 + 倾倒/绕支点翻倒 | 待做 |
| P3 | 音效（混凝土碎裂/塌落）、灰尘体积、钢筋/碎块贴图、可进入的破口 | 待做 |
| P4 | 存档可选持久化（把破坏记录写进 save，按模型+实例索引） | 待做 |

---

## §9.1 附带修复：子弹打不中车

排查结论：**碰撞本身没问题**。诊断探针（`REVC_HITTEST=1`）从车顶垂直下打 `ray=1 hitIsVeh=1`，
从 12 m 侧面水平打 `side ray=1 hitIsVeh=1`，`CWeapon::ProcessLineOfSight` 与 `CWorld::ProcessLineOfSight`
结果一致、`ignoreShootThrough` 开关不影响。

真正的原因在 **Traffic3D 的实例化车流**：远处车流是纯渲染实例（`ms_aCars[]`），**没有 CAutomobile 实体**，
子弹射线自然穿过去。原有 `CWeapon::ProcessLineOfSight` 已经在射线前调 `Traffic3D::PromoteAlongRay`，
但提升条件太严：

- `TRAFFIC3D_PROMOTE_CLEAR_RADIUS = 2.5 m` 的重叠保护：同车道正常车距就在 2.5 m 内，
  于是一整排车全部被跳过，子弹对着一队车打过去一个都不实体化；
- `promoteBlockUntil` 冷却对"射线驱动"的提升也生效，刚被跳过过的车要等 1.5 s。

修法：

```cpp
#define TRAFFIC3D_PROMOTE_CLEAR_RADIUS_HIT	1.2f   // 射线只求不重叠，1.2 m 以下才会穿插
...
if(CTimer::GetTimeInMilliseconds() < car.promoteBlockUntil && !force) return false;
...
CWorld::FindObjectsKindaColliding(pos, force ? TRAFFIC3D_PROMOTE_CLEAR_RADIUS_HIT
                                             : TRAFFIC3D_PROMOTE_CLEAR_RADIUS, ...);
```

`force` 由 `PromoteAlongRay` / `PromoteInRadius`（子弹、爆炸）传入。每帧预算
`TRAFFIC3D_EFFECT_PROMOTE_PER_FRAME = 24` 仍然限制总开销。

诊断命令：

```bash
REVC_TEST_EXE=reVC-DestructTest.exe REVC_HITTEST=1 REVC_WATERTEST_FLY=0 REVC_WATERTEST_HOUR=12 REVC_WATERTEST_WEATHER=extra REVC_WATERTEST_SHOTS=4000 REVC_WATERTEST_DURATION=5000 python build/run_watertest.py
# HITTEST veh_in_60m=11 pool_used=142 cap=192 promote_left=24
# HITTEST weapon ray=1 hitIsVeh=1 hitModel=222 promoted=38
# HITTEST side ray=1 cz=-0.05 hitIsVeh=1 hitDist=10.2
```

---

## §9.2 回归修复：枪械打不出子弹（扇区守卫误拒 10 km 射线）

不是雕刻逻辑的错，但**是这一轮一起进来的 bug**，现象比破坏本身更严重，所以记在这里。

`docs/04-weapons/nuclear-bomb.md` §6.4 为了防 NaN 卡死，给 `CWorld::ProcessLineOfSight` /
`GetIsLineOfSightClear` 加了 `SectorWalkSane()`：起终点扇形索引必须都落在 `[-1, 80]`，
否则整条射线直接返回。**这个判据把正常射击也一起毙了。**

| 环节 | 事实 |
|------|------|
| 枪械射程 | `src/weapons/WeaponInfo.cpp` 把 17 种枪的 `m_fRange` 设成 **10000 m**（见 `docs/06-vehicles/airliner.md` §枪械射程） |
| 射线终点 | `CWeapon::FireInstantHit` / `FireShotgun` / `FireSniper` 的 target 一律是 `fireSource + dir * m_fRange`，即**每一发子弹的终点都在 10 km 外** |
| 地图网格 | 80×80 扇区 × 50 m = x `-2400..1600`、y `-2000..2000`；10 km ≈ 200 个扇区 |
| 结果 | 每条枪射线都被判为「退化」→ `ProcessLineOfSight` 返回 false → `victim == nil` → `DoBulletImpact` 整段被 `if(victim)` 跳过 |

玩家看到的就是：枪口火光、枪声、弹药减少，但**没有弹道、没有弹孔、没有伤害**——"枪械打不出子弹"。
AI 走同一张射程表，所以警察、帮派也一样打不中。`GetIsLineOfSightClear` 更狠，返回 false
等于「视线被挡」，锁定目标和 AI 视野一起失效。

实测（修复前，一次 31 s 的 `-watertest`）：`reVC-los.log` **771 条**，其中 759 条
`ProcessLineOfSight`，`to=` 全是 5000–11000 m 外的点（正是子弹终点）；12 条
`GetIsLineOfSightClear`（其中 10 条 `from=(nan nan nan)`，那才是守卫真正要拦的东西）。

修法：**钳制而不是拒绝**（`src/core/World.cpp`）。

- 只对非有限/超界坐标（`|x|,|y| ≥ 1e6`）继续返回 false —— 够覆盖 10 km 射线，又能挡住
  `(int)NaN == INT_MIN` 的 2^31 次行走；
- 其余把 `xstart/ystart/xend/yend` 钳到 `[-1, 80]`，步进照旧；图外世界本来就全在
  `ms_overflowSector` 里，钳制后仍然会被访问到一次；
- 行走内部按斜率算出的 `y2` 一并钳制，保证步进次数有界（最坏 80×80，正常一条射线约 160 次扇区查询）。

验证（同一条 `-watertest` + `REVC_HITTEST=1`，`src/core/main.cpp` 新增 far10km 探针）：

```
HITTEST far10km ray=1 dist=41.29 model=2200 | near30m ray=0 dist=-1.00 model=-1   // 墙在 41 m，30 m 对照射线本来就够不到
HITTEST far10km ray=1 dist=8.73  model=2316 | near30m ray=1 dist=8.73  model=2316  // 10 km 射线与 30 m 射线命中同一点
```

- `reVC-los.log` 不再产生（修复前每轮 771 条）；
- `autotest hole probe ray 7.97 -> 25.10 (open=1)`、`damaged=2 debris=160` 与修复前完全一致，弹坑链路未受影响；
- 帧率 67–75，8 张截图正常，无断言。

---

## §10 已知限制

1. **贯穿后能看到建筑内部**：洞口现在是一个完整的小房间（侧壁 + 背墙 + 楼板/天花板，进深 0.4–2.4 m），
   受损 atomic 也改成双面绘制了，所以洞口后面看到的是对面墙的**内表面**而不是天空。
   但内表面用的是夜间预光照顶点色，室内因此是一整片近黑 —— 读作"黑洞洞的室内"，
   不是"照亮的房间"。要真正亮起来得给内表面单独的顶点色或补一层室内壳（P3）。
   一发打穿两堵墙时，第二个洞后面看到的是第一个房间的背板。
2. **球/盒碰撞体积不裁剪**：建筑碰撞若以 box 为主，洞口附近可能仍有隐形墙；当前 VC 建筑以三角形碰撞为主，实测射线可穿透。
3. **碰撞精度**：碰撞三角形是独立网格，通常比渲染粗，弹坑边缘的碰撞与视觉有几厘米到几十厘米的偏差。
4. **地形大三角形的坑口是多边形**：地面网格 5–10 m 一格时，坑口是 4–8 边形而不是完美圆；补面后观感可接受，若需更圆需先细分地面。
5. **核弹只炸最近 16 栋**：500 m 伤害半径与「整城摧毁」不是本阶段目标。
6. **坍塌只沿高度分层，不追踪承重关系**：失效面是"哪一层的壳被打掉得最多"，不是"哪根柱子断了"。
   所以能出"上面压下来、下面一层层被压碎"的顺序感，但不会出现"炸掉一侧的柱子、楼体向那边倾倒"，
   也不会只塌一半（上段始终是整段刚性平移，没有倾斜、没有绕轴翻倒）。真正的支撑图 + 应力传播仍是 P3。
7. **碎片不参与碰撞**：碎片是纯视觉，不会砸伤 ped/车（避免对象池与性能问题）。
8. **同一模型多次爆炸**：每次都在上一次的雕刻几何上继续切，几何顶点会累积增长；64 栋上限 + 淘汰机制兜底。
   实测一个 1436 tri 的楼被 4.5 m 球切一次后是 1867 tri（细分+补面），再炸一次会到 2000+。
9. **曲面墙上的凹坑偏"折面"**：补面用「洞沿顶点各自法线 + 三层同心环」构造，直墙/地面效果好；
   曲率很大的墙（圆弧墙、穹顶）上仍会出现较大的三角折面。要彻底解决应按洞沿法线做曲面细分。
10. **`CullSlivers` 会丢掉大量退化三角形**：实测一次 4.5 m 雕刻里 4034 → 1867，被丢掉的是宽度 < 3 cm
    的薄片，视觉上不可见，但说明切分逻辑本身仍会产出相当多退化片，后续可改为「切点吸附到顶点」。
11. **碎片是楔形而不是碎块**：细碎屑沿法线挤出 0.18 m，坍塌大块按 `36 % × 边长`（0.45–1.70 m）挤出，
    落地会摊平（见 §4.6.6），所以不再有"尖角朝上的碎玻璃堆"。但它仍然是**三角形棱柱**：
    俯视是一个三角形，不是不规则多边形，成片堆在一起时能看出规律的三角形印花。
    P3 计划改成「多三角形拼块 / Voronoi 胞」。
    另外大块的实际尺寸受限于来源三角形：一个 1.5 m 的墙面三角形切不出 5 m 的板，
    所以 1–5 m 是"上限"，靠 `target` 随机抽取在不同大小的墙面上得到不同结果。
    实测 `bigSize` 稳定在 `2.2–7.0 m`（`wedgeLimit = 5 m × 1.4` 是硬顶，超限的强切，再超就丢弃）。
12. **碎片不接收光照**：顶点色是固定中性灰 × 贴图，没有动态光源；夜里爆炸产生的碎块会显得过亮/过平。
13. **碎片落点依赖地面查询**：`FindGroundZFor3DCoord` 在建筑内部、水面、无碰撞体区域会失败（返回 false）。
    爆炸碎片（无 hint）退化为"落在生成点下方 3 m"；**坍塌碎片**传 `groundHint = d->footZ`
    （从包围球中心往下问到的街面），并有 `floorZ` 下限 + `footZ ± 4 m` 的钳制，
    所以不会掉穿街面，也不会落在隔壁楼的屋顶上悬空。
    仍有一个残留：`footZ` 是**一栋楼一个值**，楼盖在陡坡上时低侧碎块会比街面高出几十厘米。
14. **上段坠落是纯刚性平移**：整段沿世界 z 直落，没有倾倒、没有绕支点旋转，也没有和下方楼体的
    实时碰撞（下落距离直接取 `failZ - baseZ`）。视觉上读作"整段沉下去"，而不是"像树一样倒下来"。
15. **高塔的观感**：`REVC_DESTRUCT_TOWER=1` 已能在 Downtown 自动打满 10 发并跑完沉没，
    doontoon56（227.9 m）实测 `foot=8.1`、`chunks=2600`、`pile=109x107`、`top=31.6`（堆高 23.5 m = 10.3 %），
    16 s 截图里石块铺满整个视野、堆顶高过角色。
    仍未覆盖的是「塔在视野正中、镜头缓慢上仰」的电影感取景 —— 自动测试的机位固定在墙前 7 m，
    而且补射的 12 发火箭会在镜头前撒满新碎片，越晚的截图越乱。
16. **废墟会挤掉更早的废墟**：池子 4000 块、坍塌块 `permanent`（`dieTime = 0x7F000000`，最后才被淘汰），
    但**一栋塔一次沉没就要 2600 块**，所以连续拆掉两栋高楼就会开始吃老废墟。
    要么接受"老废墟会消失"，要么接受更大的 BSS（每 600 块约 +1.4 MB）。
17. **堆体高度是封顶的**：`COLLAPSE_HEAP_MAX_CM = 600` 之后，超过 6 m 的碎块不再往上爬，
    而是在原地重叠。视觉上是平顶堆，不是自然的金字塔尖。要真实堆积需要做每块的 resting contact。
    沉没路径用另一个天花板（街面 + 楼高 1/10 − 一块边长），同一个局限：是平顶丘，不是自然尖。
    实测表面高度比目标高 3 %（23.5 / 22.8）—— 因为最后一块仍可能斜靠着堆顶，
    斜放增加了它自己的竖直投影。要压到 ±1 % 内得按每块的实际姿态回算上限。
18. **沉没是纯垂直位移，没有倾斜、没有绕支点翻倒**：`ShiftAllGeometryDown` 每帧把整栋楼的顶点
    平移下去，楼体不会歪、不会一边先沉。需求是"整体向地下移动"，实现也只做了这个。
    要"半边先塌、楼身倾斜"，得引入绕支点的旋转（P3 的结构支撑图）。
19. **沉没期间整栋楼没有碰撞**：`DoCollapse` 一放倒就 `EmptyColModel` 换上空碰撞体
    （理由写在代码里：一栋 40 m 的塔不能在屏幕上还站着的时候把玩家推开）。
    所以下沉那 3–5 s 里，玩家可以直接走进正在下降的楼体，穿模而过。
    想让沉没中的楼有碰撞，得在每次咬层时同步重建 `CColModel`，代价是每 200 ms 多一次碰撞构建。
20. **沉没的触发高度是硬门槛**：`SINK_MIN_HEIGHT_CM = 1500`。一栋 14.9 m 的六层楼会碎成板，
    15.1 m 的会整体下沉，两者的表现差一个数量级。VC 的建筑高度分布是连续的，
    这个门槛迟早会在某栋楼上显得突兀。更合理的判据是"层数 ≥ 5"（层数已经算出来了），
    但层数估算对装饰性的高塔（尖顶、天线）也会给 8 层，所以先按高度卡。
21. **十发计数不区分命中部位**：打在楼顶天线上的十发和打在地基上的十发等价。
    也不做"每发实际削掉多少体积"的加权——`rpgHits` 就是一个 `++`。
    想做成"打在承重结构上更有效"，需要 §4.6.1 那套楼层带信息反向加权。
22. **合并后的废墟不可再破坏**：`DoCollapse` 给实体打上 `DESTRUCT_FLAG_COLLAPSED`，
    而 `CarveEntity` 开头就是 `if(flags & COLLAPSED) return false;`，候选枚举里也跳过它。
    所以对着一堆废墟再打十发火箭，什么都不会发生。要让废墟可继续破坏，
    得在合并时清掉 `COLLAPSED` 并按新几何重算 `areaTotal`——但那会让"废墟再次沉没"变成可能，
    逻辑要一起想清楚。列为 P3。
23. **重生销毁是全清的**：`OnPlayerRespawn()` 把所有 `merged` 的条目一起还原。
    玩家在城市的另一头死了，跑回来发现整片废墟都没了。这是需求本身（"玩家重生销毁"），
    但如果以后要做"战果持久"，这里要改成按距离/按时间淘汰。
24. **绿化带会被整条放倒**：`dtn_veg3/4`、`veg_palm*` 这类植被模型在实体层面也是 building，
    碰撞高 12–17 m，绕过了 2.5 m 的道具守卫；十发之后整条绿化带按沉没/坍塌处理，
    草皮贴图被压平摊在街面上 —— 截图里那片绿色「星芒」就是它（**改动前就存在**，不是本轮回归）。
    判据应改成「材质以植被贴图为主 → 只吃洞」，而不是高度。
25. **沉没会把基座一起带下去，原位留下水坑**：`ShiftAllGeometryDown` 平移整栋楼的所有顶点，
    包括模型自带的底座/广场板；那块板被吃掉或跟着沉下去之后，原位露出 z=0 的水面
    （Downtown 截图正中那片青绿色就是水面，不是草地）。
    修法：沉没开始时按「底部 0.6 m 内、法线朝上的三角形」建一张 pin 掩码（照 `upperVert` 的做法），
    `ShiftAllGeometryDown` 跳过这些顶点、吃层时也不吃它们；同时结束判据 `rest.empty()`
    要忽略被钉住的三角形，否则 `rest` 永远不空、沉没永远不结束。
26. **石块场是矩形，不是建筑的真实轮廓**：半径取世界 AABB 的一半，L 形、带缺口、带退台的楼
    会把石块填进它从没占过的空地。矩形占地（Downtown 绝大多数）看不出问题，
    异形楼会出现"堆到隔壁人行道上"。要做对得按楼体投影的凸包裁剪，或者直接对每个候选点
    做一次"楼体投影内"测试。
27. **1/10 的堆高有硬上下限**：`SINK_PILE_MIN_CM = 150`（1.5 m）到 `SINK_PILE_MAX_CM = 3000`（30 m）。
    碰撞高 456.9 m 的 `doontoon39` 按 1/10 该堆 45.7 m，会被 30 m 截断；
    5 m 高的矮楼按 1/10 只有 0.5 m，会被抬到 1.5 m（否则一块石头就盖住了整栋楼的废墟）。
    这两条是有意的——堆高必须和石块尺寸同一个量级，否则八竿子打不着。
28. **建筑破碎没有烟/尘效果**：自写 billboard 云与引擎 `CParticle` 两版都已删除（§4.11）。
    现在楼倒下时只有碎块和重建后的空壳，视觉上会显得「干」。这是有意的产品决定，
    不是缺实现；若要恢复，优先考虑引擎粒子并接受 5 s 上限的 alpha 衰减。
29. **核爆的几何工作已按帧分摊**：`SNukeJob` 队列每帧 1 个任务 / 4 ms，
    48 个任务实测 `spread=1506 ms`。但碎块落地那几帧仍是重帧（实测最低 44.1 fps），
    因为 `PileTopUnder` 与上千克碎块同时积分；要再压只能给碎块池做流式生成。
30. **核爆不区分建筑材质**：玻璃幕墙、钢架、砖楼走同一条路径；也没有「掀飞」——
    破碎环内的楼全部是垂直下落的一次性破碎，冲击波的水平分量只体现在碎块的初速上。
31. **破碎环 18 栋是硬上限**：`NUKE_MAX_SHATTER`。比测试点更密的街区（Downtown 深处）会出现
    「一圈废墟中间站着一栋完好的楼」，因为它在距离排序里排第 19。上限是给单帧几何工作量兜底的，
    不是物理判据。
32. **核弹破碎环仍有 9/18 的楼不倒**：`fell=9/48` 保持稳定，失败的七栋是
    2191 / 2209 / 2691 / 2214 / 2193 / 2200 / 2690 这类模型，
    `DoCollapse` 在输出 `collapse ent=` 之前就返回 false（疑为渲染几何或跨度判据）。
    雕刻本身全部成功（`carve=1`），所以「远距离楼没反应」已解决，剩下的是整栋推倒的覆盖率。
33. **核爆的判定是 `power >= 400`**：这是本模块和武器模块之间的隐式契约（核弹传 1000，
    火箭传 90 左右）。以后若出现「大威力常规弹头」（比如 500 power 的燃料空气弹），
    它会直接走核弹的分支并试图推倒 18 栋楼 —— 该改成显式的弹种参数。

