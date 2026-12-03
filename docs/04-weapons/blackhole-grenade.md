# BLACK HOLE 黑洞手雷武器

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 交付：`reVC-HunterTest.exe` md5 `18c93cd2cde61d860e409e04d528890d`
> 官方 `reVC.exe` 未改动：md5 `e59b548a60ef9e0d1ff834f497961c84`
> 日期：2026-11-13

## §0 TLDR

新增 `WEAPONTYPE_BLACKHOLE`（武器名 `BlackHole`，HUD 文本 `BLACK HOLE`，模型复用手雷 270）。
扔出的手雷在引信到期时不爆炸，而是在落点开一个 **直径 3 m** 的黑洞：悬停在地面上方、
持续吸入 **9 m（3d）** 内的 NPC 与车辆并销毁、存活 **10 秒**。同一场景可以有任意多个黑洞，
它们之间互相施加 `G/r²` 引力、插入时带切向速度，因此会自动绕公共质心转起来；
两个黑洞相碰时按**体积守恒**合并成更大的洞（半径 `r = 1.5·∛m`）。

需求与实现对照：

| 需求 | 实现 | 参数 |
|------|------|------|
| 手雷模型 | `MI_GRENADE`（270），`weapon.dat` 槽位 2 | 完全复用手雷的投掷/引信链路 |
| 直径 d = 3 m | `BLACKHOLE_DIAMETER = 3.0`，半径 1.5 | 合并后按质量开立方增长 |
| 3d 内固定拉力吸入 | 逐帧"最近洞唯一认领"，每帧沿径向推进定速 | `PULL_RADIUS = 9.0`、`PULL_SPEED = 12 m/s` |
| 吸入即销毁 | ped 1.1 m / 车辆 2.2 m 内吞掉并 `CWorld::Remove + delete` | 车辆先给乘员打销毁标记 |
| 存在 10 秒 | `m_fLifeLeft` 倒计时，归零后槽位回收 | `LIFETIME = 10.0` |
| 无限黑洞 | 2 倍扩容的动态数组池 + 空闲槽复用 | 初始 8，无上限 |
| 组成多星系统并旋转 | 插入时给圆轨道切向速度，成对牛顿引力 | `G = 600`、`ORBIT_FACTOR = 0.98` |
| 两洞碰撞变大 | 距离 < r₁+r₂ 即合并，质量相加 | 两洞 → `r = 1.89`（1.5·∛2） |

## §1 设计参数

`src/weapons/BlackHole.cpp` 顶部集中定义，改数值不需要翻代码：

| 常量 | 值 | 含义 |
|------|-----|------|
| `BLACKHOLE_DIAMETER` | 3.0 | 视界直径 d |
| `BLACKHOLE_BASE_RADIUS` | 1.5 | d/2 |
| `BLACKHOLE_LIFETIME` | 10.0 s | 存活时间 |
| `BLACKHOLE_PULL_RADIUS` | 9.0 m | 3d 吸入半径 |
| `BLACKHOLE_PULL_SPEED` | 12.0 m/s | 固定拉力（与距离无关） |
| `BLACKHOLE_SWALLOW_PED` | 1.1 m | NPC 被吞的距离 |
| `BLACKHOLE_SWALLOW_VEHICLE` | 2.2 m | 车辆被吞的距离 |
| `BLACKHOLE_HOVER_CLEARANCE` | 0.6 m | 球底离地间隙 |
| `BLACKHOLE_GRAVITY` | 600 | 洞间引力常数 |
| `BLACKHOLE_GRAVITY_SOFTENING` | 1.0 | r² 软化项，防近距离爆冲 |
| `BLACKHOLE_MAX_ACCEL` / `MAX_SPEED` | 60 / 30 | 加速度、速度上限 |
| `BLACKHOLE_ORBIT_FACTOR` | 0.98 | <1 让轨道缓慢内旋，最终合并 |
| `BLACKHOLE_HOVER_STIFF` / `DAMP` | 6 / 3 | 悬停弹簧刚度、阻尼 |
| `BLACKHOLE_MERGE_FLASH` | 0.4 s | 合并闪光时长 |

## §2 实现

### 2.1 武器接线

沿用 `docs/04-weapons/drone-rain.md` 的接线模板，但选 **`PROJECTILE` + 手雷模型**而不是 `CAMERA`：
相机类武器会引入相机模式、动画槽位和举枪姿势的副作用，而手雷链路（投掷 → 引信 → 到期处理）
本身已经有一个"不爆炸"的先例 `CBlueBomb`，改动面最小。

| 文件 | 改动 |
|------|------|
| `src/weapons/WeaponType.h` | 新增 `WEAPONTYPE_BLACKHOLE`；`WEAPONTYPE_TOTALWEAPONS = WEAPONTYPE_HEALTH = 42` |
| `src/weapons/WeaponInfo.cpp` | 名称表 `BlackHole`、重载/最大弹药数组各补一项、射速 700 ms；`SetWeaponInfo` 对 BLACKHOLE 跳过（否则拾取手雷时会把配置改回手雷的） |
| `data/weapon.dat` | 新增 `BlackHole PROJECTILE ... 270 ... 2` 行（模型 270 = grenade，槽位 2，弹药 9999） |
| `src/weapons/Weapon.cpp` | 投掷分支加入 `WEAPONTYPE_BLACKHOLE`；初始化/关闭/更新三处挂 `CBlackHole` |
| `src/weapons/ProjectileInfo.cpp` | 预加载 `MI_GRENADE`、弹道参数同手雷（2 s 引信、弹性 0.5）、`RemoveProjectile` / `RemoveNotAdd` 改调 `CBlackHole::Spawn()` |
| `src/peds/PedFight.cpp` | 投掷后 `RemoveWeaponModel` 列表加入 BLACKHOLE（否则炸弹"脱不了手"） |
| `src/render/Hud.cpp` | 武器名紫色 `BLACK HOLE`；`CHud::Draw` 追加 `CBlackHole::DrawHud()` |
| `src/core/main.cpp` | 两条 `RenderEffects` 路径（新旧渲染器）都在 `CBlueBomb::Render()` 之后调 `CBlackHole::Render()` |
| `src/core/re3.cpp` | 调试菜单：`Weapons → Give black hole`；`Black hole → Spawn at crosshair / cluster of 3 / cluster of 6 / Merge test / Clear all` |
| `build/reVC.vcxproj` | 加入 `BlackHole.h` / `BlackHole.cpp` |

### 2.2 黑洞池（"无限"的实现）

`ms_pHoles` 是动态数组：`ReserveHoles()` 按 2 倍扩容并搬运，`FindFreeSlot()` 优先复用
`m_bActive == false` 的槽位，没有空闲槽才追加。`ms_nNumHoles` 是**已分配槽数**而不是存活数，
所以 10 秒到期和合并都不释放内存，只是把槽位标记为空——反复扔不会产生碎片。

### 2.3 引力与轨道

成对计算 `1/r²` 加速度，`delta.z *= 0.35` 把系统压扁成盘状（"悬停在地面上方的多星系统"，
而不是一球洞）：

```
a = G / (r² + ε)        上限 BLACKHOLE_MAX_ACCEL
v_i += a · m_j · dt     v_j -= a · m_i · dt
```

新洞插进已有系统时给**切向速度**，否则一堆洞只会互相砸在一起。关键是分配方式——
圆轨道的**相对速度**是 `v_rel = √(G(M+m)/r)`，必须按质量反比拆给双方：

```
v_rel = √(G·(M+m)/r) · ORBIT_FACTOR
v_new = v_rel · M/(M+m)          ← 新洞
Δv_old = v_rel · m/(M+m)         ← 老洞反向平移，质心守恒
```

`ORBIT_FACTOR = 0.98` 让轨道略低于圆速度，系统慢慢内旋，最后自然撞在一起合并——
正好接上"两个黑洞碰撞会生成更大的黑洞"这条需求。

### 2.4 悬停

每帧探地（`CWorld::FindGroundZFor3DCoord`）+ 水面兜底（`CWaterLevel::GetWaterLevel`），
目标高度 `groundZ + radius + 0.6`，用刚度/阻尼弹簧逼近，并硬夹一个
`z ≥ groundZ + radius` 的地板。合并变大的洞会自动浮得更高。

### 2.5 吸入与销毁

遍历 `CPools::GetPedPool()` / `GetVehiclePool()`，对每个实体找**最近的活洞**：

- 距离 > `PULL_RADIUS` 不管；== —— 距离在 9 m 内就以 `PULL_SPEED·dt` 沿径向平移，
  用 `CWorld::Remove` → `SetPosition` → `UpdateRwFrame` → `CWorld::Add` 三件套避免卡碰撞。
- "最近洞唯一认领"是刻意的：多洞叠加会把实体来回撕，只有一个洞能拉它。
- 进入吞噬阈值后：ped 用 `FlagToDestroyWhenNextProcessed()`（下一帧由池自己删，最安全）；
  车辆先把乘员全部打上销毁标记，再 `CWorld::Remove` + `RemoveReferencesToDeletedObject` + `delete`。
- 三类实体被跳过：玩家本人（`ped == FindPlayerPed()`）、坐着的人（`InVehicle()`，
  由车辆带着走，否则会双倍速度和"车没了人还在座上"）、死的和已从世界移除的。

### 2.6 合并

距离小于两半径之和就合并：质量相加、位置按质量加权、`m_fRadius = 1.5·∛总质量`，
存活时间取两者较大值并触发 `m_fFlash` 闪光，被吞掉的一方标记为空。

### 2.7 渲染

Im3D 立即模式，逐洞两趟：

1. **视界**：10 环 × 16 段的纯黑球（`RGBA(0,0,0,255)`），
   `ZWRITE` 打开、`CULLMODE` 关掉（从内部看也要是黑的）。
2. **吸积环**：48 段四边形环，内圈暖白 `(255,232,200,200)` → 外圈紫 `(96,44,208,0)`，
   `SRCBLEND=SRCALPHA / DESTBLEND=ONE` 加性混合、关 `ZWRITE`。
   环**建在相机平面**上（用相机的 `right`/`up` 张成），所以从任何角度都读得出来；
   三条亮弧随 `m_fSpin` 旋转，这就是"在转"的视觉来源。

`Render()` 进来先 `RwRenderStateGet` 抓一遍 9 个状态、结束再原样还原，
避免污染后面的 pass（这条是从 `docs/01-rendering/toon-characters.md` §3.1 学来的）。

### 2.8 HUD

`DrawHud()` 复用 `CDrone::CreateCountdownTexture` / `DrawCountdownTexture`：
文本 `黑洞 %d 个  剩余 %d 秒`。贴图**只在数字变化时重建**（GDI 往返很贵），但**每帧都画**。
存活数为 0 时同时清掉缓存并直接 return。

## §3 自动验收

黑洞的物理和渲染都跑在既有的 `-watertest` 截图链路上，不需要手工操作：

```bash
# 三洞多星系统
REVC_BLACKHOLE_AUTOTEST=1 REVC_WATERTEST_POS="470,-1600,13" \
REVC_WATERTEST_HOUR=12 REVC_WATERTEST_WEATHER=extra REVC_WATERTEST_PITCH=-10 \
python build/run_watertest.py

# 合并测试（两洞相距 2 m）
REVC_BLACKHOLE_AUTOTEST=2 ... python build/run_watertest.py
```

`AUTOTEST` 在**首次 `Update()` 之后 2500 ms** 触发——读档和相机传送都发生在头 4 秒，
太早生成会把洞锚在旧存档点（见 §4 第 2 条）。

### 3.1 三洞系统

```
cluster count=3 centre=(477.5 -1625.4 10.2) groundZ=8.1 found=1
spawn n=1 pos=(483.2 -1623.7 10.2) vel=(0.00 0.00)
spawn n=2 pos=(476.1 -1631.3 10.2) vel=(3.81 -3.63)
spawn n=3 pos=(473.1 -1621.3 10.2) vel=(-6.38 -6.69)
merge mass=2.00 radius=1.89 pos=(483.3 -1628.9 9.3) n=2
expire swallowedPeds=0 swallowedVehicles=0
expire swallowedPeds=0 swallowedVehicles=0
```

- 第 2、3 个 spawn 带切向速度（`|v| = 5.3 / 9.2 m/s`），说明插入走的是轨道分支；
- 约 3 秒后两洞靠拢合并成 `mass=2.00 radius=1.89`，剩下两个洞各自到期；
- 悬停实测：`ground=11.8 → z=13.7`，正好是 `11.8 + 1.5 + 0.6`。

### 3.2 合并

```
spawn n=1 pos=(473.1 -1614.2 12.2)
spawn n=2 pos=(475.0 -1613.6 12.2)
merge test: two holes 2 m apart
merge mass=2.00 radius=1.89 pos=(474.1 -1613.9 12.2) n=1
```

两个 3 m 的洞立刻并成一个 **3.78 m** 的洞（1.89·2），体积守恒（`2·1.5³ = 1.89³`）。

### 3.3 画面

用 `build/find_dark_blobs.py` 扫描截图里的纯黑连通块做客观判据（阈值 RGB < 12）：

| 帧 | 黑块 bbox | 结论 |
|----|-----------|------|
| 合并后 5 s | `(712,328)-(886,496)` 175×169 | 一颗大黑洞，带完整亮环 |
| 三洞 3 s | `(583,372)-(678,465)` 96×94 + `(770,374)-(815,425)` 46×52 | 主洞 + 第二颗（下半被沙丘挡住） |
| 三洞 8 s | `(712,327)-(886,495)` 175×169 | 已合并成一颗大洞，比单洞大一倍 |

肉眼看：黑球是纯黑不透明的，外面一圈暖白→淡紫的光环，HUD 显示
`黑洞 N 个  剩余 S 秒`（截图见 `_final_merge_05s.png`、`_final_cluster_05s.png`）。

### 3.4 吸入实测

在默认存档点（Prawn Island，路口有行人）跑同一套自动测试：

```
expire swallowedPeds=13 swallowedVehicles=0
expire swallowedPeds=1 swallowedVehicles=0
```

沙滩点位是 0——那里本来就没有 NPC，不是吸入失效。

## §4 踩的坑

1. **`Edit` 会把整个源文件重编码成 UTF-8，行尾也改成 LF。**
   `ProjectileInfo.cpp` 原本是 GBK + CRLF，被我编辑一次后 MSVC 在 ANSI 代码页下解析，
   `// 中文注释` 的多字节序列把行尾吃掉，`}` 变成注释的一部分 → **101 个 C2046/C2057/C2143**。
   现场文件还剩下 283 个 U+FFFD。最后用 `build/_sanitize_ascii.py` 把整份文件压成纯 ASCII
   才编译通过；`re3.cpp`、`PedFight.cpp` 則是逐条把中文注释改写成英文。
   **结论：动这类文件前先测编码，改完必须 `od -c` 复核，宁可写英文注释。**

2. **`CTimer::GetTimeInMilliseconds()` 在启动时就已是两千多万**，不是从 0 开始。
   自动测试写成 `> 4000` 等于"第一帧就触发"，于是黑洞在读档前生成，
   锚在旧存档点的相机上——离新机位 2500 m，屏幕上什么都没有。
   改成"以首次 `Update()` 为基准 + 延迟"才准。

3. **轨道插入速度算大了 39%。** 第一版把整个 `√(G·M/r)` 给了新洞，老洞再反向平移一份，
   相对速度变成 `21.5`，而两等质量洞在 5 m 处只需要 `√(2G/r) = 15.5` —— 系统直接蒸发。
   正确做法是按质量反比拆 `v_rel = √(G(M+m)/r)`。

4. **悬停的地板夹成了 `groundZ + r/2`**，等于允许球心沉到地面以下半个半径，
   合并后的大洞会埋进沙里，被深度测试整颗剔掉（只看得见外圈光环）。
   改成 `groundZ + radius`，并把目标高度改成 `groundZ + radius + 0.6`。

5. **探地从 `z + 6` 往下找**：洞一旦埋进沙丘，`FindGroundZFor3DCoord` 会返回它**下面**的面，
   弹簧就永远拉不出来。改成从 `z + 25` 往下探，起点足够高就总能找到地表面。

6. **水面上按海床悬停**：洞漂到水面以上时探地拿到的是海床，整颗沉到水面以下。
   加 `CWaterLevel::GetWaterLevel` 兜底，取地面与水面里更高的那个。

7. **吸积环和球心共面 → 整圈被球体挡住**，第一版截图里完全看不到环。
   把环整体沿视线前移 `radius * 1.05` 才露出来。

8. **`-watertest` 每轮会自动摆一排材质球画廊**（`ToonShade3D`，8 个球、间距 2.2 m、
   球心离地 2.0 m）。它正好挡在洞口上，还让我一度误判"黑洞渲染失败"——
   用 `REVC_BLACKHOLE_NORENDER` 做 A/B 对照才确认那些球不是我画的。
   自动测试里现在会先调 `CToonShade3D::RemoveGallery()` 再生成黑洞。

9. **`-watertest` 默认自动爬升**（`gPlayerFlyAutoLift`），相机 7 秒内升到 145 m，
   地面上的东西全出画。只有设置 `REVC_WATERTEST_POS` 才会关掉自动爬升
   （`main.cpp`：`gPlayerFlyAutoLift = waterTestHoldZ ? 0 : 1`）。

10. **`DrawHud` 只在文本变化时绘制 → 漏帧。** 改成"变化时重建贴图、每帧都画"。

11. **日志被写到 `data/reVC-blackhole.log`。** `CWeapon::InitialiseWeapons()` 运行时
    `CFileMgr` 还指向 DATA 目录。`Initialise()` 里不写日志、第一次 `Spawn()` 再 `fopen`
    才落在 exe 旁边。

## §5 文件索引

| 文件 | 说明 |
|------|------|
| `src/weapons/BlackHole.h` / `.cpp` | 主体：池、引力、悬停、吸入、合并、渲染、HUD（约 800 行） |
| `src/weapons/WeaponType.h` | 枚举与 `TOTALWEAPONS` |
| `src/weapons/WeaponInfo.cpp` | 名称 / 弹药 / 射速 / 拾取保护 |
| `data/weapon.dat` | `BlackHole` 行 |
| `src/weapons/Weapon.cpp` | 投掷分支 + 生命周期挂接 |
| `src/weapons/ProjectileInfo.cpp` | 引信到期 → `CBlackHole::Spawn()` |
| `src/peds/PedFight.cpp` | 投掷后放手 |
| `src/render/Hud.cpp` | 武器名 + 倒计时 |
| `src/core/main.cpp` | `RenderEffects` 挂载 |
| `src/core/re3.cpp` | 调试菜单 |
| `build/reVC.vcxproj` | 工程文件 |
| `build/find_dark_blobs.py` | 截图里扫纯黑连通块，用于客观验收 |

调试菜单入口：`Weapons → Give black hole`（直接给 9999 发，含模型预加载）、
`Black hole → Spawn at crosshair / cluster of 3 / cluster of 6 / Merge test / Clear all`。

## §6 已知限制

- 投掷后**没有音效**：手雷的爆炸音效挂在 `CExplosion` 上，黑洞不产生爆炸，所以是静音的。
  要加的话在 `Spawn()` 里补一个 `CPointLights` 或 2D 音效即可。
- 吸入对**飞行中的直升机无效**（只处理 `CPed` 与 `CVehicle` 的常规位移），
  也不处理 `CObject`。
- 黑洞不会伤害玩家，玩家只能被"拉走"（按设计跳过玩家，避免自杀式武器）。
- 多洞引力是 O(n²) 的两两计算；几十个洞没问题，几百个会开始吃 CPU。
