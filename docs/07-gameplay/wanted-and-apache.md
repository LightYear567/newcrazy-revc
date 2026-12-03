# reVC 通缉增强与 AI 阿帕奇修改总结

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 交付：`reVC-HunterTest.exe` / `reVC-DroneTest.exe`（2026-11-10 02:51，Debug win-amd64-librw_d3d9-oal x64，MD5 `a06e9f966dc65e0022f082866e747905`）
> 文档版本：v3.1（2026-11-10）
> 验证状态：编译 0 错误；本轮按要求**未跑自动测试**。v3.1 取消瞄准镜绿色激光绘制；保留：标记射线 **8000 m**、碰撞失效时对建筑模型做**三角形射线求交**、模型射线标记的打击**跳过碰撞/地面/45 m 半径**（消除空气墙）、远景爆炸/火焰/烟雾粒子创建距离 **8500 m** 并按相机距离放大

---

## §0 TLDR

| # | 模块 | 一句话结论 |
|---|------|-----------|
| 1 | 魔改清理 | 删除 Heli.cpp 中未记录的每帧全 ped 池扫描、禁用射击、强制把附近犀牛血量重置为 100 的代码；警用直升机射击恢复原版逻辑 |
| 2 | 警用直升机 | 通缉 3 星及以上同时存在 **5 架** 警用直升机（原版 2 架），各自保持不同悬停高度与探照灯相位 |
| 3 | AI 阿帕奇 | 6 星（内部等级 ≥6，最高 20）出动 1 架 `MI_HUNTER` AI 阿帕奇，300 m 内以机炮 + 导弹 + 投掷物攻击玩家，击落后 30 s 补刷 |
| 4 | 机炮 | 连射 **20 s** → 冷却 **10 s**，射击频率 8 发/s，从 Hunter 炮位 `vecHunterGunPos` 沿机头方向发射，单发伤害 10；弹着点附带 minigun 火花/烟与红雾特效 |
| 5 | 导弹 | 总弹量 **24 枚**（每次扣 1，实际从 Hunter 两侧发射管成对射出 2 发），**每 0.5 s 一轮**；**打空后 10 s 补满**；单枚寿命 6 s，不占用 120 s 默认引信 |
| 6 | 机动 | 周期性攻击航线：俯冲 → 拉升急停 → 悬停 → 180° 转向；接敌距离每次在 **10–300 m** 随机 |
| 7 | 投弹 | 每 **10 s** 从机腹随机投下 **2 枚** 手雷/燃烧瓶/催泪弹，走载具投掷物路径 |
| 8 | 坦克 | 同屏出警犀牛上限 **10 辆**（原版 1 辆量级）；恢复防弹与 5000 HP，取消防爆，爆炸按伤害扣耐久 |
| 9 | 帧预算 | 地面采样/LOS 4 Hz、避障探测每 8 帧 1 次、导弹每 0.5 s 一轮、投弹每 10 s 2 枚；阿帕奇不投射探照灯阴影 |
| 10 | 军警武器 | 警察/特警/军人/FBI/迈阿密风云不再固定加特林，生成时按警种从武器池随机抽取 |
| 11 | 玩家受击 | 玩家中弹/爆炸只扣血甲，不再打断开火动画、不再倒地；NPC 受击反应不变 |
| 12 | AI 坦克炮 | AI 犀牛每 **5 s** 向玩家直射一发炮弹，弹速 **200 m/s**（4.0 单位/帧），250 m 内且通视才开火 |
| 13 | HUD/雷达恢复 | 警星图标恢复原版 “>” 与 6 星单行布局；小地图恢复原版圆形遮罩、坐标映射与 120/350 m 缩放，移除方形遮罩、透明化和 M 键缩放 |
| 14 | 炮击（调试） | **不再自动开火**：只有调试菜单 `Artillery → Fire barrage now` 才启动一轮 **20 s** 轰炸；**无限**火箭模型炮弹从 **1000 m** 高空落向玩家周围 **100 m** 圆域，**50 m/s** 垂直缓降，落地 **10 m** 爆炸并冒黑烟；每轮开始时标记圆心，轮内不再变化 |
| 15 | 军警散布 | 特警 / 军队的武器散布 +50%（按原版精度 68/84 换算为 52/76），其他警种仍为 100 |
| 16 | 蓝圈炸弹 | 新武器 `WEAPONTYPE_BLUEBOMB`（HUD 文本 `BLUE BOMB`、手雷模型）：引信到期后展开蓝色半透明球，**50 m/s** 扩至 **300 m** 后立即以 **50 m/s** 收缩直至销毁，球内所有 ped 每秒受到 **100 点**伤害；球体数量**不设上限** |
| 17 | BLUE 残留清理 | 删除 `CGrenadeBlueZone` / `ms_BlueZone` / `blueRadius` / `UpdateBlueGrenade` / `RenderBlueCubeAbovePlayer` 等旧残留，蓝圈功能统一重写到 `CBlueBomb` |
| 18 | 蓝圈修复 | 修复「拿蓝圈炸弹一开火就闪退」（手雷模型/动画块未加载导致动画关联越界）与「球内投掷有动画但不脱手」（投掷武器漏删手持模型）；同屏球体上限由 4 改为无限 |
| 19 | 相机白闪 | `TakePhotograph` 不再置 `CSpecialFX::bSnapShotActive` / `SnapShotFrames`；拍照统计与 ped 拍照标记保留 |
| 20 | 无人机武器 | 新武器 `WEAPONTYPE_DRONE`（HUD 文本 `DRONE`、camera 图标）：屏幕中心射线与建筑求交记录标记点，客机在 **5000 m** 高、以标记点为圆心随机方位生成，**10 秒**准时命中；速度 **×3（2400 → 3600 km/h）**，末端俯角 **60–90° 随机**；走客机爆炸流程 + **100 m ped/40 m 载具 5000** 伤害 + **15 s** 爆炸/燃烧/黑烟场 |
| 21 | 城市卡死修复 | 200 m 内 99 辆交通车同帧吃 5000 伤害会连环爆炸卡死；改为 **ped/玩家 100 m、载具 40 m**、200 m 只做烟雾视觉、真实火焰/二次爆炸限制 **40 m**，车辆伤害 **8 辆立即 + 每 250 ms 2 辆** 分批结算，远处交通不再被点燃/引爆 |
| 22 | 无人机 HUD | 屏幕正下方用 GDI 运行时纹理绘制中文“无人机来袭倒计时：x秒”，白色字+黑描边，每秒重绘；无打击时隐藏 |
| 23 | 碎片落点 | 50% 碎片吸附目标表面（法线切平面 6 m 散布）、清零速度、保留原涂装（不再染红），其中 12 块持续喷火；50% 受控抛撒并落地反弹（水平 3–11 m/s、向上 3–12.5 m/s、恢复系数 0.25） |
| 24 | 俯冲姿态修复 | `CMatrix::SetTranslate()` 会把 right/forward/up 重置为单位阵（`Matrix.cpp:157`）；v2.6 先写姿态再 `SetTranslate`，导致日志 `fwd=-Z` 但画面始终水平。v2.7 改为先平移后写基向量，实机跟拍确认俯冲段机头垂直朝下 |
| 25 | 远景标记 / 特效 | 标记射线 5000→**8000 m**；碰撞模型未加载的远建筑改用**手动模型射线**（大建筑列表 + 扇区建筑，球体预筛 + Möller–Trumbore 三角形命中；读不到三角形就放弃标记，不再用球面点）；模型射线标记的打击忽略不可见碰撞，只在标记点引爆；爆炸/火焰/烟雾粒子创建距离 85–200 m→**8500 m**，火球/烟/焰尺寸按相机距离放大 |

关键数字一览：

| 参数 | 数值 |
|------|------|
| 警用直升机数量 / 槽位 | 5 / `HELI_RANDOM0..4` |
| 警用直升机补刷间隔 | 需求 >2 架时 6 s，否则 15 s |
| 阿帕奇攻击半径 | 300 m（进入判定 +20 m） |
| 阿帕奇巡航速度上限 | 1.55（游戏速度单位） |
| 接敌距离 | 每次随机 10–300 m |
| 攻击航线 | 俯冲 → 拉升急停 → 悬停 → 180° 转向 |
| 俯冲/急停/悬停时长 | 1.4–2.4 s / 1.1–1.6 s / 2.5–4.0 s |
| 180° 转向 | 1.5 s，约 2.09 rad/s |
| 机炮连射 / 冷却 / 间隔 | 20 s / 10 s / 125 ms |
| 机炮炮口 / 方向 | Hunter 炮位 `vecHunterGunPos` / 机头前向 |
| 机炮弹着特效 | Ped：3×`PARTICLE_TEST`；实体：16×`PARTICLE_SPARK` + 烟 |
| 导弹总弹量 / 发射 | 24 / 每 0.5 s 一轮，两侧发射管成对 2 发 |
| 导弹发射点 / 方向 | Hunter 发射管 `±vecHunterRocketPos` / 机头前向（±20° 发射门限） |
| 导弹打空补给 | 10 s 后补满 24 枚 |
| 导弹最大寿命 | 6 s |
| 投弹间隔 / 数量 | 10 s / 2 枚（手雷、燃烧瓶、催泪弹随机） |
| 阿帕奇补刷延迟 | 30 s |
| 犀牛 HP | 5000 |
| 犀牛出警上限 | 10（law-enforcer 犀牛计数） |
| AI 坦克开炮间隔 / 射程 | 5 s / 250 m |
| AI 坦克炮弹速度 / 引信 | 200 m/s（4.0 单位/帧，无重力、无 1.07 加速）/ 3 s |
| 炮击每轮 / 投弹窗口 | 20 s / 20 s（每 500 ms 一枚，约 2 发/秒） |
| 炮击触发 | **仅调试菜单 `Fire barrage now`**；不再自动开火 |
| 炮击弹量 / 覆盖半径 / 高度 | 无限 / 100 m / 玩家上方 1000 m |
| 炮击弹速 / 爆炸半径 | 50 m/s（1.0 单位/帧，笔直缓降，约 20 s 落地）/ 10 m（`EXPLOSION_ROCKET`） |
| 无人机生成 / 高度 | 以标记点为圆心随机方位，水平距离 2.2–4.3 km（由 10 s 航程反算）/ 5000 m |
| 无人机武器速度 | 2400 km/h 起步（800×3），末端加速到 3600 km/h（1200×3，1000 m/s） |
| 无人机俯角 / 飞行时间 | 60–90° 随机（与水平面夹角）；总时长固定 10.0 s；无压坡度 |
| 无人机 ped/玩家伤害半径 | 100 m |
| 无人机载具伤害半径 / 视觉半径 | 40 m / 200 m |
| 无人机额外爆炸 | 100 m 内固定 5000 原始伤害；客机 `BlowUpCar` |
| 真实火焰 / 二次爆炸半径 | 40 m（200 m 外仅有烟雾/火球粒子，不点燃交通） |
| 车辆伤害节奏 | 8 辆立即 + 每 250 ms 2 辆，持续 15 s |
| 爆炸/燃烧/黑烟持续时间 | 15 s |
| 无人机 HUD / 碎片 | 中文倒计时“无人机来袭倒计时：x秒” / 50% 吸附（12 块喷火）+ 50% 落地反弹 |
| 俯冲渲染姿态 | 机头沿 `fwd` 俯仰，末端 `rwup ≈ (0.02, 0.04, -1.00)`；先 `SetTranslate` 再写基向量 |
| 标记射线 / 特效可见距离 | 8000 m（武器原 5000）/ 粒子创建 8500 m（原 85–200 m） |
| 远景模型求交 | 大建筑 3 个层级 + 射线经过扇区建筑；每原子球预筛，三角形预算 40 万；无三角形命中则标记失败 |
| 远景打击引爆 | 模型射线标记跳过 LOS/地面/45 m 半径，只在航程终点（标记点）引爆 |
| 无人机武器弹药 / 射击间隔 | 10 发 / 1000 ms |
| 蓝圈炸弹扩张 / 收缩 | 50 m/s 扩至 300 m，到达上限立即以 50 m/s 收缩至 0（各约 6 s，总寿命约 12 s） |
| 蓝圈炸弹伤害 / 频率 | 每 250 ms 25 点，实际 **100 HP/s**（玩家与 NPC 均按各自伤害系数反算，护甲照常吸收） |
| 蓝圈炸弹同屏上限 | 无上限（动态数组按需扩容，球体互不替换） |
| 蓝圈炸弹弹量 / 引信 | 10 发 / 2 s（手雷同款弹跳物理） |
| 内部最高通缉等级 | 20 |

---

## §1 清理既有魔改与恢复警用直升机射击

### 1.1 删除的未记录魔改（Heli.cpp）

改动前 `CHeli::ProcessControl` 的警用直升机分支包含三段未记录在案的行为：

1. 每帧遍历整个 ped 池（O(ped pool)），用于判断/压制某些目标；
2. 强制关闭警用直升机的射击；
3. 每帧把玩家附近非玩家犀牛的 `m_fHealth` 重置为 100。

三段代码均已删除。第 3 段与 §4 的坦克耐久直接冲突：若不删除，犀牛无论设多少 HP 都会被每帧压回 100。Heli.cpp 原本是 GBK 编码，本次为便于维护已转为 UTF-8。

### 1.2 射击逻辑恢复

`src/vehicles/Heli.cpp:536-584` 恢复为原版结构：

- 随机警用直升机按通缉等级取 `shootTimeout`：0–2 星不射击，3 星 10 s、4 星 5 s、5 星 3.5 s、6 星及 **default** 2 s；
- 原代码在内部等级 20 时没有命中任何 `case`，`shootTimeout` 未初始化；现已补 `case 6: default:`；
- `NoPolice()` 区域超时减半；
- 射击间隔 250 ms，`FireOneInstantHitRound(..., 15)`，保留原版散布与音效。

脚本/卡塔琳娜直升机仍走 `shootTimeout = 1500` 分支。

### 1.3 弹道路径的既有改动（补记录）

用户指出"火箭弹相关代码被魔改了且没有记录"。本次没有重写弹道，只记录了阿帕奇所依赖的现状，供后续排查：

- `src/weapons/ProjectileInfo.cpp:76`：`hunterRocket = 武器为 ROCKET 且发射者是 MI_HUNTER`，这是阿帕奇复用玩家猎杀者火箭路径的判定；
- `src/weapons/ProjectileInfo.cpp:103`：火箭默认引信改为 120 s（原版为短引信），可跨越大半个地图；
- `src/weapons/ProjectileInfo.cpp:104-129`：Sparrow/Hunter/Sentinel/Chopper 发射时继承载具速度并沿机头方向出膛；
- `src/weapons/ProjectileInfo.cpp:232-237`：载具投掷物（手雷/燃烧瓶/催泪弹）继承载具速度并下坠，安全引信 10 s/20 s；
- `src/weapons/ProjectileInfo.cpp:245-257`：32 个弹道槽全满时，Hunter 火箭会回收最老的一枚，避免连射被锁死；
- `src/weapons/ProjectileInfo.cpp:292-298`：Hunter 火箭关闭重力、浮力、碰撞与 CPhysical 积分，改由 `UpdateHunterRocket` 扫掠移动（`ProjectileInfo.cpp:399-441`），出膛 150 ms 且离开载具安全距离后才武装；
- `WEAPONTYPE_MISSILE` 分支带独立追踪逻辑（`UpdateHomingMissiles`，`ProjectileInfo.cpp:321-372`）。**该分支与阿帕奇无关**，阿帕奇用的是 `WEAPONTYPE_ROCKET`。

结论：阿帕奇导弹 = 猎杀者火箭路径 + 6 s 寿命上限，不新增弹道类型。

---

## §2 五架警用直升机

相关：`src/vehicles/Heli.h:19-32`、`src/core/Wanted.cpp:70-81`、`src/vehicles/Heli.cpp:1192-1224`、`1340-1347`。

- `NUM_RANDOM_HELIS = 5`，槽位扩展为 `HELI_RANDOM0..4`，`NUM_HELIS = 8`（5 随机 + 阿帕奇 + 脚本 + 卡塔琳娜）；
- `NumOfHelisRequired()`：通缉等级 ≥3 返回 5，忽略通缉时返回 0；
- 补刷：需求 >2 架时每 6 s 尝试一次，否则 15 s；在 5 个随机槽里找空位生成；
- 删除：只对 5 个随机槽计数 `NumRandomHelis`，脚本/卡塔琳娜/阿帕奇不计入；
- 高度分层：悬停高度 `45 - m_nHeliId*5`，追击高度 `35 - m_nHeliId*5`，避免 5 架重叠；
- 探照灯历史数组由 6 扩到 10（`Heli.h:60-61`），移位循环 `i = 9`，索引 `m_nHeliId + 2` 在 5 架场景下最大为 9，不再越界；
- `GenerateHeli` 的 `m_nHeliId` 查重循环由 `i < 4` 改为 `i < NUM_HELIS`。

---

## §3 六星 AI 阿帕奇

### 3.1 生命周期

相关：`src/vehicles/Heli.cpp:1238-1249`、`1251-1262`、`1264-1322`、`src/vehicles/Heli.cpp:1144-1190`。

- 出动条件：`AreArmyRequired()`（内部等级 ≥6）且非 `PlayerNoRain()` 且不在室内；
- 同时只有 1 架；槽位 `HELI_APACHE` 空闲、`MI_HUNTER` 已加载、距上次死亡 ≥30 s 才生成；
- 生成位置：玩家周围 320 m 随机方位，+90 m 高度；若越出地图边界（x ±2400 / y ±2000）则翻到对侧；
- 生成时为 `PERMANENT_VEHICLE`、锁定、`m_numSwat = 0`、`STATUS_HELI`，并分配不冲突的 `m_nHeliId`；
- 通缉解除/进入室内/下雨：状态置 `FLY_AWAY`，爬升到 150 m 后删除，并写入 30 s 补刷时间；
- 被击落：走原版直升机爆炸流程，删除后同样 30 s 补刷；
- `m_nExplosionTimer`、`m_nPoliceShoutTimer` 等原版计时器照常初始化。

### 3.2 飞行与机动

相关：`src/vehicles/Heli.cpp:661-995`、`src/vehicles/Heli.h:42-49`。

- `ProcessControl` 最前面按 `m_heliType == HELI_TYPE_APACHE` 分流，完全接管 Kinematic 运动；
- 攻击航线状态机（`m_apacheManeuver`）：
  1. `ORBIT`：绕玩家飞行，接敌半径取 `m_fApacheStandoff`；每次抖动和每轮攻击结束后在 **10–300 m** 随机重选；
  2. `DIVE`：俯冲，水平朝玩家、垂直 −0.85，持续 1.4–2.4 s；距离 <30 m 或高度低于地面 +24 m 时提前转出；
  3. `PULLUP`：拉升急停，水平目标速度归零（3 倍减速度），垂直 +0.6，持续 1.1–1.6 s；
  4. `HOVER`：悬停 2.5–4.0 s，速度强制收敛到 0，机头保持指向玩家；
  5. `TURN180`：原地 180° 转向，1.5 s（约 2.09 rad/s），压 0.55 rad 坡度；结束后回到 `ORBIT` 并重选接敌距离；
- ORBIT 目标高度每 2.2–4.2 s 抖动一次（`2200 + rand & 0x7FF` ms），取玩家 +35~65 m 与地面 +30 m 的较大值，并保底玩家 +25 m、地面 +20 m；
- 地面高度 4 Hz 采样（250 ms 一次），俯冲时提高到 10 Hz（100 ms），不逐帧 `FindGroundZFor3DCoord`；
- 水平速度 `clamp(距离*0.06, 0.06, 1.55)`，垂直 ±0.25；加速度 0.02/ms（俯冲 ×1.8、急停 ×3.0、悬停/转向 ×3.5），垂直按 0.6 系数；
- 避障：每 8 帧在机头前 30 m、半径 8 m 做一次 `TestSphereAgainstWorld`，命中则拉升、反向环绕、速度衰减；
- 姿态：普通状态 320 m 内机头指向玩家，之外指向速度矢量；俯冲直接指向玩家、急停沿“前+上”、转向按固定角速度水平旋转；右/前/上正交化；
- `FLY_AWAY`/`SHOT_DOWN` 两个状态单独处理，不执行攻击逻辑；所有移动仍走 `GetMatrix().GetPosition() += speed*timeStep` + `RemoveAndAdd()` + `UpdateRwFrame()`，与原版直升机一致。

### 3.3 机炮

相关：`src/vehicles/Heli.cpp:919-962`。

- 起爆条件：当前不在连射、冷却已过、LOS 通、距离 ≤300 m；
- 连射 **20 s**（`APACHE_GUN_BURST_MS`），到点后进入 10 s 冷却（`APACHE_GUN_COOLDOWN_MS`）；
- 射击频率 8 发/s（125 ms），固定墙钟节奏，不受帧率影响；
- 炮口与方向完全按 Hunter 定义：`GetMatrix() * vecHunterGunPos`（`0, 4.8, -1.3`，与玩家 Hunter / 脚本 `COMMAND_FIRE_HUNTER_GUN` 相同）+ 机体速度提前；射线沿 **机头前向 `GetForward()`**，不再朝玩家位置取提前量与自定义散布；
- 伤害 10，调用 `FireOneInstantHitRound`（不直接走 `FireInstantHit`：阿帕奇没有司机，`DoBulletImpact` 的 `shooter->IsPed()` 分支不会对 Ped 造成伤害）；
- 弹着点额外加 **minigun 特效**：先用 `CWorld::ProcessLineOfSight` 求实际命中点，命中 Ped 时加 3 个 `PARTICLE_TEST`（与 `DoBulletImpact` 的 minigun 分支相同），命中建筑/载具/物体时加 16 个 `PARTICLE_SPARK` + `PARTICLE_BULLETHIT_SMOKE`；
- 抛壳 `AddGunshell` + 音效 `SOUND_WEAPON_SHOT_FIRED`；
- LOS 4 Hz 更新（250 ms），避免每帧 `GetIsLineOfSightClear`。

### 3.4 导弹与补给

相关：`src/vehicles/Heli.cpp:611-655`、`947-985`。

- 弹量 24（`APACHE_MISSILE_BUDGET`），构造函数初始化为满弹；
- 发射条件：有余弹、LOS 通、35 m < 距离 ≤300 m、距上次发射 ≥0.5 s，且机头与目标夹角 ≤约 20°；
- **每 0.5 s 一轮**，每轮从 Hunter 的两侧发射管 **成对射出 2 发**（弹量按 1 计），24 枚约 12 s 打光；
- 弹道寿命 6 s，同屏最多约 12 枚在飞；32 个弹道槽仍有余量；
- **打空后 10 s（`APACHE_MISSILE_RESUPPLY_MS`）补满 24 枚**，补给计时从最后一枚发射时开始；
- `FireApacheRocket` 走原版 Hunter 路径 `CWeapon(WEAPONTYPE_ROCKETLAUNCHER).FireProjectile(this, &source, 0.0f)`：
  - 出生点为 Hunter 定义的两侧发射管：`GetMatrix() * vecHunterRocketPos`（`2.5, 1.0, -0.5`）与镜像 x 的 `-2.5, 1.0, -0.5`，再加机体速度提前；
  - 方向为 **当前机头前向**（不再临时改机体姿态对准目标），与原版载具火箭出膛方向一致，导弹继承机体速度；
  - 创建成功后把本机所有 Hunter 火箭的 `m_nExplosionTime` 压到 `now + 6000`，避免 AI 脱靶弹在 32 个槽里占用 120 s；
  - 播放 `SOUND_WEAPON_ROCKET_SHOT_NO_ZOOM`。

### 3.5 投弹

相关：`src/vehicles/Heli.cpp:972-988`。

- 每 10 s（墙钟）尝试一次，距离 ≤300 m 时投下 2 枚；
- 每枚类型独立随机：手雷 / 燃烧瓶 / 催泪弹；
- 出生点 `GetMatrix() * (±1.2, -1.0, -2.2)`；
- 复用 `CProjectileInfo::AddProjectile` 的 `vehicleDrop` 路径：继承机体速度并下坠，接触即炸；未接触时安全引信 10 s（催泪弹 20 s）；
- 投掷物与导弹共用 32 个弹道槽；每 10 s 2 枚、催泪弹最长 20 s，极端情况下常驻约 4 枚。

### 3.6 帧预算

| 项 | 频率 |
|----|------|
| 地面高度采样 | 4 Hz |
| LOS 判定 | 4 Hz |
| 世界避障球测试 | 每 8 帧 |
| 机炮 | 8 发/s（墙钟），连射 20 s / 冷却 10 s |
| 导弹 | 每 0.5 s 一轮（成对 2 发），单枚寿命 6 s，最多约 12 枚在飞 |
| 投弹 | 每 10 s 2 枚 |
| 探照灯阴影 | 阿帕奇直接跳过（`Heli.cpp:918-922`） |

5 架警用直升机 + 1 架阿帕奇 + 10 辆犀牛的组合**尚未实测帧率**，见 §9。

### 3.7 Hunter 模型适配

`MI_HUNTER` 在 `vehicles.ide` 中是 `car` 类型，`CVehicleModelInfo` 用 `carIds` 映射，转子没有直升机层级 ID。为让 AI 阿帕奇能正确转动机头和抛掷残骸：

- `src/vehicles/Heli.cpp:125-156`：`CHeli::SetModelIndex` 对 `MI_HUNTER` 按名字查找 `toprotor` / `rearrotor`，写入 `HELI_TOPROTOR` / `HELI_BACKROTOR`；tail/topknot/skid 置空，避免击落时把汽车轮子当残骸抛出；
- `src/modelinfo/VehicleModelInfo.cpp:121-123`：`heliIds` 增加 `rearrotor → HELI_BACKROTOR` 别名（随包 DFF 使用的是 `rearrotor`，不是 `backrotor`）；
- `CHeli::Render` 对两个转子 frame 做空指针检查（`Heli.cpp:890-916`）。

### 3.8 击落解体效果（阿帕奇 + 警用直升机）

AI 阿帕奇与玩家驾驶的 Hunter 使用同一 `MI_HUNTER` 模型。玩家 Hunter 由 `CAutomobile::BlowUpCar` 处理，机身在爆炸瞬间交给 `CFragmentDebris::Shatter` 切成 100 块飞散碎片；AI 阿帕奇与警用直升机是 `CHeli`（继承 `CVehicle`，不走 `CAutomobile::BlowUpCar`），需要单独处理。

现在 `CHeli::UpdateHelis` 对**所有** `HELI_STATUS_SHOT_DOWN` 的直升机执行统一流程：

1. **冒烟**：从被击落起每 80 ms 在机尾上方生成 `PARTICLE_CARFLAME_SMOKE`；
2. **着火**：爆炸前 1.5 s 置 `bRenderScorched` 并开始每 120 ms 生成 `PARTICLE_CARFLAME` 火焰；
3. **空中爆炸解体**：3 s 引信到期（或提前触地）时生成 `EXPLOSION_HELI`，随后 `CFragmentDebris::Shatter`：
   - AI 阿帕奇：`HUNTER_FRAGMENT_COUNT` = **100 块**（与玩家 Hunter 相同）；
   - 警用直升机：**50 块**（Hunter 的一半）；
4. 碎片在删除实体前从当前 clump 采样，保留机体贴图/上漆与飞行速度；
5. 触地检测（200 m 内每 80~120 ms 采样一次地面高度）会把引信清零，避免机体沉入地面后延迟爆炸。

原版 VC 的两段式坠毁代码（抛后旋翼/尾段、`EXPLOSION_HELI2`、40 颗 `PARTICLE_HELI_DEBRIS`、抛主旋翼/起落架）已整体用 `#if 0` 注释保留，不再执行。

被击落入口统一改为 `CHeli::StartShotDownCrash(HELI_CRASH_FUSE_MS)`（3000 ms），火箭、子弹、狙击三条路径共用；重复命中不会重置引信。

---

## §4 坦克：10 辆、防弹、5000 HP、不防爆

### 4.1 装甲与耐久

相关：`src/vehicles/Automobile.cpp:64`、`244-250`。

```cpp
#define RHINO_MAX_HEALTH (5000.0f)
...
}else if(GetModelIndex() == MI_RHINO){
    bExplosionProof = false;
    bBulletProof = true;
    m_fHealth = RHINO_MAX_HEALTH;
}
```

- 防弹恢复：`bBulletProof = true`，子弹不再扣血；
- 不防爆：`bExplosionProof = false`，火箭/手雷/连锁爆炸正常结算伤害；
- 5000 HP 是本次设计值（不是原版 1000）：单发火箭/爆炸只扣一段耐久，需要多轮爆炸才会摧毁；用户要求"炸到扣耐久度"，1000 HP 在 VC 的爆炸伤害下通常接近一击摧毁，因此上调；
- 全工程没有其它位置把载具重新设为 `bExplosionProof = true`；原先 Heli.cpp 每帧重置血量的代码已删除（§1.1）。

### 4.2 十辆出警

相关：`src/control/CarCtrl.cpp:976-992`、`src/core/Wanted.cpp:354-355`。

- `ChoosePoliceCarModel` 的军队分支先统计全载具池中 `bIsLawEnforcer && MI_RHINO` 的数量，<10 就继续返回 `MI_RHINO`，达到 10 后返回 `MI_BARRACKS`；
- 最高通缉分支 `m_MaximumLawEnforcerVehicles = 20`、`m_MaxCops = 30`（原 3 / 20），给 10 辆坦克留出 traffic 预算；
- `src/control/CarAI.cpp:663-675`：内部等级 7–20 落入 `default`，警察/坦克巡航速度返回 `1.3 × fMaxVelocity`（原来返回 0，等级 20 时警车会停在原地）；
- `src/core/Streaming.cpp:1662`：军队通缉时额外常驻 `MI_HUNTER`，解除后恢复可删除，保证阿帕奇生成时模型已加载。

注意：10 辆坦克仍通过普通警察交通刷车通道投放，不是专用"坦克空投"逻辑；实际同屏数量受环境车辆上限、道路可达性和玩家位置影响，见 §9。

### 4.3 AI 坦克炮击（每 5 秒、200 m/s）

相关：`src/vehicles/Automobile.cpp:3391-3478`（`TankControl` AI 分支）、`src/vehicles/Automobile.h:92`（`m_nTankNextShot`）、`src/weapons/ProjectileInfo.cpp`（Rhino 炮弹弹道）、`src/weapons/ProjectileInfo.h`（`m_bTankShell`）。

原先 `TankControl` 只服务玩家驾驶的犀牛，AI 犀牛从不使用主炮。现在：

- 每辆 AI 犀牛带独立 `m_nTankNextShot` 计时，**每 5000 ms** 最多开一炮；
- 目标为玩家，射程 **250 m**；玩家距离超出射程、或炮口到玩家被建筑/静态物体遮挡时不开火，炮塔仍持续跟踪；
- 炮塔按 `m_fCarGunLR = 车头角 - 目标角` 每帧转向玩家（沿用消防车 AI 的写法，速率 0.03×时间步 ≈ 1.5 rad/s），炮口位置复用玩家主炮的 `turrentBase/gunEnd` 计算；残差 > 0.05 rad（约 3°）时不开火，避免炮弹从车体背面出膛；
- 开火时把车体矩阵的 forward/right/up 临时指向炮口方向，调用 `CProjectileInfo::AddProjectile(this, WEAPONTYPE_ROCKET, 炮口 + 2.5 m, 4.0f)`，随后立即恢复车体矩阵（与阿帕奇发射火箭的做法一致）；
- `ProjectileInfo` 为 `MI_RHINO` 增加专用弹道：速度 = 车体朝向 × 4.0，**4.0 单位/帧 × 50 Hz = 200 m/s**；关闭重力、跳过火箭的 `×1.07` 逐帧加速与火箭烟迹，引信 3 s（约 600 m）；
- 命中/引信到期统一走 `RemoveProjectile`，但爆炸类型改为 `EXPLOSION_TANK_GRENADE`（与玩家犀牛主炮一致），不再用火箭爆炸；
- 炮弹的 `m_pSource` 通过 `RegisterReference` 注册；坦克在炮弹飞行途中被摧毁时该指针自动置空，不会留下悬空指针；
- 开火伴随 `SOUND_WEAPON_ROCKET_SHOT_NO_ZOOM`、炮口烟与枪口闪光。

实现细节：`ProjectileInfo.cpp` 仍是 GBK，本次通过字节级替换写入，未转换编码，避免整文件 diff。

---

## §5 警察/特警/军人武器随机化

相关：`src/peds/CopPed.cpp:23-61`（武器池）、`63-120`（构造函数发放）、`455-465`（追击时拔枪）。

`CCopPed` 构造函数此前把所有警种固定发放 `WEAPONTYPE_MINIGUN`（加特林，1000 发），追击逻辑在通缉 >1 时也强制切到加特林。现在：

| 警种 | 随机武器池 |
|------|-----------|
| 普通警察 `COP_STREET` | 柯尔特、蟒蛇、霰弹枪、UZI、TEC9、MP5、Ruger |
| FBI `COP_FBI` | MP5、M4、Ruger、UZI、蟒蛇、霰弹枪 |
| 特警 `COP_SWAT` / 直升机特警 | MP5、UZI、M4、Ruger、霰弹枪、SPAS12 |
| 军人 `COP_ARMY` | M4、Ruger、M60、MP5、狙击枪、SPAS12 |
| 迈阿密风云 `COP_MIAMIVICE` | UZI、MP5、柯尔特、蟒蛇、霰弹枪 |

- 每名 ped 在构造时独立随机，同一波警力会混用不同枪械；
- 普通警察保留警棍，随机枪械走 `GiveDelayedWeapon`，保持原版"先警棍、后拔枪"；
- FBI/特警/军人/迈阿密风云沿用"延迟发放 + 立即设为当前武器"；
- 通缉等级 >1 时，警察不再切加特林，而是扫描自己的武器槽，拔出随机分到的枪；
- 武器模型由 `GiveDelayedWeapon` 内部 `RequestModel` 按需加载，不增加常驻流式模型；
- 武器池刻意排除火箭筒、火焰喷射器、加特林和投掷物，避免近距离自爆和爆炸刷屏；
- **特警/军队武器散布 +50%**：`m_wepAccuracy` 由 100 下调为特警 **52**、军人 **76**（按原版 68/84 的 `100-accuracy` 散布乘 1.5 换算）；普通警察/FBI/迈阿密风云仍为 100。`CWeapon::FireInstantHit` 的瞄准误差随 `100 - m_wepAccuracy` 线性放大，因此特警/军人的弹着散布分别扩大 50%。

---

## §6 玩家受击不打断开火/不倒地

相关：`src/weapons/Weapon.cpp:1399-1420`、`1841-1855`、`2611-2618`、`3048-3056`、`src/weapons/BulletInfo.cpp:136`、`src/core/World.cpp:2297-2308`。

原逻辑在玩家中弹时会依次做三件事：

1. 普通子弹：`ClearAttackByRemovingAnim()` 后播放 `ANIM_STD_HITBYGUN_*`，直接打断开火/瞄准动画；
2. 霰弹枪等：`bIsStanding = false` + `SetFall(1500, ...)`，玩家倒地；
3. 爆炸：`bIsStanding = false` + `SetFall(2000, ...)`，玩家被炸倒。

现在只对玩家关闭这些反应，NPC 保持原版：

| 路径 | 修改 |
|------|------|
| 普通子弹 `FireInstantHit` | 玩家不播受击动画、不 `ClearAttack`、不再走击倒分支；伤害照常 |
| 车内扫射 `FireInstantHitFromCar` | 玩家不播受击动画 |
| 直升机/阿帕奇机炮 `FireOneInstantHitRound` | 玩家不播受击动画，开火状态不被打断 |
| 狙击/飞行子弹 `CBulletInfo::Update` | 玩家不播受击动画 |
| 爆炸 `CWorld::TriggerExplosionSectorList` | 玩家不再 `bIsStanding=false`、不再 `SetFall`；伤害与爆炸击退力保留 |

霰弹枪/重武器击倒分支现在只对非玩家生效。玩家被命中时只扣护甲/血量，开火动画和站立状态继续。

### 6.1 修复：霰弹枪把玩家瞬移 +50 m

`CWeapon::Fire` 的 `WEAPONTYPE_SHOTGUN` 分支里残留了一行调试代码：

```cpp
FindPlayerPed()->SetPosition(FindPlayerCoors().x, FindPlayerCoors().y, FindPlayerCoors().z+50.0f);
```

任何 NPC（包括警察）开霰弹枪都会把玩家抬高 50 m。随机军警武器后，街头警察/特警/军人会刷到 `SHOTGUN`/`SPAS12`，于是玩家被警察射击时 z 坐标持续抬升。已删除该行，并把 `SHOTGUN` 与 `SPAS12_SHOTGUN`、`STUBBY_SHOTGUN` 合并为同一正常分支。

警用直升机与 AI 阿帕奇的机炮走 `FireOneInstantHitRound`，不存在这条瞬移逻辑；若这两者单独攻击时仍出现抬升，需要新的复现信息继续排查。全工程已确认没有其它对玩家 `SetPosition(z+…)` 的武器/载具代码。

---

## §7 通缉等级谓词

相关：`src/core/Wanted.cpp:44-68`。

内部通缉上限是 20 级（HUD 按原版只画 6 颗星，6 级以上全亮），但原版谓词按固定等级匹配：

| 谓词 | 修改前 | 修改后 |
|------|--------|--------|
| `AreMiamiViceRequired` | `>= 3`（参考源码行为） | `== 3` |
| `AreArmyRequired` | `== 6` | `>= 6` |

SWAT（`== 4`）和 FBI（`== 5`）与参考源码一致，未改动。

关键点是 `AreArmyRequired`：若不改成 `>= 6`，内部等级 7–20 时军队/坦克/阿帕奇全部不会出动。迈阿密风云收紧为精确等级 3，避免高等级时 3 星警力仍混在 20 星追捕里。

---

## §8 构建与交付

```bash
cd "D:/BaiduNetdiskDownload/GTAVC2COPY/GTAVC"
python build/run_build.py
```

| 项 | 值 |
|----|-----|
| 结果 | 2026-11-10 02:51 增量构建 exit=0，errors=0 |
| 配置 | Debug / win-amd64-librw_d3d9-oal / x64 |
| 构建输出 | `build/beach-build/reVC.exe` 7,012,352 B，`reVC.pdb` 35,368,960 B |
| 交付 | 根目录 `reVC-HunterTest.exe` + `reVC-HunterTest.pdb`，另存 `reVC-DroneTest.exe` + `reVC-DroneTest.pdb`（02:51） |
| 交付 MD5 | `a06e9f966dc65e0022f082866e747905`（PDB `26d6877c000e93885ffc9d91d008e0d5`） |
| 上一版交付 | `68feee35fb2ef021b30903842fa56c3f`（v3.0 02:28） |
| 官方 `reVC.exe` | 未改动，MD5 `e59b548a60ef9e0d1ff834f497961c84` |
| 自动测试 | **本轮按要求未跑自动测试**；v2.8 的 10 秒 / 3× / 随机俯角三发实测结果保留（angle=61.2°/76.0°/72.0°，eta=10.0，末端 999.6–999.7 m/s） |
| 冒烟 | 仅编译验证（0 错误）；远景模型求交/远距引爆/特效放大为静态实现，需用户实机复测；激光绘制已移除；`reVC-crash.txt` 未变 |
| 新增日志 | 远景模型射线命中：`mark model-ray hit=(...) normal=(...) range=...`；`launch ... farMark=1` 表示该发跳过碰撞；`blast ... fxScale=...` 记录远景特效放大倍数 |

根目录 `reVC-ShadowTest.exe` 是更早的构建（6,950,400 B），与本次交付不是同一个文件。

---

## §8.1 大量 NPC 时闪退修复

### 根因

实体池满时 `CPool::New()` 返回 `nil`（见 `src/core/templates.h:91-113`），但工程里有大量生成点直接解引用返回值。实测崩溃转储显示 `C0000005` 读取地址 `0x48`（空指针 `+0x48` 偏移），调用栈为 `CMatrix::operator=` ← `CRoadBlocks::CreateRoadBlockBetweenPoints` ← `GenerateRoadBlocks`，即路障 `CObject` 创建失败后立刻写矩阵。

人群密集时 ped 池（NUMPEDS=1000）先被占满，随后所有 `CPopulation::AddPed` 调用都会返回空；而 `AddPed` 自身在 `PEDTYPE_CIVMALE/CIVFEMALE/COP/EMERGENCY/FIREMAN/CRIMINAL/PROSTITUTE` 分支里先 `SetPosition` 再返回，属于「调用方还没机会判空就已崩溃」。这是「附近有大量 NPC 时容易闪退」的主因。

### 修复内容

统一策略：池满时静默放弃本次生成，让系统降级（少刷一个 NPC/车/路障），不再崩溃。

| 位置 | 修复 |
|------|------|
| `CPopulation::AddPed`（Population.cpp） | 所有 `new CCivilianPed/CCopPed/CEmergencyPed` 分支创建后立即判空返回 `nil` |
| `CPopulation::AddPedInCar` | `AddPed` 返回空时返回 `nil`，不再写 `bUsesCollision`/武器/`AddInCarAnims` |
| `CPopulation::AddDeadPedInFrontOfCar` | 同上 |
| `CPopulation::AddToPopulation` | 平民批量生成判空后 `break` |
| `CVehicle::SetUpDriver` / `SetupPassenger` | `AddPedInCar` 返回空时返回 `nil`，不再解引用司机/乘客 |
| `CHeli::SendDownSwat` | SWAT 生成失败返回 `false`；绳索注册失败则回收刚生成的 SWAT |
| `CRopes::CreateRopeWithSwatComingDown` | 同上 |
| `CRoadBlocks::CreateRoadBlockBetweenPoints` | 路障警员/车辆/`CObject` 创建失败跳过该生成点 |
| `CSetPiece::TryToGenerateCopCar/TryToGenerateCopPed` | 生成失败返回 `nil`，调用方已有空判断 |
| `CCarCtrl::GenerateOneRandomCar` | 环境车创建失败直接返回 |
| `CCarAI::AddPoliceCarOccupants` | 迈阿密风云卧底车司机/乘客判空，生成失败不再解引用 |
| `CCarCtrl::GenerateOneEmergencyServicesCar` | 创建失败返回 `false` |
| `CCarGenerator::DoInternalProcessing` | 船/摩托/汽车创建失败直接返回 |
| `CStoredCar::RestoreCar` | 车辆创建失败返回 `nil` |
| `BeachNightlife` 路边停车生成 | 创建失败返回 `false` |
| 脚本建人/建车（`Script.cpp`、`Script2.cpp`、`Script4.cpp`、`Script7.cpp`） | 池满时返回句柄 `-1`，不再解引用 |
| `CTheScripts` 音频脚本对象（Script2.cpp） | 池满时返回 0，连续播放分支返回 `-1` |

另修正 `CVehicle::SetComponentAtomicAlpha` 的 `int32 → void*` 强转（C4312），改为 `(void*)(uintptr)alpha`，行为不变。

### 预期表现

- 人群/车辆达到池上限时，新的 NPC、警察、路障、环境车会「刷不出来」，但游戏继续运行；已有实体不受影响。
- 路障系统在池满时可能只生成部分警员/车辆/护栏，属于预期降级。
- 脚本任务在极端池满情况下创建角色/车辆会拿到 `-1` 句柄，依赖该句柄的后续脚本指令会失效，但不会崩溃。

---

## §8.2 原版警星 HUD 与圆形雷达恢复

参考源码：`D:\BaiduNetdiskDownload\reVC-20190221\re3-19feb21-reVC_1.0\re3-19feb21-reVC_1.0\src`。

### 警星 HUD（`src/render/Hud.cpp`）

改动前的自定义版本：星形图标被换成字符 `"6"`，循环放大到 20 星、分两行（每行 10 个），并留有"修改前/修改后"注释。现按参考源码恢复：

- `AsciiToUnicode(">", sPrintIcon)`（原版星形字形）；
- `for (int i = 0; i < 6; i++)`，单行坐标 `SCREEN_SCALE_FROM_RIGHT(110.0f + 23.0f * i)`、`SCREEN_SCALE_Y(87.0f)`；
- 内部通缉等级仍是 1–20：6 星以上时 6 颗星全亮，不再额外显示数字。

### 小地图（`src/core/Radar.cpp`）

自定义版本把圆形遮罩换成了方形白块、去掉了 `DrawRadarMask()` 调用、把地图改成半透明、扩大了雷达尺寸并加了 M 键缩放，同时把雷达坐标映射改成直接贴屏幕左下角。现按参考源码恢复：

- `DrawRadarMap()` 开头重新调用 `DrawRadarMask()`；
- `DrawRadarMask()` 恢复四角扇形（每角 8 顶点）圆形遮罩，删除方形顶点/灰色透明块；
- `TransformRadarPointToScreenSpace()` 恢复 `RADAR_LEFT / RADAR_BOTTOM / RADAR_WIDTH / RADAR_HEIGHT` 映射（FIX_BUGS 分支照原样保留）；
- `RADAR_MIN_RANGE / MAX_RANGE` 恢复 120 / 350 m；地图瓦片 alpha 恢复 255；`VERTEXALPHAENABLE` 恢复 FALSE；
- 删除 M 键缩放与 `radarwidth/radarheight/minrange/maxrange/radari` 等自定义全局；
- 保留蓝色毒圈绘制（`CPoisonCircle` 蓝环）；原先叠在玩家位置上的红色调试圆圈已删除。

`Radar.cpp`、`Hud.cpp` 保持 GBK 编码，用字节级替换恢复，未整文件转码。

---

## §8.3 调试炮击（无限弹量、仅菜单触发）

相关：`src/weapons/Artillery.h`、`src/weapons/Artillery.cpp`（新模块）、`src/weapons/Weapon.cpp`（更新/初始化/关闭钩子）、`build/reVC.vcxproj`（新增编译项）。

这是本轮新增的"炮击"攻击类型，使用火箭弹模型（`MI_MISSILE`）作为炮弹，默认随游戏持续启用（6 星通缉门槛已按需求移除）：

- 触发条件：**仅调试菜单 `Artillery → Fire barrage now` 手动触发**；不再随游戏开始或玩家存在自动投放，也不检查通缉等级；
- 每轮持续 **20 s** 持续轰炸；20 s 结束后立刻开始下一轮并在玩家当前位置重新标记圆心；玩家不存在（读档/过场）时停止投放，已经在空中的炮弹继续落地；
- 每轮开始时把玩家当前位置标记为圆心，**轮内不再更新**，即使玩家跑动，弹着点仍落在标记处周围；
- 每轮在半径 **100 m** 的圆盘内均匀随机（`r = sqrt(rand) * 100`）生成弹着点；
- 炮弹从标记点高度 **+1000 m** 处生成，**无限弹量**：从本轮开始每 **500 ms** 生成一枚（约 **2 发/秒**，单轮约 40 发），直到 20 s 结束；
- 下落速度固定 **1.0 单位/帧 = 50 m/s**：关闭重力、空气阻力设为 1.0、浮力 0，笔直缓降（1000 m 约 **20 s** 落地，首轮落地也要等约 20 s）；清理引信保持 60 s，避免半空自爆；
- 弹着高度在生成时用 `CWorld::FindGroundZFor3DCoord` 预计算，落点在水面以下时改用水面高度；
- 落地/引信到期产生 `EXPLOSION_ROCKET`（默认半径 **10 m**）；弹着点用 `gFireManager.StartFire` 点燃真实火焰（约 10 s，火池上限 40），并叠加 1 个爆炸火光、1 个火球、1 个火焰粒子与 **3 团黑色烟柱**（`PARTICLE_FIREBALL_SMOKE` + 黑色顶点色，尺寸 8–12，寿命 **3000 ms**，向上漂移）；
- 轨迹烟雾：改为与 **阿帕奇导弹完全相同的 `PARTICLE_ROCKET_SMOKE`**，每 **150 ms** 用 `CParticle::AddParticlesAlongLine` 沿上一段轨迹铺一次（6 s 寿命参数、无方向漂移）；原版导弹用 0.7 的间距与 0.4 的默认尺寸，炮击改用 **1.5 间距 + 4 m 尺寸**，以适配 1000 m 的观察距离和粒子池预算；
- 烟雾可见性说明：`ROCKET_SMOKE` 的 alpha 92、每帧 -2，约 0.9 s 淡出；以前炮弹 200 m/s 时烟雾瞬间被弹体甩开，所以看不见。现在弹速 50 m/s，弹体在烟雾寿命内约前进 45 m，尾迹仍贴着弹体，形成与阿帕奇导弹一致的短尾烟；
- 为让 1000 m 高的炮弹远距离可见，模块初始化时扩大粒子创建距离：`ROCKET_SMOKE`/`FIREBALL_SMOKE` 2000 m、`EXPLOSION_MFAST`/`CARFLAME`/`FIREBALL` 600 m（配置值按平方比较，代码用 `SQR()`）；
- 调试菜单（Ctrl+M）新增 `Artillery` 分类：
  - `Fire barrage now`：无视通缉立刻打一轮完整的 20 s 轰炸（单次，结束后不再续）；
  - `Impact FX test (nearby)`：在玩家周围 30–110 m 生成 12 处落地燃烧，用于直接确认爆炸、火球、黑烟是否可见；
  - `Set 6-star wanted`：把通缉等级设为 6（炮击已改为仅菜单触发，不再由 6 星自动启动）；
  - `Force barrage (no wanted)`：历史开关，原用于绕过 6 星门槛；门槛移除后不再影响触发，保留仅为兼容调试菜单；
- 若 6 星下仍看不到炮击，先用 `Impact FX test` 区分是"触发没发生"还是"远处特效不可见"：前者检查通缉等级/模型加载，后者调大粒子或缩短投弹高度；
- 炮弹是 `CProjectile` 实体（`MI_MISSILE` 模型），使用对象池；50 m/s 下稳态约 **40 枚**同时在空中（2 发/秒 × 20 s 落地），槽位数组 200，通过 `RegisterReference` 注册槽位，世界清理导致实体销毁时槽位自动置空；
- 对象池满时该枚炮弹顺延重试（不会跳过本轮后续炮弹），`MI_MISSILE` 未加载时先请求模型。

设计取舍：

- 不走 `CProjectileInfo`（只有 32 个弹道槽），稳态上百枚同屏会溢出；改用独立模块 + 对象池，避免改动既有火箭/导弹逻辑；
- 不做每帧 LOS 检测：落点高度在生成时算好，逐帧只比较 z，上百枚同屏时开销远低于逐枚 LOS；
- 爆炸复用 `EXPLOSION_ROCKET`（10 m 半径与原版火箭一致），不新增爆炸类型、不动伤害表；
- 覆盖半径 **100 m**、20 s 连续轰炸：100 m 圆域内 10 m 爆炸几乎必定覆盖玩家，单轮必死；20 s 后重新标记圆心，形成"追着玩家标记点炸"的效果。

---

## §8.4 蓝圈炸弹（新武器 + BLUE 残留清理）

相关：`src/weapons/BlueBomb.h`、`BlueBomb.cpp`（新模块）、`WeaponType.h`、`WeaponInfo.h/.cpp`、`ProjectileInfo.h/.cpp`、`data/weapon.dat`、`src/render/Hud.cpp`、`src/core/main.cpp`、`src/render/Renderer.h/.cpp`、`src/core/re3.cpp`、`build/reVC.vcxproj`。

### 武器接入

- `eWeaponType` 新增 `WEAPONTYPE_BLUEBOMB`（索引 37，排在 `WEAPONTYPE_CAMERA` 之后）；`WEAPONTYPE_TOTALWEAPONS` 与 `WEAPONTYPE_HEALTH` 由 37 改为 38；
- `CWeaponInfo::ms_aWeaponNames` 增加 `"BlueBomb"`，`ms_aReloadSampleTime` 增加 0，`ms_aMaxAmmoForWeapon` 增加 -1；
- `data/weapon.dat` 新增行：`BlueBomb PROJECTILE 300.0 100 100 10 0 0.25 -500.0 800.0 1.0 ... grenade ... 270 -1 2424 2`，即 **手雷模型 270**、弹速/重力参数与手雷一致、`flags 2424`、**武器槽 2（投掷物）**、弹匣 10；
- `CWeapon::Fire` 把 `WEAPONTYPE_BLUEBOMB` 加入手雷/燃烧瓶/催泪弹分支，走 `FireProjectile` → `CProjectileInfo::AddProjectile`；
- `CProjectileInfo::AddProjectile` 为 BLUEBOMB 增加：预加载 `MI_GRENADE`、手雷同款弹跳物理（2 s 引信、弹性 0.5、`COLLRESPONSE_UNKNOWN5`）、创建 `CProjectile(MI_GRENADE)`；
- 引信到期时 `RemoveProjectile` 不为蓝圈炸弹生成爆炸，而是调用 `CBlueBomb::Start(projectile->GetPosition())`；投掷瞬间被墙挡住时 `RemoveNotAdd` 在出手点直接开球；
- **拾取兼容**：`LoadWeaponData` 对 BLUEBOMB 跳过 `CWeaponModelInfo::SetWeaponInfo`。否则 270 号模型的 weapon id 会被改写成 37，而 `Pickups.cpp` 靠模型 id 反查拾取武器，全世界的手雷拾取都会变成蓝圈炸弹；
- 调试菜单新增 `Weapons → Give blue bomb`：先预加载 270 号手雷模型与 `grenade` 动画块，再给予 10 发并切换到该武器（`re3.cpp`，GBK 字节级插入）。

### HUD

- 武器图标沿用 270 号模型的 TXD 图标（与普通手雷完全同一路径）；
- 手持蓝圈炸弹时，在武器图标上方（`SCREEN_SCALE_FROM_RIGHT(66)`、`SCREEN_SCALE_Y(16)`）显示蓝色文本 `BLUE BOMB`，带黑色投影，alpha 跟随武器淡出状态。

### 球体生命周期与伤害

- 球体数量**不设上限**：`Start` 优先复用空闲槽，槽位不足时容量按 2 倍扩容，不再替换旧球；
- 半径由显式扩张/收缩状态机驱动：`0 → 300 m` 以 **50 m/s** 扩张（约 6 s），到达上限的当帧置为收缩状态并立即开始以 **50 m/s** 收缩，缩到 0 时销毁（约 6 s，总寿命约 12 s）；旧实现只靠半径比较切换阶段，实测出现不收缩问题，本轮已改为状态机；
- 每 **250 ms** 遍历一次 ped 池，对 3D 距离落入球内的 ped 调用 `InflictDamage(nil, WEAPONTYPE_BLUEBOMB, 25.0f, PEDPIECE_TORSO, 0)`，并按目标类型反算伤害系数（玩家 ÷0.33、NPC ÷`m_defendWeakness`），使所有目标实际损失 **100 HP/s**；护甲仍按原版规则先行吸收；
- `bOnlyDamagedByPlayer` 的任务角色会按原版规则免疫"无来源"伤害；尸体与已死亡 ped 跳过。

### 渲染

- 在 `RenderEffects()` 末尾（所有不透明几何与粒子之后、第一人称载具之前）调用 `CBlueBomb::Render()`；主渲染路径与 `NEW_RENDERER` 路径均已挂接；
- 立即模式球体：16×24 网格、RGBA `(40,120,255,55)`、alpha 混合（`SRCALPHA/INVSRCALPHA`）、ZTest 开、ZWrite 关、双面渲染、关闭雾；球体内部可见，外部被建筑遮挡。

### 2026-11-09 21:12 修复：点击闪退、投掷不脱手、球体数量无限

**一、拿到蓝圈炸弹一开火就闪退（用了武器作弊后正常）**

- 根因：调试菜单 `Give blue bomb` 只调用了 `GiveWeapon` / `SetCurrentWeapon`，没有请求 270 号手雷模型。模型未加载时武器 atomic 为空，`grenade` 动画块也没有随模型依赖加载，`ASSOCGRP_THROW` 的 `assocList` 仍是 `nil`。
- 首次开火走 `CPlayerPed::ProcessPlayerWeapon → CPed::SetAttack → CAnimManager::BlendAnimation(ASSOCGRP_THROW, ANIM_WEAPON_FIRE)`；`CAnimBlendAssocGroup::GetAnimation` 直接返回 `&assocList[id - firstAnimId]`，此时 `assocList == nil`、`firstAnimId == 0`，得到野指针，`IsPartial()` 读 0 附近地址触发 `C0000005`。`reVC-crash.txt` 最后两条（build timestamp `6AF1BFC7`，正好对应 20:42 交付版本）栈即 `BlendAnimation → CPed::SetAttack → CPlayerPed::ProcessPlayerWeapon`。武器 cheat3 之所以「正常」，是因为它先 `RequestModel(MI_GRENADE)` 并 `LoadAllRequestedModels`，把模型和 `grenade` 动画块都加载了。
- 修复：
  - `CAnimBlendAssocGroup::GetAnimation(uint32)` 增加 `assocList`、`numAssociations` 与索引范围校验，动画块缺失时返回 `nil`，不再产生野指针；
  - `CPed::Attack` 启动开火动画处补 `nil` 保护，动画不可用时走 `FinishedAttackCB(nil)` 退出，避免把崩溃点推到后面的回调；
  - 调试菜单 `Give blue bomb` 在给武器前先 `RequestModel(MI_GRENADE, STREAMFLAGS_DONT_REMOVE)` + `LoadAllRequestedModels(false)` + `SetModelIsDeletable(MI_GRENADE)`，确保武器模型与 `grenade` 动画块就位。

**二、处于蓝圈范围内投掷有动画但炸弹不脱手**

- 根因：`CPed::Attack` 在 `GetWeapon()->Fire()` 之后只对 `MOLOTOV / GRENADE / DETONATOR_GRENADE / TEARGAS` 调用 `RemoveWeaponModel`，漏了 `WEAPONTYPE_BLUEBOMB`。普通手雷投出后手中模型会消失，投掷动画结束时 `FinishedAttackCB` 再挂回；蓝圈炸弹一直挂在手上，站在已有蓝圈里时新球又很难与旧球区分，看起来就像「做了投掷动作但炸弹没有扔出去」。
- 修复：把 `WEAPONTYPE_BLUEBOMB` 加入该移除列表，行为与普通手雷一致。

**三、同屏球体数量由 4 改为无限**

- `CBlueBomb` 由固定 `Zone ms_aZones[4]` 改为动态数组 `ms_pZones / ms_nNumZones / ms_nCapacity`；`Start` 优先复用空闲槽，槽满时按 2 倍扩容，不再替换半径最小的旧球；`Update` / `Render` 遍历全部槽位。
- 代价：同屏球数越多，每 250 ms 的全 ped 池伤害遍历和每帧 720 三角形/球的渲染开销线性增长，压力测试前不要一次堆太多球。

### BLUE 残留清理

| 位置 | 删除内容 |
|------|----------|
| `WeaponInfo.h` | `class CGrenadeBlueZone`、`static CGrenadeBlueZone ms_BlueZone[32]` |
| `WeaponInfo.cpp` | `PoisonCircle.h` include、`static ms_BlueZone`、`CGrenadeBlueZone::Start/Update/Render/Clear` 全部定义、乱码的手雷/蓝圈注释块 |
| `ProjectileInfo.h` | `static float blueRadius`、`m_bBlueZoneStarted`、`m_nBlueZoneStartTime`、`m_vecBlueZoneOrigin`、`UpdateBlueGrenade` 声明 |
| `ProjectileInfo.cpp` | `blueRadius`/`ms_BlueZone` 定义、`UpdateBlueGrenade` 注释块 |
| `Renderer.cpp` | `static ms_BlueZone`、每帧 32 次 `ms_BlueZone[i].Render()` 循环、`RenderBlueCubeAbovePlayer` 定义与蓝色调试注释 |
| `Renderer.h` | `RenderBlueCubeAbovePlayer` 声明、`RenderBlueCylinderAbovePlayer` 注释 |

---

## §8.5 无人机武器（相机标记 + 客机打击）

相关：`src/weapons/Drone.h`、`src/weapons/Drone.cpp`（新模块）、`src/weapons/WeaponType.h`、`src/weapons/WeaponInfo.h/.cpp`、`data/weapon.dat`、`src/weapons/Weapon.cpp`、`src/peds/PlayerPed.cpp`、`src/render/Hud.cpp`、`src/vehicles/Plane.h/.cpp`、`src/audio/AudioLogic.cpp`、`src/audio/AudioManager.h`、`src/core/re3.cpp`、`build/reVC.vcxproj`。

### 武器接入

- `eWeaponType` 新增 `WEAPONTYPE_DRONE`（索引 38，排在 `WEAPONTYPE_BLUEBOMB` 之后）；`WEAPONTYPE_TOTALWEAPONS` 与 `WEAPONTYPE_HEALTH` 由 38 改为 39；
- `CWeaponInfo::ms_aWeaponNames` 增加 `"Drone"`，`ms_aReloadSampleTime` 增加 0，`ms_aMaxAmmoForWeapon` 增加 -1；
- `data/weapon.dat` 新增行：`Drone CAMERA 5000.0 1000 1000 10 0 -1.0 -100.0 -1.0 -1.0 0.0 0.66 0.05 unarmed 0 10 3 0 10 3 25 292 -1 100 9`，即 **相机模型 292**、fire type `CAMERA`、flags `0x100`（1ST_PERSON）、武器槽 9（OTHER）、弹匣 10；
- `LoadWeaponData` 对 `WEAPONTYPE_DRONE` 跳过 `CWeaponModelInfo::SetWeaponInfo`，与蓝圈炸弹共用模型的处理一致：否则 292 号相机模型的武器 id 会被改写成 38，相机拾取/任务武器会被串成无人机；
- `CWeaponInfo::Initialise` 把 DRONE 的射击间隔固定为 1000 ms：camera 类武器的 `animLoopEnd < 98` 会让 `LoadWeaponData` 把射击间隔推导成 9 s，标记失败后等待过长；
- `CPlayerPed::ProcessPlayerWeapon` 把 DRONE 与 CAMERA 同样加入 1st-person/MODE_CAMERA 列表（动画组、进入相机模式、未进入时禁止转向三个分支）；
- `CWeapon::Fire` 的 `WEAPONTYPE_DRONE` 分支调用 `CDrone::Designate()`，不调用 `TakePhotograph`；`bIsShooting` 与 CAMERA 一样不置位；
- HUD：武器图标沿用 292 号模型的 `camera` TXD 图标；图标上方显示 `DRONE` 文本（`Hud.cpp`，与 `BLUE BOMB` 同一位置与投影）。

### 标记与客机

- 开火时从 `TheCamera.Cams[TheCamera.ActiveCam]` 的 `Source + Front*0.5` 向 `Front*8000` 发射屏幕中心射线（与远裁剪一致），`CWorld::ProcessLineOfSight(..., checkBuildings=true, checkVehicles=false, checkPeds=false, checkObjects=true, ...)` 只与建筑/物体求交；命中点写入 `ms_vecMark`，无命中返回 `false`，**不消耗弹药**；
- **远景模型兜底（v3.0）**：8 km 外的地图多为无碰撞低模，碰撞线会直接穿过。`Designate` 在碰撞线失败后调用 `RaycastBuildingModels`，用同一射线对**渲染模型**求交：
  - 候选来源：3 个层级的 `CWorld::GetBigBuildingList`（大建筑不进入扇区列表）+ 射线经过的 `ENTITYLIST_BUILDINGS` / `BUILDINGS_OVERLAP` 扇区（每 12.5 m 采样、扇区去重）；进入候选前先 `CEntity::UpdateRwFrame()` 刷新 LTM；
  - 每个 atomic 先用 `RpAtomicGetBoundingSphere` 做球体预筛，再按材质的 `rw::Mesh` 三角形做 Möller–Trumbore 求交（总计 40 万三角形预算），取最近命中；**没有三角形命中就放弃本次标记**，不再退到球面点（球面点就是之前“空气墙”的来源）；
  - 命中点/法线写入标记，日志 `reVC-drone.log` 记录 `mark model-ray hit=...`；
  - **远距打击不再检测碰撞（v3.0）**：模型射线标记置 `m_bIgnoreCollision`，`CDrone::Update` 跳过 `ProcessLineOfSight`、地面检测和 45 m 半径，只在航程终点把机体对齐到标记点引爆；否则飞机会在标记点半径外撞上不可见的流式碰撞壳（空气墙）；
- **远景特效可见（v3.0）**：`CParticle::AddParticle` 用每种粒子的 `m_fCreateRange` 直接拒绝远处粒子（原版 FIREBALL=200 m、CARFLAME=100 m、FIREBALL_SMOKE=85 m 等），8 km 外爆炸“无任何特效”。`CDrone::Initialise` 把打击用到的 10 种爆炸/火焰/烟雾粒子创建距离扩到 **8500 m**：FIREBALL、FIREBALL_SMOKE、CARFLAME、CARFLAME_SMOKE、EXPLOSION_MFAST/LFAST/MEDIUM/LARGE、HELI_DEBRIS、ROCKET_SMOKE；
  - 仅放宽创建距离还不够：20–30 m 的火球在 8 km 处只有几像素。`DroneFarFxScale(pos) = clamp(相机距离/500, 1, 24)` 用于放大无人机自己的火球/黑烟/火焰尺寸（火球上限 400、烟 360、焰 220），远距时火球 3 个、烟 4 团，爆炸不再是一个点；日志 `blast` 行记录 `fxScale`；
- **瞄准镜激光已取消（v3.1）**：`DrawScopeLaser`、`CHud::Draw` 中的调用、Im3D 绿线与 `Sprite.h`/`Draw.h` 依赖全部删除，瞄准镜不再绘制任何激光；
- 生成点：以**标记点**为圆心、随机方位，水平距离 = 巡航段 + 俯冲水平偏移（5000 m 高度、10 秒航程下约 **2.2–4.3 km**）；随机方位由 `CGeneral::GetRandomNumberInRange(0, TWOPI)` 决定；
- 目标：标记点；
- **飞行剖面（v2.8）**：
  - 先掷俯角 **θ ∈ [60°, 90°]**（与水平面夹角，`DEGTORAD`）；
  - `H = 5000 - target.z`；俯冲水平偏移 `H / tanθ`、俯冲长度 `H / sinθ`（θ>89.5° 时水平偏移按 0 处理）；
  - 10 秒航程 `L` 由 3× 速度表积分反算：`L = 10 / Σ(1/256)/v(f)`，本参数下约 **7196 m**；巡航长度 `L - 俯冲长度`（约 1.5–2.2 km）；
  - 生成点 = 标记点 + 随机方位 × (巡航长度 + 俯冲水平偏移)，z=5000；先平飞（fwd.z=0）直指标记点，到俯冲起点后沿 θ 角直线俯冲到标记点；
  - 俯冲开始后的前 80 m 用 smoothstep 把机头从水平旋到俯冲方向，避免单帧瞬转；机头沿 3D 飞行方向（俯仰），机翼保持水平；
  - 姿态矩阵每帧**先 `SetTranslate`、再写基向量**，最后 `UpdateRW()` + `UpdateRwFrame()`；`att` 日志的 `rwup` 应与 `fwd` 一致；实测 θ=61.2°→`rwup.z=-0.88`、θ=76°→`-0.97`、θ=90°→`-1.00`；
  - **v2.7 姿态渲染修复**：`CMatrix::SetTranslate()` 会把 right/forward/up 重置为单位阵（`src/math/Matrix.cpp:157-169`）。旧顺序「先写基向量、后 `SetTranslate`」会把姿态抹平、只剩平移，日志 `fwd.z=-1` 但画面里客机始终水平；现已改为先平移后写姿态，跟拍截图 `build/drone_evidence/dive_attitude_fixed.png`；
- 速度：**2400 km/h 起步（800×3）**，最后 40% 路程用 smoothstep 加速到 **3600 km/h（1000 m/s）**；按 256 段距离表推进；**总时间固定 10.0 s**；
- 客机实体：`new CPlane(MI_AIRTRAIN, PERMANENT_VEHICLE)`，`STATUS_ABANDONED`、`bIsLocked=true`、`bUsesCollision=true`、`bIsBIGBuilding=false`、`m_bDroneStrike=true`，与航线客机一样进入扇区列表（可被射击、可被看到）；
- `CPlane::ProcessControl` 在 `CReplay` 检查之后先处理 `m_bDroneImpact`：**在这里执行 `BlowUpCar` 与额外爆炸**，然后才处理无人机/残骸分支；这样化爆/解体发生在 `CWorld::Process` 内部，而不是武器更新阶段；
- 逐帧撞击判定（四选一）：① `ProcessLineOfSight(上一帧位置 → 当前位置，仅建筑/物体)` 命中；② `FindGroundZFor3DCoord` 显示已到地面 +3 m 内；③ 距标记 ≤45 m（命中时把机体对齐到标记点）；④ 弧长走完；命中点写回矩阵后置 `m_bDroneImpact`，由 `ProcessControl` 调用 `CPlane::BlowUpCar(nil)`（`EXPLOSION_HELI` + 燃油云 + 36 个碎片 + Voronoi 解体 + 相机抖动，即客机爆炸流程）；
- 额外爆炸（在 `CPlane::ProcessControl` 内、`BlowUpCar` 之后执行）：
  - `CWorld::TriggerExplosion(pos, 20, 300, player, false)` 只做小范围冲量/连锁/道具破坏，不再用 100 m 级别的 stock 爆炸扫全城；
  - **ped/玩家半径 100 m**：100 m 内所有 ped（跳过车内）追加 **固定 5000 原始伤害**（玩家 0.33 系数照常生效）；
  - **载具半径 40 m**：只有爆心 40 m 内的载具吃 **固定 5000 原始伤害**；初始打最近 8 辆，之后每个 250 ms 燃烧 tick 再打最近 2 辆，避免交通车连环爆炸卡死；
  - **视觉半径 200 m**：中心 `EXPLOSION_HELI2` + 火球 + 黑烟；200 m 内持续 15 s 的烟雾/火球粒子；
  - **真实火焰/二次爆炸限制在 40 m**：`gFireManager.StartFire` 与 `EXPLOSION_ROCKET` 只在 40 m 内随机落点；40 m 外只有烟雾/火球，不会点燃/引爆远处交通；
  - `TheCamera.CamShake(1.0)`；
- **15 s 燃烧场**：`CDrone::UpdateBurn` 每 250 ms 生成黑烟、每 500 ms 生成真实火焰、每 1 s 生成一次 `EXPLOSION_ROCKET`，持续 `DRONE_BURN_DURATION_MS = 15000`；
- **HUD 倒计时**：`CDrone::Update` 用预计算的 `m_aTimeToEnd` 时间表算出最近一发剩余秒数；`CHud::Draw` 末尾调用 `CDrone::DrawHud()`，在屏幕正下方绘制中文“**无人机来袭倒计时：x秒**”；
  - 游戏自带 `font1/font2` 只有 ASCII，`gta_cn.asi` 是 32 位原版专用，不能给 x64 reVC 提供中文字模；
  - 因此用 Windows GDI（`Microsoft YaHei`/`SimHei`）在**游戏逻辑帧**把整句渲染到 512×64 RGBA 的 `RwImage`，再 `RwRasterSetFromImage` 上传为 `RwTexture`；每秒秒数变化时重绘一次，`DrawHud` 只画缓存纹理；
  - 白色字 + 纯黑描边；文本位置 `SCREEN_HEIGHT - h - SCREEN_SCALE_Y(36)`，水平居中；无进行中打击时自动隐藏；
- **碎片落点（v2.7）**：`CPlane::BlowUpCar` 产生 Voronoi 碎片后，`CDrone::OnDroneImpact` 调用 `CFragmentDebris::EmbedAtTarget(impactPos, impactNormal)`：
  - **50%** 碎片吸附到目标表面：沿撞击法线的切平面、以爆心为圆心 6 m 内随机散布，速度/自转清零，`settled=true`，寿命 15 s；贴墙时法线取相机射线命中的 `CColPoint.normal`，贴地时取 `(0,0,1)`；
  - 吸附碎片保留客机原涂装，**不再使用橙色烧灼着色**（v2.6 的 `FRAGMENT_FX_BURN` 已删除，避免整片碎片变红）；其中前 **12** 块使用 `FRAGMENT_FX_FIRE` 持续喷火焰粒子，避免粒子池爆量；
  - 剩下 **50%** 保持弹道并恢复地面反弹：丢弃原 333 m/s 的机体速度，改为受控抛撒（水平 0.06–0.22 单位/帧 ≈ 3–11 m/s、向上 0.06–0.25 单位/帧 ≈ 3–12.5 m/s、自转 ×0.5）；落地沿用 `CFragmentDebris::Update` 的 0.25 恢复系数与 0.7 水平阻尼，能看见弹跳而不至于飞上天；
- **v2.6 卡死修复**：无人机撞击时 `CPlane::BlowUpCar` 使用 `m_bDroneBlowup` 减载分支——燃油云 scale 2.0→1.0、抛洒碎片 36→18、Voronoi 片数 280→120；吸附燃烧块 24→12；燃烧场 tick 250→500 ms（30 tick / 15 s，烟 30、火 15、二次爆炸 7），并把 `detonate begin / blast done / embed done / burn tick / burn end` 全部写入 `reVC-drone.log`；自动测试 `IsHungAppWindow=0` 验证不再未响应。
- 音效：客机模型为 `MI_AIRTRAIN`，`cAudioManager::ProcessPlane` 对 `m_bDroneStrike` 走 `ProcessDroneJumbo`：`SFX_JUMBO_DIST_FLY` 使用 3D 强度 12000 m（原版 440 m），8 km 外即可听见，随距离接近增大；
- 清理：客机先被玩家击落时不再追加爆炸，只等正常残骸流程；`CDrone::Update` 在引爆 60 s 后删除残骸；调试菜单 `Drone → Cancel all strikes` 可立即删除全部在飞客机；`CDrone::Shutdown` 在武器系统关闭时删除全部客机；
- 诊断：`reVC-drone.log` 记录 launch/姿态（每 2 s 的 fwd/bank/速度）/impact/BlowUpCar/爆炸参数/燃烧 tick/残骸清理；`REVC_DRONE_AUTOTEST=1` 在进入游戏 6 s 后自动对玩家位置打一发，`REVC_DRONE_AUTOTEST_TARGET=x,y,z` 可指定固定测试目标；
- 调试菜单（Ctrl+M）：`Weapons → Give drone`（预加载 `MI_CAMERA`、给 10 发并切换）、`Drone → Strike at crosshair`（无需持有武器，用当前视角标记并呼叫）、`Drone → Cancel all strikes`。

### 参数

| 参数 | 数值 |
|------|------|
| 武器伤害/弹药 | 0 / 10（射击间隔 1000 ms） |
| 标记射线长度 | 8000 m（武器 `m_fRange` 5000，代码取大值；含模型射线兜底） |
| 生成距离 / 高度 | 以标记点为圆心随机方位，水平 2.2–4.3 km / z = 5000 m |
| 俯角 | **60–90° 随机**（与水平面夹角；θ=90° 为垂直俯冲） |
| 俯冲水平偏移 / 长度 | `H/tanθ` / `H/sinθ`（H=5000−target.z；约 0–2.9 km / 5.0–5.8 km） |
| 巡航长度 | 约 1.5–2.2 km（由 10 秒总航程反算） |
| 飞行速度 | 2400 km/h 起步（800×3），末端 3600 km/h（1200×3，1000 m/s） |
| 飞行时间 / 总航程 | **固定 10.0 s** / 约 7196 m（3× 速度表积分） |
| HUD | 屏幕正下方“无人机来袭倒计时：x秒”，GDI 中文纹理 |
| 碎片落点 | 50% 吸附目标表面（原涂装，12 块喷火），50% 受控抛撒并落地反弹 |
| 撞击判距 | 45 m / 地面 +3 m / LOS 命中 / 路径走完 |
| 客机耐久/碎片 | 1000 HP / `m_fImpactEnergy = 1.0`（客机 Voronoi 160–280 片） |
| 额外伤害 | ped/玩家 100 m 内固定 5000；载具 40 m 内固定 5000，8 辆立即 + 2 辆/250 ms |
| 视觉爆炸半径 | 200 m（烟雾/火球） |
| 真实火焰/二次爆炸 | 40 m 内，持续 15 s |
| 客机残骸清理 | 引爆后 60 s |

## §8.6 相机拍照白闪关闭

相关：`src/weapons/Weapon.cpp`（`CWeapon::TakePhotograph`）。

- 删除 `CSpecialFX::bSnapShotActive = true;` 与 `CSpecialFX::SnapShotFrames = 0;`；
- `CStats::PhotosTaken++`、`bPhotographHasBeenTaken` 与 ped 的 `bHasBeenPhotographed` 标记全部保留，拍照任务判定不受影响；
- 原因：相机同时作为无人机标记器，按下开火时全屏白色快照闪光会遮住屏幕中心，无法确认标记点；关闭后拍照只有音效与统计，不再有白闪。

---

## §9 已知风险与未验证项

1. **未实机测试**：没有启动游戏。编译通过只说明代码可构建，不证明 5 架直升机、阿帕奇机动/投弹行为、10 辆坦克、随机军警武器、玩家受击不打断/不倒地以及帧率符合预期。
2. **10 辆坦克是 traffic 配额制**：`ChoosePoliceCarModel` 只在警察刷车时被调用；若环境车辆上限被占满或玩家在无路区域，实际坦克数可能低于 10。需要专用投放器的话要另做。
3. **性能未知**：5 架警用直升机 + 阿帕奇 + 10 辆犀牛同屏的帧率没有测量；导弹改为 0.5 s 单发后，同屏最多约 12 枚火箭，加上投弹会更吃弹道槽和粒子。已做的节流见 §3.6，但无法替代实测。
4. **导弹预算与发射失败**：`FireApacheRocket` 在 `AddProjectile` 失败（模型未加载/槽位全满）时静默返回，而调用方仍扣 1 枚。极端情况下会少几枚可用导弹；打空 10 s 后会补满，影响有限。
5. **阿帕奇补刷位置**：生成点只检查地图矩形边界，不检查该点是否在建筑内部/水下；若卡住，依赖 8 帧一次的避障探测拉升，没有传送兜底。
6. **投弹自伤**：载具投掷物的爆炸半径为 20 m（`HUNTER_DROP_EFFECT_RADIUS`）。急停后悬停高度通常 ≥ 地面 +24 m，且炸弹继承前飞速度会落在机腹前方；但低空投弹仍存在炸到自己的可能，实测时需要观察阿帕奇是否被自己的炸弹击伤。
7. **旧弹道魔改仍在**：§1.3 列出的 120 s 引信、Hunter 火箭扫掠、MISSILE 追踪等属于既有改动，本次只补记录，没有删改。若之后要回归原版，需按该清单逐项评估。
8. **`ProjectileInfo.cpp` 仍为 GBK**：文件里还有乱码中文注释，不属于本次改动范围；后续若要改该文件，建议先转 UTF-8，避免编码混用。
9. **随机军警武器**：武器模型由 `GiveDelayedWeapon` 按需流式加载，模型未就绪时警察会短暂保持警棍/空手再拔枪；命中率仍是当前工程的 100，随机到狙击枪或 M60 时杀伤力会明显偏高。武器池不含火箭筒/火焰喷射器/加特林/投掷物。
10. **玩家受击反馈被刻意移除**：玩家中弹/爆炸时不再播放受击动画、不再倒地，只扣血甲；这会让被击中的视觉反馈变弱，是本次需求的结果。NPC 仍保留原版受击/倒地反应。
11. **池满防护未实机验证**：§8.1 的判空修复已编译通过，但「大量 NPC 场景长时间运行不闪退」需要实测确认；修复后的表现是生成降级（少刷实体），不是提高池上限。若仍出现新崩溃栈，需要按新转储继续定位。
12. **直升机解体碎片共享全局池**：`CFragmentDebris::Shatter` 会先清空现有碎片（包括客机解体残骸），并受 `MAX_FRAGMENTS=384` 与低帧率自动降级限制；阿帕奇（100 块）、警用直升机（50 块）、客机/玩家 Hunter 同时解体会互相顶替，极端情况下只保留最后一批碎片。
13. **直升机击落流程为全新逻辑**：3 s 引信、冒烟/着火、触地提前引爆、警用 50 块碎片均为本次改动，未实机验证；若警用直升机在低空被击落，触地检测可能早于 3 s 触发，此时会在地面解体而不是空中解体。
14. **AI 坦克炮弹为实体而非 hitscan**：炮弹沿用 `CProjectile` 物理，4.0 单位/帧由 `CTimer::GetTimeStep()` 归一化，理论恒速 200 m/s；但极高速下可能在一帧内穿过薄墙，最终依靠 LOS 扫掠检测在穿透点后方爆炸。近距离（< 20 m）射击时炮弹爆炸也会伤到坦克自身，未做最小射程限制。若实测出现穿墙或打不中静止玩家，需要改为纯扫掠命中判定。
15. **6 星炮击未实机验证**：50 m/s 下稳态约 40 枚 `CProjectile` 同时在空中（2 发/秒 × 20 s 缓降），每枚 150 ms 一串阿帕奇同款 `ROCKET_SMOKE`（存活约 0.9 s）+ 落地黑烟（约 2 次爆炸/秒），粒子压力约为旧 20 m/s 版本的四成；对象池（NUMOBJECTS=460）仍有余量。需要实测帧率与观感；若太卡，优先降低投放频率（500 ms → 800–1000 ms）或缩小烟迹尺寸。
16. **炮击首轮落地延迟约 20 s**：1000 m 高度 + 50 m/s 缓降，第一批炮弹要在开火约 20 s 后才落地；开火后的前 20 s 只能看到弹体和烟迹、看不到爆炸，这是按需求把弹速定为 50 m/s 的直接结果。
17. **炮击落点高度是生成时预计算**：生成后不再做碰撞/地面复检，若炮弹落到移动车辆、动态物体或生成后新建的建筑顶上，会穿透并按生成时的静态地面高度爆炸；水面落点按水面高度爆炸。`EXPLOSION_ROCKET` 同时占用 48 个爆炸槽，极端情况下（同帧多枚落地）可能有个别爆炸被丢弃。
18. **阿帕奇机炮不走 `FireInstantHit`**：本机没有 ped 司机，`DoBulletImpact` 的 Ped 伤害分支要求 `shooter->IsPed()`，所以伤害仍由 `FireOneInstantHitRound` 给出，minigun 弹着特效由我们在同一射线命中点上手动补粒子；两条射线方向相同，只有目标在两次检测之间移动时才可能出现 1 帧的点位差异。
19. **导弹成对发射**：每轮从两侧发射管各出 1 枚，弹量仍按 1 扣，因此 24 "枚"预算实际最多可打出 48 发弹体；若觉得过密，把预算改为 12 或每轮只发射一侧即可。
20. **蓝圈炸弹未实机验证**：球体扩张/收缩、伤害节奏、HUD 文本与渲染观感均只通过编译验证，未进游戏确认。
21. **蓝圈球心取引爆点**：若手雷在斜坡、载具顶或空中引爆，球心会随之悬空/入地；伤害按几何 3D 球判定，地下与高空目标同样可能被覆盖，未做地面投影。
22. **蓝圈伤害已统一为 100 HP/s**：`DamageZone` 会按玩家 0.33 / NPC `m_defendWeakness` 反算传入 `InflictDamage` 的数值，因此每个目标每秒实际掉 100 HP；有甲单位先由护甲吸收，实际掉血会略慢。该效果极强（普通 ped 约 1 s 死亡），属于按需求调整。
23. **球体数量已改为无上限**：动态数组按并发峰值扩容，不再替换旧球；但同屏球数越多，每 250 ms 的全 ped 池遍历与渲染开销越大，大量球体同屏的帧率尚未实测。
24. **蓝圈修复未实机验证**：20:42 版本的闪退栈已定位并修复，投掷武器模型移除与动态球体数组只通过编译验证，需要重新进游戏确认「不闪退 / 炸弹脱手 / 第 5 个及以后球体同时存在」。
25. **武器枚举尾部数值变化**：`WEAPONTYPE_HEALTH/ARMOUR/...` 由 37 起整体 +1，工程内已全部按枚举比较，编译通过；若有外部脚本/存档按硬编码数值 37 引用伤害类型需注意。
26. **炮击改为仅调试菜单触发**：不再自动开火；`Fire barrage now` 启动的一轮仍会每 500 ms 投放，50 m/s 下稳态约 40 枚炮弹在空中；调试模式的帧率/对象池/粒子池表现未实测，异常时优先调低投放频率。
27. **无人机城市密集场景未由用户复测**：自动测试已跑通 v2.8 的 10 秒 / 3× 速度 / 60–90° 随机俯角飞行、姿态回读、客机解体、8 辆立即 + 2 辆/250 ms 分批伤害、15 s 燃烧场与残骸清理；但“城市 100 m 内约 100 辆车”的真实密集场景需要用户实机确认不再卡死。失败时先看 `reVC-drone.log` 最后一条阶段日志。
28. **城市卡死的直接原因**：上一版把 200 m 内全部载具同帧打 5000，实测 99 辆车同时爆炸，主线程卡死（窗口显示“未响应”），截图中的远距离交通爆炸即连锁现象。v2.4 改为 **载具伤害 40 m、ped/玩家 100 m、200 m 仅烟雾视觉、真实火焰/二次爆炸 40 m、载具分批 8+2/250 ms**；这一修复尚未在用户的城市场景复测。
29. **无人机额外爆炸极度致命**：ped/玩家在 100 m 内固定 5000 原始伤害（玩家实际扣血约 1650），载具在 40 m 内固定 5000；40–100 m 的交通车只受视觉烟雾影响，不再被 5000 伤害或真实火焰点燃。
30. **客机音效强度为自定义值**：`ProcessDroneJumbo` 用 12000 m 的 3D 强度播放 `SFX_JUMBO_DIST_FLY`，8 km 外即可听见；v2.8 生成距离 2.2–4.3 km、速度 3×，10 秒内从远到近，音量变化更急促，若太吵可降低强度或改回 440 m 原版行为。
31. **客机残骸为 60 s 定时清理**：`CDrone::Update` 在引爆 60 s 后 `CWorld::Remove + delete` 客机残骸；若残骸在 60 s 内仍在下坠/燃烧，会被提前删除；`CDrone::Shutdown` 会删除所有在飞客机，存档/读档不会保留进行中的打击。
32. **DRONE 与 CAMERA 共用 292 号模型**：`LoadWeaponData` 已跳过 DRONE 的 `SetWeaponInfo`，避免相机拾取被改写；但两者都在武器槽 9，拾取/给予无人机时会替换当前槽位里的相机，属于槽位规则而非 bug。
33. **相机白闪关闭影响所有拍照**：包括任务脚本拍照；拍照统计与 ped 标记不受影响。如果后续需要“任务拍照保留白闪、无人机标记不闪光”，要把开关下放到武器类型而不是继续关闭 `TakePhotograph`。
34. **无人机客机不做航线补刷/存档序列化**：`m_bDroneStrike`/`m_bDroneImpact` 是运行期字段，不进入存档；读档后不会恢复在飞客机，也不会留下悬空指针（`RegisterReference` 在实体销毁时置空）。
35. **武器/伤害枚举尾部再 +1**：`WEAPONTYPE_HEALTH` 由 38 起变为 39 起；工程内全部按枚举比较，编译通过；若有外部脚本/存档按硬编码 38 引用伤害类型需注意（与上一轮加入 BLUEBOMB 时的同类风险一致）。
36. **爆炸/解体执行阶段已改到 `CPlane::ProcessControl`**：`BlowUpCar` 与额外爆炸不再从武器更新阶段直接调用，而是等 `CWorld::Process` 处理该机体时执行；如果后续把 `m_bDroneImpact` 标志清掉（例如外部删除机体）会退化为普通坠机，不再追加 100 m 伤害。
37. **诊断日志会持续增长**：`reVC-drone.log` 按追加写，每发约有 20–40 行姿态/爆炸/燃烧记录；`REVC_DRONE_AUTOTEST` 仅用于自动复现，正常游玩不设置环境变量即可。
38. **v2.5 爆炸后“未响应”已复现并减载**：近景 150 m 目标爆炸时，280 Voronoi 碎片 + 24 个燃烧块 + 250 ms 燃烧 tick + 2.0 倍燃油云把主线程拖到未响应（窗口标题显示“未响应”，`reVC-crash.txt` 无新增）。v2.6 把无人机专用 BlowUpCar 减为 120 碎片/18 抛洒碎片/1.0 燃油云、燃烧块 24→12、tick 250→500 ms；自动测试 `IsHungAppWindow=0` 全程通过、30 个 burn tick 完整结束。仍需在城市密集场景用建筑墙面目标复测。
39. **中文 HUD 依赖系统字体**：GDI 优先 `Microsoft YaHei`，回退 `SimHei`；如果目标机器没有中文字体会显示方框，但不会崩溃。当前机器截图已确认“无人机来袭倒计时：x秒”正常渲染。
40. **`CMatrix::SetTranslate` 会重置旋转（v2.7 已修复的坑）**：该函数在写平移前把 right/forward/up 设为 `(1,0,0)/(0,1,0)/(0,0,1)`。手工摆载具矩阵时必须先 `SetTranslate`（或只写 `GetPosition()`）再写基向量，否则姿态被抹平、只剩平移；表现就是 flight 日志 `fwd.z=-1` 但画面机体始终水平。无人机已按此顺序修正，并新增 `rwup/rwat` 回读日志用于以后核对。
41. **航线客机与无人机同型号**：两者都是 `MI_AIRTRAIN`，外观一致。v2.7 修复前无人机渲染始终水平，玩家很容易把航线航班当成无人机；修复后俯冲段机头按 60–90° 朝下，可与平飞的航线航班区分。若实机仍觉得容易混淆，再决定是否给无人机加灯标/涂装或临时隐藏近处航班，届时需单独评估对 7 班航线系统的影响。
42. **v2.8 定时打击的几何取舍**：10 s + 3× 速度 + 60–90° 随机角三个约束下，航程由速度表反算（约 7196 m），生成点改为以**标记点**为圆心、水平 2.2–4.3 km，不再固定玩家外 3 km；若保持 3 km 玩家距离，则不同俯角的航程不同，无法同时固定 10 s。另外 60° 俯冲的水平偏移约 2.9 km，航线上若还有其他建筑，LOS 会先命中它并在那里爆炸，不保证一定落到标记点。
43. **远景模型射线是一次性重活**：`RaycastBuildingModels` 每发扫描 3 层大建筑 + 射线经过的扇区建筑，逐 atomic 球筛、逐三角形求交（预算 40 万）。点选瞬间可能有几毫秒到几十毫秒的卡顿；三角形预算耗尽或该建筑没有可读网格时**直接放弃标记**（不再退回球面点），因此不会出现新的空气墙，但会表现为“这一发没反应”。远端目标若只是特殊 LOD、不在实体/大建筑列表，同样标记失败；看 `mark model-ray` 日志确认。
44. **粒子创建距离是全局修改**：为让 8 km 外特效可见，把 FIREBALL/FIREBALL_SMOKE/CARFLAME/CARFLAME_SMOKE/EXPLOSION_*/HELI_DEBRIS/ROCKET_SMOKE 的 `m_fCreateRange` 统一改成 8500 m，并给无人机自己的火球/烟/焰按相机距离放大（上限 400/360/220）。这会影响全游戏同类粒子：远处（包括非无人机）爆炸/燃烧也开始生成粒子，可能占用粒子池并增加开销。若发现近景粒子被远处抢光或帧率下降，需要改成“仅无人机打击的粒子临时放宽/命中后恢复”。
45. **8 km 边缘仍受远裁剪和雾影响**：标记射线能到 8000 m，但相机远裁剪也是 8000 m，目标贴边时可能被裁剪/雾遮蔽；粒子已放大，但目标正好在 far clip 边界时仍可能整体被裁掉。另模型射线只覆盖建筑（大建筑 + 扇区建筑），不给远处普通物体/地形做兜底。
46. **瞄准镜激光已移除（v3.1）**：`DrawScopeLaser`、HUD 调用与 Im3D 绿线全部删除，瞄准镜只保留原有准星/视野框，不绘制激光。

---

## §10 文件索引

| 文件 | 本次改动 |
|------|----------|
| `src/vehicles/Heli.h` | 5 随机槽 + 阿帕奇槽、`NUM_RANDOM_HELIS`、`HELI_TYPE_APACHE`、攻击航线枚举与状态字段、击落冒烟/着火状态字段与 `StartShotDownCrash` 声明 |
| `src/vehicles/Heli.cpp` | 删除魔改、恢复射击、5 架直升机调度、阿帕奇飞行/机动/机炮/导弹/投弹/补给、Hunter 转子绑定、探照灯数组扩容、渲染空指针检查；击落统一为冒烟/着火/空中爆炸解体（阿帕奇 100 块、警用 50 块，原版两段坠毁代码注释保留）；机炮改由 `vecHunterGunPos` + 机头前向发射并补 minigun 弹着特效；导弹改由 `±vecHunterRocketPos` 两侧发射管成对沿机头前向发射 |
| `src/core/Wanted.cpp` | 警种谓词、`NumOfHelisRequired` 返回 5、最高通缉 `m_MaximumLawEnforcerVehicles=20` / `m_MaxCops=30` |
| `src/control/CarCtrl.cpp` | 犀牛计数到 10 辆 |
| `src/control/CarAI.cpp` | 高等级警察巡航速度 default 分支 |
| `src/vehicles/Automobile.cpp` | 犀牛 5000 HP、防弹、不防爆；§4.3 AI 犀牛炮塔跟踪与每 5 s 开炮 |
| `src/vehicles/Automobile.h` | §4.3 `m_nTankNextShot` 开炮计时字段；导出 `vecHunterRocketPos` 供阿帕奇使用 |
| `src/core/Streaming.cpp` | 军队通缉时预载 `MI_HUNTER` |
| `src/modelinfo/VehicleModelInfo.cpp` | `rearrotor` 转子别名 |
| `src/peds/CopPed.cpp` | 警察/特警/军人/FBI/迈阿密风云按警种随机武器，移除固定加特林与追击切加特林逻辑；特警/军人精度下调到 52/76（散布 +50%） |
| `src/weapons/Weapon.cpp` | 普通子弹/车内扫射/直升机机炮对玩家不再播放受击动画、不再击倒；§6.1 删除霰弹枪把玩家抬高 50 m 的调试代码；§8.3 挂接炮击模块的初始化/更新/关闭；§8.4 挂接 `CBlueBomb` 生命周期并把 BLUEBOMB 加入投掷物分派 |
| `src/weapons/BulletInfo.cpp` | 狙击/飞行子弹对玩家不再播放受击动画 |
| `src/core/World.cpp` | 爆炸对玩家不再强制倒地，伤害与击退保留 |
| `src/weapons/ProjectileInfo.cpp` | §4.3 Rhino 炮弹弹道（200 m/s、无重力/加速、坦克榴弹爆炸）；§1.3 既有弹道行为保留；§8.4 BLUEBOMB 弹道/建体/引信接入与 BLUE 残留删除 |
| `src/weapons/ProjectileInfo.h` | §4.3 `m_bTankShell` 标记字段；§8.4 删除 `blueRadius` 与蓝圈残留字段/声明 |
| `src/render/Hud.cpp` | §8.2 警星图标与 6 星单行布局恢复原版；§8.4 蓝圈炸弹武器 HUD 文本 `BLUE BOMB`；§8.5 无人机武器 HUD 文本 `DRONE`（camera 图标由 292 号模型自动提供） |
| `src/core/Radar.cpp` | §8.2 圆形遮罩、坐标映射、120/350 m 范围、不透明瓦片恢复；移除方形遮罩与 M 键缩放；保留蓝色毒圈环 |
| `src/weapons/Artillery.h` / `Artillery.cpp` | §8.3 炮击：无限火箭模型炮弹、1000 m 高空、100 m 圆域、**50 m/s** 缓降、10 m 爆炸、阿帕奇同款 `ROCKET_SMOKE` 尾迹与落地黑烟；每轮 20 s 持续轰炸、圆心开轮时标记后固定；弹着点真实燃烧；**v2.4 移除自动开火，仅 `Fire barrage now` 触发**；v2.3 弹速 20→50 m/s |
| `src/core/re3.cpp` | §8.3 调试菜单 `Artillery` 分类：立即炮击、附近爆炸测试、设 6 星（v2.4 删除无效的“强制炮击”开关）；§8.4 `Weapons → Give blue bomb`（GBK 字节级插入）；§8.4 修复：给予蓝圈炸弹前预加载 `MI_GRENADE` + `grenade` 动画块；§8.5 `Weapons → Give drone` 与 `Drone → Strike at crosshair / Cancel all strikes`（GBK 字节级插入） |
| `src/peds/PedFight.cpp` | §8.4 修复：投掷武器移除列表补 `WEAPONTYPE_BLUEBOMB`（投掷后炸弹脱手）；开火动画 `BlendAnimation` 返回空时安全退出（GBK 字节级修改） |
| `src/animation/AnimBlendAssocGroup.cpp` | §8.4 修复：`GetAnimation(uint32)` 增加 assocList / numAssociations / 索引范围校验，动画块未加载时返回 `nil`，修复蓝圈炸弹开火闪退 |
| `src/animation/AnimManager.cpp` | §8.4 修复：`CreateAnimAssocGroups` 写动画 flags 前判空，避免动画块缺失时二次解引用（GBK 字节级修改） |
| `build/reVC.vcxproj` | §8.3 加入 `Artillery.cpp` 编译项；§8.4 加入 `BlueBomb.cpp` / `BlueBomb.h` |
| `src/weapons/BlueBomb.h` / `BlueBomb.cpp` | §8.4 新增蓝圈炸弹模块：**动态扩容球体槽位（无数量上限）**、扩张/收缩状态机（50 m/s 扩至 300 m 后立即收缩销毁）、球内 ped 100 HP/s 持续伤害、蓝色半透明球渲染 |
| `src/weapons/WeaponType.h` | §8.4 新增 `WEAPONTYPE_BLUEBOMB`，`WEAPONTYPE_TOTALWEAPONS` / `WEAPONTYPE_HEALTH` 37 → 38；§8.5 新增 `WEAPONTYPE_DRONE`，38 → 39 |
| `src/weapons/WeaponInfo.h` / `WeaponInfo.cpp` | §8.4 名称/装填/弹量数组扩展到 38；删除 `CGrenadeBlueZone` 与 `ms_BlueZone` 残留；BLUEBOMB 跳过 `SetWeaponInfo` 以保留手雷拾取 |
| `data/weapon.dat` | §8.4 新增 `BlueBomb` 行（手雷模型 270、slot 2、2 s 引信、flags 2424） |
| `src/core/main.cpp` | §8.4 在 `RenderEffects` 末尾调用 `CBlueBomb::Render()`（主路径 + NEW_RENDERER 路径） |
| `src/render/Renderer.h` / `Renderer.cpp` | §8.4 删除 `ms_BlueZone` 静态与每帧 32 次渲染循环、`RenderBlueCubeAbovePlayer` 定义/声明及蓝色调试注释 |
| `src/peds/Population.cpp` | §8.1 池满判空：`AddPed` 全分支、`AddPedInCar`、`AddDeadPedInFrontOfCar`、`AddToPopulation` |
| `src/vehicles/Vehicle.cpp` | §8.1 司机/乘客判空；C4312 强转修正 |
| `src/control/RoadBlocks.cpp` | §8.1 路障警员/车辆/护栏判空 |
| `src/control/SetPieces.cpp` | §8.1 警车/警员生成判空 |
| `src/control/CarCtrl.cpp` | §8.1 环境车/应急车创建判空 |
| `src/control/CarAI.cpp` | §8.1 迈阿密风云卧底司机/乘客判空 |
| `src/vehicles/CarGen.cpp` | §8.1 停车生成器创建判空（保留原 GBK 编码） |
| `src/control/Garages.cpp` | §8.1 `RestoreCar` 创建判空 |
| `src/control/Script.cpp` / `Script2.cpp` / `Script4.cpp` / `Script7.cpp` | §8.1 脚本建人/建车/音频对象判空 |
| `src/control/BeachNightlife.cpp` | §8.1 路边停车生成判空 |
| `src/core/Ropes.cpp` | §8.1 绳索 SWAT 生成判空 |
| `src/weapons/Drone.h` / `Drone.cpp` | §8.5 无人机打击模块：相机屏幕中心射线标记（**8000 m**，碰撞失败后 `RaycastBuildingModels` 对建筑模型做三角形求交，模型标记的打击跳过碰撞/地面/45 m 半径）、以标记点为圆心的定时航线（**10.0 s**，总航程约 7196 m）、5000 m 高度、**2400→3600 km/h（×3）**、**60–90° 随机俯角**、客机爆炸流程 + 100 m/5000 伤害 + 200 m 视觉 + 15 s 燃烧场、8+2/500 ms 分批车辆伤害、60 s 残骸清理、GDI 中文倒计时 HUD（v3.1 已移除瞄准镜绿色激光）、`reVC-drone.log`（`mark model-ray`/`launch farMark`/`blast fxScale`/`att rwup`）与自动测试/跟拍相机钩子；`Initialise` 把 10 种粒子创建距离扩到 **8500 m**，远景火球/烟/焰按相机距离放大；**先 `SetTranslate` 再写基向量** |
| `src/vehicles/Plane.h` / `Plane.cpp` | §8.5 `m_bDroneStrike` / `m_bDroneImpact` / `m_bDroneBlowup` 字段；`ProcessControl` 在无人机撞击帧执行 `BlowUpCar` + 额外爆炸，然后对无人机分支直接返回；无人机 `BlowUpCar` 使用减载燃油云/碎片数 |
| `src/vehicles/PlaneFracture.h` / `PlaneFracture.cpp` | §8.5 `EmbedAtTarget`：50% 碎片吸附目标表面、速度清零、原涂装 + 12 块喷火；50% 受控抛撒（3–11 m/s 水平 / 3–12.5 m/s 向上）并沿用地面反弹；删除 `FRAGMENT_FX_BURN` 与 `DrawFragmentRange` 的橙色染色 |
| `src/render/Hud.cpp` | §8.5 `CHud::Draw` 末尾调用 `CDrone::DrawHud()`，屏幕正下方中文倒计时 |
| `src/audio/AudioLogic.cpp` / `AudioManager.h` | §8.5 `ProcessDroneJumbo`：无人机客机使用 12000 m 3D 强度的 `SFX_JUMBO_DIST_FLY`，8 km 外可听见 |
| `src/weapons/Weapon.cpp` | §8.5 `WEAPONTYPE_DRONE` 开火分支接入 `CDrone::Designate`、生命周期迭代 `CDrone::Update`、初始化/关闭；§8.6 删除拍照白闪 |
| `src/peds/PlayerPed.cpp` | §8.5 把 `WEAPONTYPE_DRONE` 与 CAMERA 一样加入 MODE_CAMERA / 1st-person 分支 |
| `src/weapons/WeaponInfo.h` / `WeaponInfo.cpp` | §8.5 名称/装填/弹量数组扩展到 39；DRONE 跳过 `SetWeaponInfo` 以保留相机模型；DRONE 射击间隔固定 1000 ms |
| `src/weapons/WeaponEffects.cpp` | §8.5 准星尺寸表补 BLUEBOMB / DRONE 两项 0.0 |
| `data/weapon.dat` | §8.5 新增 `Drone` 行（相机模型 292、CAMERA fire type、slot 9、10 发、flags 0x100） |
| `build/reVC.vcxproj` | §8.5 加入 `Drone.cpp` / `Drone.h` 编译项 |
