# reVC 客机（AIRTRAIN）改造总结

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 代码基线：`hunter-flight-test-20261101-30` 交付时的源码状态
> 机型：`MI_AIRTRAIN`（ID 180），49 m 长、32 m 翼展
> 文档版本：v2.0（2026-11-10）

---

## §0 TLDR

客机从原版的"脚本航线装饰模型"被改造成一套完整的实体载具系统，包含六个部分：

| # | 模块 | 一句话结论 |
|---|------|-----------|
| 1 | 实体与航线 | 7 架脚本航班成为真实 `CPlane`（有碰撞、可被击毁、3 s 同槽补刷），调试菜单可生成一架自由飞行的客机 |
| 2 | 飞行模型 | 重机型独立气动：0.80 g 推力、50°/s 俯仰、85°/s 滚转、18°/s 偏航；油门锁存、可反推 −35%、无自动配平、可全滚转/全筋斗 |
| 3 | 损坏状态机 | 1000 点耐久，撞击按 Δv 计伤；血量归零进入 `m_nDestructionStage=1` 残骸状态，残骸继续受物理与燃烧控制 |
| 4 | 解体系统 | Chaos 风格加权 Voronoi 把机身蒙皮切成 160–280 片（按撞击能量），保留涂装、混凝土切面、15 s 寿命、纯 Im3D 绘制 |
| 5 | 仪表 UI | 右下角 150×168 面板：油门/反推百分比、高度、姿态仪（人工地平线 + 俯仰梯 + 坡度刻度） |
| 6 | 世界配套 | 武器射程 10 km、远裁剪 ≥8 km、客机爆炸按壳体距离判定、Q/E 不再切客机侧视相机、爆机后可任意速度下机 |
| 7 | **机翼碰撞** | 原版碰撞体只有机身一串球（x 全部 ≤3.9），机翼完全没有碰撞；现在按真实几何补 58 个球覆盖整个翼面 |

关键数字一览：

| 参数 | 数值 |
|------|------|
| 航线航班数 | 7 |
| 基础环线周期 / 5× 后周期 | 524.288 s / 104.857 s |
| 航班间隔（5×） | 14,979 ms |
| 航线总长 / 航点数 | 20,745.4 m / 336 |
| 发动机最大推力 | 0.80 g |
| 初始耐久 | 1000 |
| 单次解体碎片数 | 160–280（能量 0–1） |
| 碎片寿命 / 淡出 | 15 s / 1.6 s |
| 碎片池上限 | 384 |
| 枪械射程 | 10,000 m |
| 远裁剪 / 雾起点 | ≥8,000 m / ≥7,500 m |
| 被毁航班补刷延迟 | 3,000 ms |
| 残骸自动清理 | 死亡后 60 s、屏幕外且距玩家 >7.5 m |

---

## §1 载具实体与航线系统

### 1.1 为什么必须用 `CPlane`

`MI_AIRTRAIN` 的 DFF 只带两个飞机轮 dummy，没有汽车类悬挂/车门结构；用 `CAutomobile` 承载会在构造函数阶段崩溃。音频代码与路径代码也都期望该模型由 `CPlane` 驱动。因此客机实体从头到尾都是 `CPlane`，不能用普通汽车类绕过。

相关：`src/vehicles/Plane.cpp:68`（构造函数）、`src/core/re3.cpp:920`（注释记录了这次结论）。

### 1.2 调试菜单生成：`SpawnAirlinerNearPlayer`

入口：Debug 菜单 `Spawn > Spawn Airliner nearby`（`src/core/re3.cpp:1054`）。

生成规则（`src/core/re3.cpp:910`）：

- 在玩家前方 45 m 生成 `CPlane(MI_AIRTRAIN, MISSION_VEHICLE)`；
- 起落架高度取碰撞盒最低点，再抬高 2 m；找不到地面时抬高 40 m；
- 朝向取玩家 heading，状态 `STATUS_ABANDONED`，解锁、可碰撞、非 BIGBuilding；
- `m_bFreeFlight = true`，这一步很关键：否则玩家一下车，客机会落回脚本航线分支，被瞬移回 `flight.dat`；
- 客机没有 `ped_frontseat` dummy，因此把 `CAR_POS_FRONTSEAT` 下调 1 m，避免驾驶员坐在模型原点、相机跟着错位；
- 若玩家不在车内，直接 `WarpPedIntoCar` 进入驾驶位。

### 1.3 航线客机：7 架真实实体

早期版本的三架航线机只是"每帧瞬移的模型"；现在它们与普通载具一样存在：

- 由 `SpawnRoutePlane(slot)` 统一创建（`src/vehicles/Plane.cpp:969`）：
  - `new CPlane(MI_AIRTRAIN, PERMANENT_VEHICLE)`；
  - `bUsesCollision = true`、`bIsBIGBuilding = false`，进入扇区实体列表而不是大建筑列表，因此子弹、火箭、爆炸、碰撞都能命中；
  - `bIsLocked = true`（玩家不能直接抢航线机），`m_bRouteFlight = true`，`m_nPlaneId = slot`；
  - `CWorld::Add(plane)`。
- 脚本分支每帧根据 `flight.dat` 重新摆放矩阵（`src/vehicles/Plane.cpp:605-628`）：
  - 位置取前后两个路径采样点的中点，`z += 4.3f`；
  - 速度写入 `m_vecMoveSpeed = fwd * PlanePathSpeed / 60`；
  - 因为实体被瞬移，扇区归属不会由 `ProcessShift` 自动更新，所以调用 `UpdateRouteSectorLists(this)`（`Plane.cpp:636`），只有覆盖的扇区范围变化时才真正 `RemoveAndAdd()`（`Plane.cpp:944-966`）；
  - 距相机 2D 距离超过 300 m 时标记 `m_isFarAway`；
  - 高度 >100 m 时向尾迹系统 `CPlaneTrails::RegisterPoint` 注册尾迹（`Plane.cpp:359-361`）。尾迹数组为 `NUM_ROUTE_PLANES + 3 = 10` 条（`src/render/Fluff.h:58`）。
- 模型 LOD：`MI_AIRTRAIN` 在任何距离都保留高模，不再在 300 m 外切换到无贴图的 `airtrain_vlo` 白色低模，机体的可见外形与碰撞体始终一致（-29，`Plane.cpp:783-799`）。

### 1.4 调度：五段航线、5× 速度

`flight.dat` 当前的静态数据：

- 336 个节点，总长 20,745.4 m；
- 起飞点位于 520.3 m，降落点位于 19,956.5 m，巡航段约 19,436.2 m。

`InitPlanes` 把地面节点（`z < 14`）钳到 14 m 并标记 `bOnGround`，再找降/起飞点，构造 5 段速度曲线（`src/vehicles/Plane.cpp:988`）：

| 段 | 类型 | 速度/加速度 |
|----|------|-------------|
| 0 | 滑行到起飞点前 500 m | 5.0 |
| 1 | 加速 500 m | 618.75 / 500 |
| 2 | 巡航 | 50.0 |
| 3 | 落地后减速 500 m | −618.75 / 500 |
| 4 | 滑行到航线终点 | 5.0 |

原版基础周期由常量 `0x80000 = 524,288 ms = 524.288 s` 控制。为了满足"脚本客机 5 倍速"且不让滑行/降落段拖住整个队列，速度倍率作用于整条环线而不是只放大巡航段（`Plane.cpp:923-929`）：

- `ROUTE_SPEED_MULT = 5.0f`；
- 周期 `cycle = uint32(0x80000 / 5) = 104,857 ms`（104.857 s）；
- 每架航班取偏移 `i * (cycle / 7)`，整数除法得到间隔 14,979 ms；
- 位置由 `t = TotalDurationOfFlightPath * tick / cycle` 求出；
- 每帧最终执行 `PlanePathSpeed[i] *= ROUTE_SPEED_MULT`（`Plane.cpp:1191`），保证视觉速度与位置推进一致。

### 1.5 补刷与出界

- 补刷（`src/vehicles/Plane.cpp:1261-1290`）：每帧扫描载具池，统计 7 个槽位中"仍是 `MI_AIRTRAIN`、`m_bRouteFlight`、未 `STATUS_WRECKED`、`m_nDestructionStage == 0`"的实体；缺失槽位先等 3 s（`ROUTE_RESPAWN_DELAY_MS = 3000`），模型加载完成后在**同一个时间槽**生成新机。因此击毁一架航班后，3 秒左右会有一架新机出现在该槽位的当前航段。
- 出界（-10 / -15）：移除了旧物理边界，开放网格外海面；网格外的扇区统一切到 `CWorld::ms_overflowSector`，避免飞机飞出 80×80 扇区网格后碰撞/渲染错乱或消失。航线本身也有若干节点在旧网格之外，这一改造是客机长航线可用的前提。

---

## §2 飞行模型（重机型分支）

实现集中在 `CVehicle::SeaplaneFlyingControl`（`src/vehicles/Vehicle.cpp:352`）。玩家驾驶或 `m_bFreeFlight` 的废弃客机走该函数（`Plane.cpp:340-348`，传入 `engineRpm = 0.22f`）。

### 2.1 气动参数

以 `heavy = (GetModelIndex() == MI_AIRTRAIN)` 区分客机与 Skimmer：

| 参数 | 客机（heavy） | 轻型（Skimmer） |
|------|--------------|-----------------|
| `liftSlope` | 5.6 | 5.2 |
| `liftMax` | 1.55 | 1.35 |
| 失速角 | 0.24 rad | 0.28 rad |
| `dragBase` | 0.002 | 0.13 |
| `inducedDrag` | 0.00075 | 0.06 |
| `maxThrust` | 0.80 g | 1.50 g |
| 俯仰率 | 50°/s | 75°/s |
| 滚转率 | 85°/s | 120°/s |
| 偏航率 | 18°/s | 45°/s |
| `controlSpeed` | 0.95 | 0.55 |
| 配平迎角 `trimAlpha` | 0.12（重机型未使用） | 0.05 |

客机的 `dragBase` 与 `inducedDrag` 分别约为 Skimmer 的 1/65 与 1/80。极速近似 `v = sqrt(thrust / drag)`，阻力系数大幅下降换来了数量级更高的理论极速（-12 交付记录中的实测上限约 1085 m/s）。这是"能飞得足够快"与"操控仍然沉"之间的折中。

力的计算：

- 升力系数按迎角分段：失速角内线性 `cl = liftSlope * alpha`，超出后按 `liftMax` 衰减到 35%；
- 升力 `lift = clamp(0.70 * cl * V², -3, 3)`，沿去流分量后的机体上方向施加；
- 阻力 `drag = clamp(0.70 * (dragBase + inducedDrag*cl² + slipDrag) * V², 0, 4)`；
- 客机侧滑阻力 `slipDrag = 1.0 * |beta|`，`beta` 为机体坐标系下的侧滑角；
- 推力沿机头方向，`thrust = GRAVITY * maxThrust * throttle * rpmFactor`。

姿态角速度先按 `qRatio = clamp(V² / controlSpeed², 0.06, 1.4)` 缩放，再通过 `tau = 0.32 / max(qRatio, 0.35)` 和 `accelLimit = 8*qRatio*seconds` 平滑，低速时舵面明显变钝。

### 2.2 油门锁存与反推

客机油门不是"按住才有"：

- 按 W：`m_fPlaneThrottle += 0.7/s`，上限 1.0；
- 按 S：`m_fPlaneThrottle -= 0.8/s`，下限 **−0.35**；
- 松手：保持当前值；无人驾驶时以 0.5/s 回落到 0；
- 负油门即反推：地面用于倒车/刹停，空中产生反向推力并快速减速；地面倒车时额外按倒车速度增加阻力，避免反推变成第二条起飞跑道。

### 2.3 全向机动与稳定性

- 客机取消了自动抬头、自动配平、失速低头与姿态包线（-12 / -17）；
- 操纵面在超过垂直姿态后仍然有效，因此可以完成整圈滚转和完整筋斗；
- 机头有风标效应：`targetRate.z -= beta * 2.2 * qRatio`，机尾把机头拉回气流方向；
- 上反角效应：`targetRate.y -= beta * 0.4 * qRatio`，侧滑时自动向反方向滚转，使压坡度能真正转弯而不是横着飘。

### 2.4 地面与水面

客机会同时探测地面与水面（`src/vehicles/Vehicle.cpp:461-483`），取更近的表面：

- 接地判定：地面净空 <0.6 m；水面净空 <0.5 m 记为 `ditched`；
- 起落架用油气支柱模型：静止净空 0.28 m，弹簧 10、阻尼 16，力上限 12 g；水面迫降改为浮力弹簧 30、阻尼 20、附加 +1，力上限 8 g；
- 地面滚阻：默认 0.02，松油门 0.10，刹车 0.65，水面迫降 0.90；
- 横滚方向速度用 5 的侧向阻尼（水面 9）吸收；
- 重型客机**没有 Vr 自动抬头**：跑道抬头完全由玩家拉杆完成；只有 Skimmer 保留按速度自动旋转的逻辑；
- `heavy && bIsInWater` 时函数直接返回，完整浸水状态不跑气动；触水迫降过程由上述 `ditched` 分支承担。

### 2.5 操控轴与相机

轴输入（`src/vehicles/Vehicle.cpp:391-399`）：

- 俯仰：`GetSteeringUpDown()`，也接受炮塔纵向轴；
- 滚转：`GetSteeringLeftRight()`，也接受炮塔横向轴；
- 偏航：`GetLookLeft()/GetLookRight()`（Q/E）；
- 油门：W/S（锁存 + 反推）。

常见键位为 W/S 油门、8/5 俯仰、4/6 滚转、Q/E 偏航；具体仍以当前控制器配置为准。

相机（`src/core/Cam.cpp:328-332`）：客机（且不在水中）被加入"禁止左右切视"的列表，Q/E 专用于方向舵，不会再把相机甩到侧视。

---

## §3 耐久、损坏与残骸

### 3.1 耐久与撞击伤害

- 初始耐久由 `CVehicle` 构造函数设为 **1000**（`src/vehicles/Vehicle.cpp:94`）。
- 撞击伤害在 `CPlane::ProcessImpactDamage`（`src/vehicles/Plane.cpp:202`）中计算：
  - `impact = |m_vecMoveSpeed − m_vecPrevImpactSpeed| * 50`；
  - `impact < 6` 视为轻微接触，忽略；
  - 陡峭度 `steep = |vz| / |v|`（上一帧速度，速度过小时取 1）；
  - 扣血 `(impact − 6) * (10 + 14 * steep)`；
  - 能量 `energy = clamp((impact − 6) / 45, 0, 1)`，写入 `m_fImpactEnergy`；
  - 同时按能量喷 `4 + 32*energy` 个碎片粒子，`impact > 18` 触发相机抖动；
  - 血量 ≤0 调用 `BlowUpCar`。
- 子弹、爆炸等通用伤害仍走 `CVehicle::InflictDamage`，最终同样以血量归零触发解体。

伤害量级参考：平地轻擦（impact≈10、steep≈0）约 40 点；垂直重砸（impact≈20、steep≈1）约 336 点；全速俯冲撞地（impact≈50）远超 1000，直接解体。

### 3.2 引擎损伤特效

`CPlane::ProcessEngineDamage`（`Plane.cpp:240`）：

- 血量 >700：无特效；
- 350–700：每 160 ms 从 4 台发动机位置喷黑烟；
- <350：每 90 ms 喷火 + 黑烟，表示发动机起火。

### 3.3 爆炸解体：`BlowUpCar`

`CPlane::BlowUpCar`（`Plane.cpp:157`）是唯一的解体入口：

1. 已处于解体状态则直接返回；
2. `m_nDestructionStage = 1`，清空血量、油门、炸弹计时，标记焦黑；
3. 状态强制 `STATUS_WRECKED`，记录 `m_nTimeOfDeath`，关闭 `m_bFreeFlight`；
4. 给残骸一个随机翻滚角速度（±0.03 / ±0.02 / ±0.04）；
5. 如果已经在离地 <6 m，直接记 `m_bWreckHitGround`，避免下一帧重复触发地面爆炸；
6. **不杀死机组**：乘员随残骸一起下坠，直到落地；
7. 依次触发：
   - `CExplosion::AddExplosion(EXPLOSION_HELI)`；
   - `SpawnFuelExplosionCloud(pos, 2.0f)`（约三个机身长的燃油火球）；
   - `SpawnBreakupDebris(..., 36)`；
   - `CFragmentDebris::Shatter(this, pos, m_fImpactEnergy)`；
   - `TheCamera.CamShake(0.7f, ...)`。

### 3.4 残骸物理：`ProcessWreck`

`Plane.cpp:256`：

- 使用 `CPhysical::ProcessControl()`，气动与油门完全失效；
- 前 300 帧每 2 帧喷 1 个碎片粒子、每 4 帧喷发动机火/烟；
- 第 15–200 帧每 28 帧沿机身从前向后依次引爆一个燃油点（`SpawnFuelExplosionCloud(0.45f)` + `EXPLOSION_ROCKET`）；
- 首次触地时再补一次：`SpawnFuelExplosionCloud(0.8f)`、24 个碎片、`EXPLOSION_HELI`；
- 残骸始终保持 `STATUS_WRECKED`，即使玩家下车也不会变回普通废弃车，方便 `CCarCtrl` 统一清理。

### 3.5 灯光、音频与渲染收尾

- `PreRender` 在 `m_nDestructionStage != 0` 时直接返回（`Plane.cpp:825`），不再注册机翼灯/尾灯，避免灯光悬空；
- `Render` 只在未解体时绘制机身（`Plane.cpp:915`），解体后由碎片系统绘制；
- `cAudioManager::ProcessPlane` 对已解体或 `STATUS_WRECKED` 的客机直接返回（`src/audio/AudioLogic.cpp:3866`），残骸不会继续轰鸣；
- `CCarCtrl` 在死亡 60 s 后、屏幕外且距玩家 >7.5 m 时删除残骸（`src/control/CarCtrl.cpp:1010-1019`）；
- 客机的 `ProcessControl` 在状态判断**之前**先处理解体和 `ProcessDelayedExplosion`（`Plane.cpp:317-334`）。这个顺序修复了 -09 的严重 bug：报废客机曾落进脚本分支，被每帧瞬移回 `flight.dat`，把相机一起带出地图。

### 3.6 下车规则

- 完好客机：必须基本停稳（速度 <0.02 游戏单位，约 1 m/s），且不能像汽车一样跳车（`src/core/PlayerInfo.cpp:322-336`）；
- 已解体客机：`CVehicle::CanPedExitCar` 对 `IsPlane() && STATUS_WRECKED` 立即返回 true（`src/vehicles/Vehicle.cpp:2318`），`PlayerInfo` 与 `PedAI` 也对该状态放行（`PedAI.cpp:1854-1858`）。这修复了 -18 之前"爆机后玩家被卡在不可见残骸里"的问题。

---

## §4 Voronoi 解体系统

实现：`src/vehicles/PlaneFracture.h`、`src/vehicles/PlaneFracture.cpp`。客机与 Hunter 共用同一套系统。

### 4.1 预算与上限

| 常量 | 值 | 含义 |
|------|----|------|
| `MAX_FRAGMENTS` | 384 | 同时存在的碎片上限 |
| `MAX_SOURCE_TRIS` | 60,000 | 可采样的源三角形上限 |
| `MAX_ATOMICS` | 16 | 参与解体的渲染原子数 |
| `MAX_HULL_TEX` | 8 | 碎片可携带的涂装纹理数 |
| `SCRATCH_VERTS` | 3,072 | Im3D 单批顶点数 |
| `FRAGMENT_LIFE` | 15,000 ms | 碎片寿命 |
| `FRAGMENT_FADE` | 1,600 ms | 末尾淡出时长 |
| `VOXEL_BUDGET_MAX` | 40 | 撞击点体素块上限 |
| `MAX_CUT_QUADS` | 12,000 | 整次解体的切面四边形预算 |
| `CUT_QUADS_PER_PIECE` | 160 | 单碎片切面预算 |
| `FRAGMENT_FX_MAX` | 24 | 同时燃烧/冒烟的碎片数 |

### 4.2 切分管线

1. **采集**：只收集可见原子（隐藏的 dummy 轮等跳过），把三角形转到世界空间，保留原始 UV、顶点法线着色、面积与材质槽。
2. **撞击点体素化**：爆炸点 4 m 内的机身切成 0.6 m 立方块（最多 40 块），形成"被炸碎的核心"。
3. **加权 Voronoi 站点**：
   - 站点按蒙皮累计面积抽样，使大翼面/长机身获得成比例的碎片；
   - 站点沿机身长轴做 1.45 倍拉伸距离度量，让切割更像"横向断机身"而不是"纵向撕翼"；
   - 站点权重 0.75–1.30，随后做 2 次 Lloyd 松弛，把站点拉回自己实际占有的蒙皮，减少细长条；
   - 每个源三角形归属最近的加权站点，得到连续块状碎片。
4. **切面封边**：提取每个碎片与邻块共享的蒙皮边界，焊接 5 cm 边，再沿蒙皮法线挤出 5–15 cm，形成有厚度的混凝土断面；切面不带涂装，使用灰色混凝土材质。
5. **涂装**：蒙皮三角形保留客机自身的涂装纹理（最多 8 张）和预烘焙光照，因此碎片看起来是"这架客机的皮"，而不是统一黑块。早期版本的程序化烧黑纹理已在 -16 移除。

### 4.3 碎片数量

`PlannedCellCount(energy)`（`PlaneFracture.cpp:158`）：

```
clamp(160 + 120 * energy, 120, 320)
```

按撞击能量 0–1 得到 160–280 片，再叠加体素块。安静的地面擦碰也远不止几十片，全速俯冲撞建筑则接近整机溶解。Hunter 解体显式请求 100 片（`HUNTER_FRAGMENT_COUNT`，`Shatter(..., 100)`）。

### 4.4 渲染、物理与生命周期

- 碎片是普通三角形列表，用 Im3D 直接绘制；不分配 `CEntity`、`RpAtomic`、`RwGeometry`，因此整机解体不占实体池；
- 双面绘制、视锥裁剪，单碎片带包围半径；
- 每片有独立位置、速度、世界基向量、翻滚角速度与地面高度；
- 约 1/5 碎片燃烧、1/5 拖黑烟（逐片随机），特效每 140/240 ms 生成一次，最多 24 片同时带特效；
- 落地检测每 100 ms 一次，碎片会在地面反弹/停住；
- 15 s 后开始 1.6 s 淡出并回收；
- 系统在 `Clear()` 时释放涂装纹理引用与三角形池；退出游戏或重开时不会悬挂。

---

## §5 客机仪表 UI

实现：`src/vehicles/AirlinerHud.cpp`，主循环在 `src/core/main.cpp:1456` 调用 `CAirlinerHud::Draw()`（在 `CHunterHud::Draw()` 之前）。

显示条件（`AirlinerHud.cpp:136-142`）：

- 玩家当前载具是 `MI_AIRTRAIN`；
- 状态不是 `STATUS_WRECKED`；
- 前端 `m_PrefsShowHud` 开启。

面板布局：

- 右下角，距右/下各 24 px，尺寸 150×168；
- 标题 `AIRLINER`；
- 油门读数：正油门 `THR n%`，负油门 `REV n%`；
- 油门条：范围 −35%…100%，零点有刻度，正推蓝色、反推橙色；
- 高度：`ALT n m`，直接取机体 Z；
- 姿态仪：人工地平线（裁剪旋转条）、俯仰梯、坡度刻度，全部用 Im2D 矩形拼出，不依赖贴图。

注意：只有 `MI_AIRTRAIN` 会显示该面板，Skimmer、Dodo、Hunter 不显示。

---

## §6 世界、武器与相机配套

### 6.1 武器射程

为了让玩家能在客机航线高度（数百米到数千米）上真正打到飞机，17 种枪械/霰弹/狙击类的 `m_fRange` 被统一设为 **10,000 m**（`src/weapons/WeaponInfo.cpp:141-151`）。玩家与 AI 的射击判定共用这张表。

### 6.2 可见距离

- 远裁剪面最低 8,000 m（`src/render/Timecycle.cpp:497`）；
- 雾起点最低 7,500 m（`Timecycle.cpp:498`）；
- `NUMVISIBLEENTITIES` 提升到 8,000（`src/core/config.h:126`）；
- 水面绘制距离与大建筑 LOD 下限同步放宽（-21 交付记录）；
- 航线客机在任何距离都保留高模，不再切换无贴图的 `airtrain_vlo` 白色低模（-29）；
- 网格外实体走溢出扇区，保证飞出地图边界后仍能渲染和参与碰撞。

### 6.3 爆炸对客机的距离判定

客机机体很长，爆点明明命中了机翼/机尾，按"爆炸中心到载具原点"计算却可能落在半径之外。`CWorld::TriggerExplosionSectorList` 对飞机改为按壳体距离判定（`src/core/World.cpp:2211`）：

```
fBlastDistance = max(|entityPos - blastPos| - BoundRadius * 0.85, 0)
```

其他载具仍使用中心距。爆炸扫描同时覆盖主列表与 `VEHICLES_OVERLAP` 列表（`World.cpp:2182-2191`）。

### 6.4 火箭碰撞

`CPlane::TestRocketCollision` 的 25 m 近炸判定现在只对脚本 Dodo（`MI_DEADDODO`）生效（`Plane.cpp:1313-1333`）。航线客机是真实碰撞实体，火箭通过正常的视线/碰撞路径命中，不再依赖特殊近炸。

### 6.5 相机

客机飞行时 Q/E 用于偏航，相机不再响应"左右看"（`src/core/Cam.cpp:328-342`）；在 Skimmer 落水等情况下该限制解除。

### 6.7 机翼碰撞（2026-11-02 新增）

**问题**：`airtrain` 出厂碰撞模型是 23 个球串成的机身链，**每一个球的 x 都在 ±3.9 以内**，而机翼翼展到 x = ±16.59。也就是说整架飞机三分之二的宽度没有任何碰撞——机翼会直接穿过建筑、灯柱和其他飞机。

**为什么只能用球**：碰撞走 `CPhysical::ProcessEntityCollision` → `CCollision::ProcessColModels`，而 PC 上该函数（`Collision.cpp:1963` 起的非 VU 分支）**只遍历 model A 的 `numSpheres`**：

```cpp
for(i = 0; i < modelA.numSpheres; i++){ ... }   // A 的 boxes 从不参与
```

`numBoxes` 只在遍历 **B** 时出现（`aBoxIndicesB`）。所以给移动的载具加 `CColBox` 完全无效——这也是出厂模型 0 个盒子、23 个球的原因。机翼必须用球构成。

**几何**：从 `airtrain.dff`（`chassis_hi`，894 顶点）实测，机翼是后掠锥形薄面：

| 量 | 值 |
|----|-----|
| 翼尖 x | ±16.59（与翼尖航行灯 frame 的 x = ±16 吻合） |
| 翼展 | 33.2 m |
| 厚度 | 0.84 m（z −1.35 … −0.51） |
| 弦长 | 6.2 m（翼根）→ 3.2 m（翼尖） |
| 前缘 | `y = 3.143 − 0.7465*(x − 7.410)` |
| 后缘 | `y = −2.308 − 0.4721*(x − 7.029)` |

> 解析时发现一个孤立顶点 `(25.726, 0, 0)`，那是挂点不是机翼；碰撞按 ±16.6 布置，不受它影响。

**布置**：7 个展向站位（间距 1.8 m = 2r，保证站位之间不漏），每站沿弦向排 3–5 个球、步长同为 1.8 m，半径 0.90 m。共 **58 个球**，总数 23 → 81（`MAXNUMSPHERES` 是 128，安全）。

实测（`_analysis/verify_wing_col.py`，直接跑 `AddWingCollision` 的同一套算术去比对真实顶点）：

| 指标 | 结果 |
|------|------|
| 机翼顶点落在球内 | 28/36 = 77.8% |
| **最远的未覆盖点离球面** | **0.08 m**（机翼厚 0.84 m，即穿透不到 10%） |
| 碰撞体厚度 | 2.03 m（比机翼厚约 0.6 m/面，换来高速下不隧穿） |
| 距中线可达范围 | 3.90 m → **17.20 m** |

**包围盒必须一起改**：出厂 `boundingBox` 只有 x = ±15.908，比翼尖还窄。`ProcessColModels` 第一步就用 `TestSphereBox` 把候选图元筛掉，不改包围盒的话新加的球会在被测试前就被丢弃。所以加载时把 x 扩到 ±17.20。包围**球** r = 25.86 本来就罩得住，未改动；y/z 也不动，以免影响起落架高度（`Vehicle.cpp:272`）和机身长度（`Vehicle.cpp:261`）。

**注入位置**：`CFileLoader::LoadCollisionModel` 末尾按模型名调用（`FileLoader.cpp:376`）。三条加载路径都经过它，且每次都是从头重建 `spheres`，所以重复加载不会把机翼球叠加两次。旧数组**不** `RwFree`——它由 `LoadCollisionModel` 分配、之后归 `CColModel::RemoveCollisionVolumes` 所有，这里释放会导致卸载 slot 时 double free。

**配套修复（必须）**：`MAX_COLLISION_POINTS` 只有 32（`FIX_BUGS` 下 64），而 PC 分支的 `CCollision::ProcessColModels`（`Collision.cpp:2039`）对 `numCollisions++` **没有上限检查**——原版靠"没有模型会有这么多球"这个隐含假设，VU/PS2 分支反而有 `if(numCollisions == MAX_COLLISION_POINTS) break`。81 个球会直接写爆调用方的 `CColPoint aColPoints[MAX_COLLISION_POINTS]`。现在在循环开头加了 `if(numCollisions >= MAX_COLLISION_POINTS) break;`，与 VU 分支对齐。这不是客机专属逻辑，是补齐引擎原有的边界防护。

**预期副作用**：地面时轮子触地 → 机翼下沿离地约 2.5 m，正常姿态够高；但**大侧倾时翼尖会刮地**，这是真实行为（此前机翼直接穿地）。若实测觉得碍事，可只在 `m_nDestructionStage == 0` 的完整机上启用，或按站位收窄 z。

**配套边界复核**：81 个球对 `static int aSphereIndicesA[MAXNUMSPHERES=128]`、`static CColSphere aSpheresA[128]`（`Collision.cpp:1964–1971`）都在容量内，`assert(modelA.numSpheres <= MAXNUMSPHERES)` 成立；`numCollisions` 只在 `hasCollided` 时自增，把上限检查放在 A 球循环顶部即可保证写入下标 ≤ `MAX_COLLISION_POINTS−1`。无需再改数组尺寸。

**验证方法（实机冒烟）**：`Plane.cpp:158` 在加载时打印

```
[airliner] wing collision added: 81 spheres (was 23), box x -17.20..17.20
```

但**控制台默认不开**——`src/skel/win/win.cpp:2175` 只有启动参数带 `-console` 且非 MASTER 构建才 `AllocConsole()` + `freopen("CONOUT$", "w", stdout)`；`CONOUT$` 会绕过 `> log.txt` 之类的管道重定向。所以直接双击 exe 看不到这行，必须用 `build/smoke_wing_col.cmd` 启动（纯 ASCII + CRLF，内部带 `-console`、`start /WAIT`）。在控制台确认上面那行后，低空侧倾掠过建筑，检查翼尖停在墙面而不是穿过去；同时留意大侧倾刮地、起落架高度和航线机抖动是否异常。

### 6.8 无人机打击模式（2026-11-09 新增）

`CPlane` 新增运行期标记 `m_bDroneStrike` / `m_bDroneImpact`，供新武器“无人机”使用：`CDrone` 生成一架 `MI_AIRTRAIN` 客机，在 5000 m 高、以标记点为圆心的随机方位（水平约 2.2–4.3 km），速度 2400→3600 km/h（原 800→1200 的 3 倍），末端俯角 60–90° 随机，**总飞行时间固定 10 秒**，撞向相机标记点。

- `CPlane::ProcessControl` 在 `CReplay` 检查后先处理 `m_bDroneImpact`：执行 `CPlane::BlowUpCar` 与额外爆炸，再对 `m_bDroneStrike` 直接返回；撞击/解体发生在 `CWorld::Process` 内部，而不是武器更新阶段；
- `CDrone::Update` 每帧写矩阵（先 `SetTranslate`、再写基向量，最后 `GetMatrix().UpdateRW()` + `UpdateRwFrame()` + `RemoveAndAdd()`），并设置 `bIsInSafePosition`、`m_vecMoveSpeed`；巡航段机头水平，俯冲段机头沿 3D 速度方向（fwd.z = -sinθ，θ∈[60°,90°] 随机）；
- **v2.7 姿态修复**：`CMatrix::SetTranslate()` 会重置 right/forward/up 为单位阵（`Matrix.cpp:157`），因此必须先平移、再写基向量；旧顺序导致 flight 日志 fwd.z=-1 但渲染始终水平。修正后 `reVC-drone.log` 的 `rwup` 回读俯冲段为 `(0.02,0.04,-1.00)`，跟拍截图见 `build/drone_evidence/dive_attitude_fixed.png`；
- 撞击后清除 `m_bDroneStrike`，走正常 `CPlane::BlowUpCar` 爆炸/解体流程，并追加 ped/玩家 100 m、载具 40 m 的 5000 伤害 + 15 s 燃烧/黑烟场；`CFragmentDebris::EmbedAtTarget` 把 50% 碎片吸附到目标表面（保留原涂装，12 块喷火），另 50% 受控抛撒并落地反弹；
- 航线客机（`m_bRouteFlight`）不受影响；无人机客机同样 `bIsLocked`、`bUsesCollision`，可被玩家击落，击落后不再追加 100 m 爆炸。
- **v2.0 远景支持**：无人机标记射线扩到 8000 m；碰撞模型未加载的远建筑改用渲染模型射线（大建筑列表 + 扇区建筑，球筛 + 三角形求交；无三角形命中则放弃标记，不再用球面点）。模型射线标记的打击跳过碰撞/地面/45 m 半径，只在标记点引爆，避免空气墙。爆炸/火焰/烟雾粒子创建距离从 85–200 m 扩到 8500 m，并按相机距离放大火球/烟/焰；v3.1 已取消瞄准镜绿色激光。详见 `docs/07-gameplay/wanted-and-apache.md` §8.5 与风险 43–46。

完整实现与调试入口见 `docs/07-gameplay/wanted-and-apache.md` §8.5。

---

## §7 版本演进

| 版本 | 类型 | 客机相关变化 |
|------|------|-------------|
| -09 | 崩溃修复 | 报废玩家客机误入脚本分支、被瞬移到航线并带走相机；改为在状态判断前处理解体 |
| -10 | 世界改造 | 移除物理边界、开放网格外海面（客机长航线飞出旧网格的前提） |
| -12 | 飞行模型+解体 | 客机阻力降至约 1/100；去掉自动配平/失速保护；碎片寿命固定 15 s |
| -13 | 崩溃修复 | 修复 `FRAGMENT_LIFE_VARIANCE = 0` 导致的取模除零（每次解体必崩） |
| -14 | 解体改造 | 网格切割改为 Chaos 风格加权 Voronoi；5 cm 焊接边 + 5–15 cm 挤出断面；保留撞击点体素核心 |
| -15 | 世界支持 | 网格外实体统一走溢出扇区，飞机飞出地图不再消失/崩溃 |
| -16 | 解体视觉 | 移除程序化烧黑纹理，碎片改用客机涂装；切面与体素保持混凝土灰 |
| -17 | 飞行+UI | 全向机动、反推油门、Q/E 相机门控、右下角仪表盘 |
| -18 | 爆机体验 | 爆机后可任意速度下机；碎片结束后清除悬空灯光/声音；碎片使用涂装 |
| -21 | 世界+实体 | 航线客机实体化（碰撞/可击毁）；枪械 10 km；全图 8 km 可见 |
| -22 | 航线扩展 | 航班扩到 15 架并加入 3 s 同槽补刷 |
| -24 | 航线速度 | 整条航线 10×（52.4 s 一圈，15 班间隔 3.5 s；后被 -30 取代） |
| -26 | 相邻改动 | 客机逻辑未改；共享的 `Vehicle.cpp` 只新增 Hunter 鼠标俯仰反转与载具无敌开关 |
| -28 | 性能治理 | 碎片性能 governor、稳定碎片停止物理、航线扇区缓存、远离相机时停发引擎烟/残骸特效、车门动画恢复 |
| -29 | 画面一致性 | 航线客机全距离保留高模，不再切换无贴图白色 LOD；碰撞与可见外形一致 |
| -30 | 航线调参 | 航班 15→7 架，整条环线速度 10×→5×（104.857 s 一圈，间隔 14.979 s） |

更早的 -06 至 -08 阶段完成了"客机生成崩溃改用 CPlane 承载"与破碎状态机的雏形；-11/-19/-20 主要是验证与 Hunter 解体（共用破碎系统）。

---

## §8 验证与交付状态

- 最近一次客机全量回归：`-30` 构建，验证脚本 **405 项全部通过**（217 项静态源码检查 + 188 项运行时检查），0 失败。
- 构建：Debug / win-amd64-librw_d3d9-oal，0 错误。
- 冒烟：从仓库根目录启动，进入前端后运行 12 s，`WM_CLOSE` 关闭，退出码 0；`reVC-crash.txt` 未新增。
- 交付纪律：
  - 原版 `reVC.exe` 保持未改动（哈希 `f65caf267b9bd8e865464ed447a8868f7910aa8c337514321caa88af4deea58d`）；
  - 测试程序始终单独交付为 `reVC-HunterTest.exe` + `.pdb`，并带 `delivery.json`；
  - -30 测试 exe 哈希：`f9ad110f684ee044670fd137c78d08bc584be3cb0440d7df90209f0cd5f1c26f`，pdb 哈希：`808f4d18b3e1fe9fd3e081f25186934497452cc01098b3aeb7028b5bdb19641d`。
- 本文档描述的是 -30 源码基线；该构建已包含 -28/-29 的性能与 LOD 改动，但未包含 -29 之后其他会话可能继续做的修改。

---

## §9 已知限制与操作提示

1. **航线机不可抢**：7 架脚本航班 `bIsLocked = true`，玩家只能击毁它们；要亲自驾驶请用 Debug 菜单生成。
2. **补刷会"刷新"目标**：击毁一架后约 3 s，同槽位会生成新机，空域不会永久清空；连续击毁可观察补刷节奏。
3. **碎片有硬上限**：384 片是全局池；同时击毁多架客机时，后触发的解体可能因池满而少生成碎片。
4. **残骸不是永久物体**：约 60 s 后且不在屏幕内会被 `CCarCtrl` 删除；碎片 15 s 后消失，碰撞壳可能比视觉碎片多存在一段时间。
5. **水面不是跑道**：客机在水面走迫降分支（发动机推力归零、阻力 0.90、浮力弹簧 30/20），不能像 Skimmer 一样在水面起降。
6. **反推是地面功能**：−35% 反推可用于倒车和减速，但空中长时间反推会迅速掉速，甚至失速。
7. **无自动驾驶**：没有自动配平、自动抬头、姿态包线或失速改出，松杆只保持当前姿态，低速大迎角会掉下来。
8. **HUD 仅限客机**：只对 `MI_AIRTRAIN` 显示，且尊重前端"显示 HUD"首选项；爆机后自动隐藏。
9. **性能**：7 架实体航线机 + 碰撞 + 最多 384 片碎片仍明显高于原版开销；-28 的碎片 governor 会在持续低帧率时主动削减远处碎片。
10. **航班密度**：5× 速度下，同一航点大约每 15 s 会有一架航班经过；被击毁后该槽位约 3 s 补刷。

---

## §10 代码索引

| 功能 | 文件:行 |
|------|---------|
| 客机构造/模型/初始化 | `src/vehicles/Plane.cpp:68`、`:113` |
| **机翼碰撞球** | `CPlane::AddWingCollision` `src/vehicles/Plane.cpp:98` |
| 机翼碰撞注入点 | `src/core/FileLoader.cpp:376`（`LoadCollisionModel` 末尾） |
| 机翼几何实测 | `_analysis/dff_dump.py`、覆盖校验 `_analysis/verify_wing_col.py` |
| 爆炸解体 | `src/vehicles/Plane.cpp:157` |
| 撞击伤害 | `src/vehicles/Plane.cpp:202` |
| 引擎损伤特效 | `src/vehicles/Plane.cpp:240` |
| 残骸物理 | `src/vehicles/Plane.cpp:256` |
| 主控制/自由飞行/脚本分支 | `src/vehicles/Plane.cpp:307` |
| 航线机高模 LOD 门控 | `src/vehicles/Plane.cpp:783-799` |
| 残骸灯光门控 / 渲染门控 | `src/vehicles/Plane.cpp:825`、`:915` |
| 航线初始化与五段调度 | `src/vehicles/Plane.cpp:988` |
| 航线更新/补刷 | `src/vehicles/Plane.cpp:1151`、`:1261-1290` |
| 航线扇区缓存 | `src/vehicles/Plane.cpp:944-966` |
| 火箭碰撞（仅 Dodo） | `src/vehicles/Plane.cpp:1313` |
| 航班数量与状态字段 | `src/vehicles/Plane.h:7`、`:58-68` |
| 客机气动/油门/地面水面 | `src/vehicles/Vehicle.cpp:352` |
| 破碎特效原语 | `src/vehicles/Vehicle.cpp:634`、`:686`、`:723` |
| 残骸下车放行 | `src/vehicles/Vehicle.cpp:2313` |
| Voronoi 预算与性能常量 | `src/vehicles/PlaneFracture.cpp:22-70` |
| 碎片数量公式 | `src/vehicles/PlaneFracture.cpp:158` |
| 碎片性能 governor | `src/vehicles/PlaneFracture.cpp:1083-1212` |
| 解体入口 `Shatter` | `src/vehicles/PlaneFracture.cpp:586` |
| 仪表盘 | `src/vehicles/AirlinerHud.cpp:136` |
| HUD 调用点 | `src/core/main.cpp:1456` |
| 调试生成客机 | `src/core/re3.cpp:910` |
| 调试菜单入口 | `src/core/re3.cpp:1054` |
| 下车判定 | `src/core/PlayerInfo.cpp:322-336` |
| 残骸下车 AI 放行 | `src/peds/PedAI.cpp:1854` |
| 残骸音频门控 | `src/audio/AudioLogic.cpp:3866` |
| 残骸清理 | `src/control/CarCtrl.cpp:1010-1019` |
| 爆炸按壳体距离 | `src/core/World.cpp:2211` |
| 客机相机门控 | `src/core/Cam.cpp:328-332` |
| 武器射程 | `src/weapons/WeaponInfo.cpp:141-151` |
| 远裁剪/雾距 | `src/render/Timecycle.cpp:497-498` |
| 可见实体上限 | `src/core/config.h:126` |
| 尾迹数组 | `src/render/Fluff.h:58` |
| 客机 handling | `data/handling.cfg:122` |
| 航线数据 | `data/paths/flight.dat` |

---

## §11 修订记录

| 版本 | 日期 | 内容 |
|------|------|------|
| v1.0 | 2026-11-01 | 首次整理；以 -26 源码为基线，覆盖实体/航线、飞行模型、损坏与残骸、Voronoi 解体、仪表 UI、世界配套、版本演进、验证状态与代码索引 |
| v1.1 | 2026-11-01 | 航线航班 15→7 架、环线速度 10×→5×（104.857 s 一圈、间隔 14.979 s）；基线更新到 -30；补充 -28 性能治理与 -29 全距离高模；刷新验证结果与代码行号 |
| v1.2 | 2026-11-02 | 新增机翼碰撞：实测 `airtrain.dff` 机翼几何，按 7 站位 × 弦向球链补 58 个球（23→81），包围盒 x 扩到 ±17.20；说明 PC 上只有 A 的球参与碰撞、故不能用盒；附离线覆盖校验（最远间隙 0.08 m）。MSBuild 真编译 0 错误 0 警告 |
| v1.3 | 2026-11-09 | 新增 §6.8 无人机打击模式：`m_bDroneStrike` 分支、500 km/h 开口向下抛物线撞击、客机爆炸流程 + 100 m/5000 额外爆炸；指向 `docs/07-gameplay/wanted-and-apache.md` §8.5 |
| v1.4 | 2026-11-09 | 无人机参数更新：3 km 生成、800→1200 km/h、水平贝塞尔压坡度；撞击由 `m_bDroneImpact` 在 `ProcessControl` 内执行；爆炸拆成 ped/玩家 100 m、载具 40 m 伤害、200 m 视觉、40 m 真实火焰 + 15 s 燃烧场 |
| v1.5 | 2026-11-10 | 无人机改为 5000 m 平飞 + 距目标水平 200 m 俯冲（末端约 87.7°）；中文倒计时 HUD；90% 碎片吸附目标表面并燃烧、10% 低速弹飞 |
| v1.6 | 2026-11-10 | 修复无人机俯冲姿态不渲染：`CMatrix::SetTranslate()` 先重置基向量，改为先平移后写姿态；碎片改为 50% 吸附（原涂装、12 块喷火）+ 50% 落地反弹，删除橙色烧灼染色 |
| v1.7 | 2026-11-10 | 无人机改为 10 秒定时打击：速度 ×3（2400→3600 km/h）、俯角 60–90° 随机，生成点改为以标记点为圆心并按航程反算（2.2–4.3 km）；日志实测三发 eta=10.0、末端 999.6–999.7 m/s |
| v1.8 | 2026-11-10 | 远景支持：标记射线 8000 m + 无碰撞建筑的渲染模型射线兜底；爆炸/火焰/烟雾粒子创建距离扩到 8500 m，8 km 视距特效可见 |
| v1.9 | 2026-11-10 | 远景修正：模型射线只接受三角形命中（去掉球面空气墙）；模型标记的打击跳过碰撞、只在标记点引爆；远景火球/烟/焰按距离放大；无人机右键瞄准镜新增屏幕顶部→世界空间绿色激光 |
| v2.0 | 2026-11-10 | 取消瞄准镜绿色激光绘制（`DrawScopeLaser` 与 HUD 调用移除）；远景标记/特效修正保留 |
