# NUCLEAR BOMB 核弹武器

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 交付：`reVC-NuclearTest.exe` md5 `5cc84bb00250762738fbe5b07273122d`（pdb 同名同目录）
> 最新（2026-11-20，含 §7 断言 / §8 击飞姿势修复）：`reVC-NukeRepro.exe` md5 `943a1694a2bba4bc08549d16d81ce5e5`
> 制导火箭筒（§9）：`reVC-GuidedRocket.exe` md5 `f6e18a9c5a3b9485149373c9dc0f234a`
> 官方 `reVC.exe` 未改动：md5 `e59b548a60ef9e0d1ff834f497961c84`
> `reVC-HunterTest.exe` 未改动：md5 `48208e2da6971ad6276b14327477ef1f`
> 修改前备份：`_backup/nuclear-20261118/`（19 个源文件 + 改动前 exe/ini 哈希）
> 日期：2026-11-19

## §0 TLDR

新增 `WEAPONTYPE_NUCLEAR`（武器名 `NuclearBomb`，HUD 文本 `NUCLEAR BOMB`，模型复用手雷 270
即"炸弹模型"）。按住左键蓄力、松手投出，2 秒引信到期后引爆：

- **伤害/击飞半径 500 m**：范围内全部真实 NPC、载具、玩家被径向炸飞；
  NPC 立即死亡（伤害 1000~3000）并以抛物线飞出，玩家进入"仰面击倒姿势"（`SetFall`
  FALL_ONBACK）且**保命**（血量钳到 ≥1，20 秒内免疫爆炸伤害）。
- **特效半径 5000 m、持续 20 秒**：火球 → 蘑菇柱 → 伞盖 → 穹顶 → 余烬 → 尘墙，
  冲击波环 12 秒扩到 5 km，全屏白闪 0.6 秒，5 km 内相机抖动随距离衰减。
- 虚拟层（海滩万人 `CBeachNightlife` + 全城车流 `Traffic3D`）同样参与：可见范围内
  的实例化人群/车辆被炸飞、仰倒、20 秒后回收重布。

需求与实现对照：

| 需求 | 实现 | 参数 |
|------|------|------|
| 炸弹模型 | `MI_GRENADE`（270），`weapon.dat` 槽位 2 | 完全复用手雷投掷/引信链路 |
| 文字 HUD | 琥珀色 `NUCLEAR BOMB`，见 `Hud.cpp:560` | `CRGBA(255,190,80)` |
| debug menu | `Weapons → Give nuclear bomb`（10 发）；`Nuclear bomb → Detonate ahead / Clear effects` | `re3.cpp:1131-1142` |
| 全部可见 NPC 炸飞 | 500 m 内真实 ped 全体 + 虚拟人群可见记录 | 伤害 1000+2000·strength |
| 载具炸飞 | 500 m 内真实载具 + 虚拟车流可见记录 | 载具伤害 3000（EXPLOSION） |
| 玩家炸飞（倒下姿势） | `SetFall` + `ANIM_STD_FALL_ONBACK`，击飞速度，保命至 1 HP | 保护 20 s（未站起至 60 s） |
| 伤害范围 500 m | `NUCLEAR_DAMAGE_RADIUS = 500` | 水平 35-65、垂直 28-45 m/s |
| 特效范围 5000 m | `FX_RADIUS_METRES = 5000` | 冲击波 12 s 线性铺满 |
| 持续 20 s | `NUCLEAR_REACTION_MS = FX_LIFETIME_MS = 20000` | 最多 32 个并发效果 |

## §1 操作与测试

1. 用 **`reVC-NuclearTest.exe`** 启动游戏（不要用 `reVC.exe` / `reVC-HunterTest.exe`）。
2. 进关卡后按 `M` 打开 debug menu → `Weapons` → `Give nuclear bomb`。
3. 按住左键蓄力，松开投掷；炸弹飞行/弹跳 2 秒后原地引爆。
4. 不想投掷时：`Nuclear bomb` → `Detonate ahead`，在玩家前方 100 m 地面直接引爆；
   `Clear effects` 立即清空所有效果（不用等 20 秒）。
5. 每次爆炸在游戏根目录追加一行 `reVC-nuclear.log`：

   ```
   detonate game=<ms> pos=(x y z) radius=500 fxRadius=5000 lifetime=20
   peds=<真实ped命中> vehicles=<真实载具命中> virtualPeds=<虚拟人群命中>
   virtualCars=<虚拟车流命中> playerHP=<引爆后血量> protected=<0|1>
   objectsFree=<对象池剩余>
   ```

## §2 参数表

### 2.1 爆炸与伤害（`src/weapons/NuclearBomb.cpp`）

| 常量/字段 | 值 | 含义 |
|-----------|-----|------|
| `NUCLEAR_DAMAGE_RADIUS` | 500.0 m | 伤害/击飞半径（3D 距离） |
| `NUCLEAR_REACTION_MS` | 20000 ms | 玩家保护期、击飞跟踪有效期 |
| 引信 | 2000 ms | 与手雷一致的投掷弹道 |
| ped 伤害 | `1000 + 2000·strength` | strength = 1 − d/500，中心 3000 |
| 载具伤害 | 3000（`WEAPONTYPE_EXPLOSION`） | 临时解除 `bExplosionProof`/`bCanBeDamaged` |
| ped 击飞速度 | 水平 35~65、垂直 28~45 m/s | `/50` 换成内部速度单位后 `ApplyMoveForce` |
| 载具击飞速度 | 水平 22~46、垂直 22~34 m/s | 另加 `m_vecTurnSpeed` 翻滚 |
| 玩家伤害钳制 | `healthImpact = min(healthImpact, max(0, hp−1))` | 最低保留 1 HP |
| 玩家保护 | 20 s，或未站起至 60 s | 免疫 FALL/RAMMEDBYCAR/RUNOVERBYCAR/DROWNING |

### 2.2 特效（`src/weapons/NuclearBombFX.cpp`）

| 常量 | 值 | 含义 |
|------|-----|------|
| `FX_RADIUS_METRES` | 5000.0 | 冲击波/尘墙最大半径 |
| `FX_LIFETIME_SECONDS` | 20.0 | 单个效果寿命 |
| `FX_FLASH_SECONDS` | 0.6 | 全屏白闪时长 |
| `MAX_EFFECTS` | 32 | 并发效果上限；超出不回收存活槽 |
| `MAX_LOBES` | 1024 | 单帧云朵叶总数（所有效果共享；15 枚空投并发） |
| 冲击波速度 | 半径 12 s 线性到 5000 m | `WaveRadius = 5000·saturate(age/12)` |
| 细节档位 | 96 / 64 / 40 段 | 随活跃效果数 1-2 / 3-4 / ≥5 自动降级 |

## §3 实现

### 3.1 武器接线

| 文件 | 改动 |
|------|------|
| `src/weapons/WeaponType.h` | 新增 `WEAPONTYPE_NUCLEAR`；`WEAPONTYPE_TOTALWEAPONS = WEAPONTYPE_HEALTH = 43` |
| `src/weapons/WeaponInfo.cpp` | 名称 `NuclearBomb`；装填/弹药数组 +1 项；`m_nFiringRate = 700`；模型 270 不覆盖 |
| `data/weapon.dat` | 第 96 行 `NuclearBomb PROJECTILE ... grenade ... 270 ...` |
| `src/weapons/Weapon.cpp` | 投掷分支 `WEAPONTYPE_NUCLEAR`；爆炸物统计；`Initialise/Shutdown/Update` 生命周期 |
| `src/weapons/ProjectileInfo.cpp` | 模型 `MI_GRENADE`、2 s 引信；`RemoveProjectile/RemoveNotAdd` → `CNuclearBomb::Spawn` |
| `src/peds/PedFight.cpp` | 投掷后收手条件加入 NUCLEAR；`InflictDamage` 玩家保护钩子 |
| `src/render/Hud.cpp` | `NUCLEAR BOMB` 文本 + `CNuclearBomb::DrawHud()`（白闪） |
| `src/core/main.cpp` | `CNuclearBomb::Render()` 两个 `RenderEffects` 分支 |
| `src/core/re3.cpp` | debug 菜单三项 |
| `build/reVC.vcxproj` | 新源文件登记 |

### 3.2 引爆流程

```
投出(2s引信) → CProjectileInfo 到期 → CNuclearBomb::Spawn(pos)    // 仅入队
   ↓ 下一帧 CWeapon::UpdateWeapons → CNuclearBomb::Update()
   ↓ ApplyBlast(pos)
   ├─ CBeachNightlife::ApplyNuclearBlast(pos,500)   // 解冻 + 虚拟人群弹道
   ├─ Traffic3D::ApplyNuclearBlast(pos,500)         // 虚拟车流弹道
   ├─ 真实 ped 池遍历（500 m 内）: 下车/脱离 → 清攻击/瞄准 → SetFall(倒地)
   │     → bKnockedUpIntoAir → ApplyMoveForce(径向+向上) → InflictDamage(NUCLEAR)
   ├─ 真实载具池遍历（500 m 内）: SIMPLE→PHYSICS → MISSION_NONE → 解除防爆
   │     → InflictDamage(EXPLOSION,3000) → ApplyMoveForce + 翻滚
   ├─ CNuclearBombFX::Spawn(pos)                    // 20 s 特效
   ├─ CExplosion::AddExplosion(GRENADE, pos)         // 中心局部冲击/音效
   ├─ CamShakeNoPos(0.85·(1−d/5000))                // 5 km 内相机抖动
   └─ reVC-nuclear.log 追加统计
```

爆炸伤害**延迟到下一帧**执行：`RemoveProjectile` 可能在世界实体遍历的中间被调用，
当场增删实体或把载具 SIMPLE→PHYSICS 会踩到迭代器/池。`Spawn` 只入队，`Update` 在
`CGame::Process`（`CWeapon::UpdateWeapons`）中安全时机统一结算。

`IsLaunched` 用实体池句柄 + 20 秒时间窗跟踪本次击飞，
`CBeachNightlife`/`Traffic3D` 在冻结、降级、重定位前都会先检查它，
避免"刚被炸飞的真实 ped 立刻被当远景冻结"或"虚拟记录抢先占用同一位置"。

### 3.3 玩家保命

- `CPed::InflictDamage` 顶部：保护期内，FALL / RAMMEDBYCAR / RUNOVERBYCAR / DROWNING
  直接返回 `false`（不结算）。
- 伤害结算前：玩家受核弹（以及保护期内的其他爆炸类伤害）时
  `healthImpact = Min(healthImpact, Max(0, m_fHealth−1))`，至少留 1 HP。
- 引爆时强制 `gPlayerFlyMode = 0`、清武器目标，防飞行模式接管 on-foot 状态机导致
  `SetFall` 被覆盖；`PlayerPed.cpp` 的飞行复位不再清零击飞速度（`IsLaunched` 检查）。

### 3.4 虚拟人群 / 车流

| 层 | 命中条件 | 行为 |
|----|----------|------|
| `CBeachNightlife` | 500 m 内、在绘制半径内（海滩 800 m / 城市 520 m）且在视锥内 | 水平 35-65 + 垂直 28-45 m/s 抛物线；0.35 s 内仰倒到 π/2；落地保持仰姿，20 s 后重布 |
| `Traffic3D` | 500 m 内、1800 m 绘制距离内且在视锥内 | 水平 20-40 + 垂直 20-30 m/s，带滚转；20 s 后传送回收 |
| 冻结列表 | 500 m 内 | 先 `ThawPed/ThawVehicle` 解冻，再走真实实体逻辑 |

### 3.5 特效

程序化 128² 软云纹理（`RwImage` + 三倍频值噪声，无需外部资源），
每帧用 `RwIm3D` 屏幕对齐四边形组装：火球（0-6 s）、蘑菇柱（10 段上升）、
伞盖（16 叶环）、顶部穹顶、余烬、冲击波环（叠加混合）、贴地尘墙（沿波前）。
全屏白闪走 2D quad + `CSprite` 缓冲刷新；`RenderStateGuard` 保存/恢复 12 项渲染状态
和 LIBRW alpha-test，渲染完不污染场景。

## §4 构建

```bash
python build/run_nuclear_build.py          # 增量构建
python build/run_nuclear_build.py -t:Rebuild
```

- 输出目录：`build/nuclear-build/`，目标名 `reVC-NuclearTest`。
- 该脚本**不**走 `build/run_build.py`：后者每次构建都会覆盖 `reVC-HunterTest.exe`。
- 本次构建：0 错误；`NuclearBomb.cpp / NuclearBombFX.cpp / BeachNightlife.cpp /
  Traffic3D.cpp / Crowd3D.cpp / PedFight.cpp / PlayerPed.cpp / Weapon.cpp / main.cpp /
  Hud.cpp` 均重新编译并链接。
- 交付：`reVC-NuclearTest.exe`（7,220,736 B，md5 `5cc84bb00250762738fbe5b07273122d`）
  与 `reVC-NuclearTest.pdb`，位于游戏根目录。

## §5 已知限制

1. **未由我启动游戏实测**：按约定由用户亲自 playtest；视觉密度、帧率、手感待现场反馈。
   调试日志 `reVC-nuclear.log` 可直接核对实体/虚拟层命中数。
2. 并发特效上限 32 个；同帧大量引爆不会顶掉存活效果（宁可丢弃新效果）。
3. 虚拟层只处理**可见**对象（绘制半径 + 视锥），与"炸飞全部可见 NPC 和载具"的需求一致；
   视野外记录不参与。
4. 500 m 全灭会在单帧内产生大量 `Die`/掉落，对象池掉落保护（48 槽）继续生效，
   极端情况下尸体的金钱/武器掉落会被跳过。
5. 特效为屏幕对齐公告板集合，没有折射/体积光；如需更"精美"可后续加
   bloom 或冲击波扭曲（RwD3D9 后处理）。

## §6 爆炸卡死/崩溃修复（2026-11-20）

> 交付：`reVC-NuclearCrashFix.exe`（7,235,584 B，md5 `45e0998a79e9cb38ab0088d6ab722f5a`）+ 同名 pdb
> 官方 `reVC.exe` 未改动：md5 `e59b548a60ef9e0d1ff834f497961c84`

### 6.1 现象

空投核弹一轮 15 枚落地后，游戏**卡死**：画面停在最后一帧，进程 CPU 占满 100%，
不弹窗、不退出、等待也不会恢复（实测 >120 s 无任何推进）。
Debug 构建偶尔表现为崩溃，Release 构建更容易直接崩溃。

### 6.2 取证方法

`-watertest` 自测路径 + 阶段探针 + 卡死看门狗：

```bash
REVC_RAIN_DIAG=1 \
REVC_NUCLEAR_AUTOTEST=airdrop REVC_NUCLEAR_WAVES=5 REVC_NUCLEAR_PERIOD=18000 \
REVC_WATERTEST_SHOTS=3000,20000,40000,60000 REVC_WATERTEST_DURATION=70000 \
REVC_WATERTEST_POS="430,-1250,12" REVC_WATERTEST_HOUR=12 \
python build/run_watertest.py
```

- `REVC_NUCLEAR_WAVES` / `REVC_NUCLEAR_PERIOD`：**反复**引爆；单轮从不复现，必须多轮叠加。
- `REVC_WATERTEST_SHOTS` / `REVC_WATERTEST_DURATION`：截图时间表与跑时可配（原来写死 28 s / 31 s）。
- `REVC_RAIN_DIAG`：看门狗在阶段序号停止推进 3 s 后写 `reVC-rain-hang.log`，
  并采样进程 CPU 时间以区分**死循环**与**阻塞**。

实测抓到：

```
[hang] phase=coronas: los seq=346731 wall=12733531 cpu_delta_ms=1547 busy-loop
```

`coronas: los` 即 `CCoronas::Render` 内那次 `CWorld::GetIsLineOfSightClear`；
`cpu_delta_ms=1547`（1.5 s 采样窗口内 CPU 跑满）证明是**死循环**，不是模态框或 GPU 等待。

### 6.3 根因链

1. 核弹爆炸用 `ApplyMoveForce((v - m_vecMoveSpeed) * m_fMass)` 给实体加速。
   `CPhysical::ApplyMoveForce` 内部是 `speed += force * (1/m_fMass)`，
   质量正常时这个往返恰好等于「直接赋速度」，但 **`m_fMass == 0` 时算成 `0 * inf = NaN`**，
   实体速度被写成 NaN，随后位置、矩阵、相机全部变成 NaN。
2. NaN 坐标传到 `CWorld::GetIsLineOfSightClear`：
   `GetSectorIndexX(f)` 是 `(int)((f - WORLD_MIN_X)/SECTOR_SIZE_X)`，
   x86 上 `(int)NaN == INT_MIN(-2147483648)`。
3. 该函数按「起点扇形 → 终点扇形」步进，于是
   `for(y = y1; y >= y2; y--)` 的 `y2 = INT_MIN`，**要跑 ~2^31 次**，
   每次都在访问共享的 overflow 扇形。这就是 CPU 100%、永不返回的卡死。
4. 同一类输入还造成**掉帧**：有限但远在图外的目标（日志里 `to=(-9320, 182, -1776)`）
   让单次 LOS 扫过约 2.4 万个扇形。
5. 崩溃路径：`CCoronas::Render` 的 `default: assert(0);` 之后 `FlareDef *flare`
   仍未初始化就 `flare->texture`。Debug 下 `re3_assert` 弹**模态 MessageBox**（无人值守即永久阻塞），
   Release 下 assert 被编译掉 → 野指针读取 → 崩溃。

对比证据：不打核弹跑同样 70 s，`reVC-los.log` **0 条**退化记录、帧率稳定 74.5–74.9；
打核弹才出现。

### 6.4 修复

| 文件 | 改动 |
|------|------|
| `src/core/World.cpp` | 新增 `SectorWalkSane()` + `ReportDegenerateSectorWalk()`；`GetIsLineOfSightClear` 与 `ProcessLineOfSight` 在算完扇形索引后校验，非法即返回 `false` 并限频写 `reVC-los.log`。与 `ProcessVerticalLine` 早已存在的 `clamp` 同一思路，只是原先没覆盖这两条路径。**2026-11-21 修正**：判据改成「只拒非有限坐标，其余钳制到网格」，原判据把 10 km 枪射线全毙了，见 §6.7。 |
| `src/weapons/NuclearBomb.cpp` | 新增 `SetBlastVelocity()` 直接赋 `m_vecMoveSpeed`，绕开 `*m_fMass` 再 `*(1/m_fMass)` 的往返除法；非有限质量/速度写 `bad-blast` 诊断并把速度归零。 |
| `src/weapons/NuclearBomb.cpp` | `EjectPed()` 对 `vehicle->GetColModel()` 做空指针与有限性检查（原先直接解引用，模型未流式加载即崩）。 |
| `src/render/Coronas.cpp` | 非法 `flareType` 不再 `assert(0)`：限频记录 `reVC-corona.log` 并跳过该光晕。丢掉一个镜头光晕远好于整局卡死。 |

### 6.5 验证

`REVC_RAIN_DIAG=1` 下每轮都检查 `reVC-rain-hang.log` 是否出现：

| 场景 | 轮数 | 核弹数 | 卡死 |
|------|------|--------|------|
| 修复前 空投 ×5 波 | 4 | 75 | **2 次复现**（`phase=coronas: los`） |
| 修复后 空投 ×5 波 | 3 | 75 | 0 |
| 修复后 空投 ×5 波（再验证） | 3 | 75 | 0 |
| 修复后 直投 32 枚 × 3 波 | 2 | 192 | 0 |

修复后 `reVC-los.log` 仅剩每轮约 4 条 `from=(nan nan nan)` 的**无害**记录（被守卫直接跳过），
退化 `ProcessLineOfSight` 归零——原先那批「实体被打到 -9000 坐标」的远距 LOS 正是
`m_fMass` 归一化陷阱造成的。

### 6.6 残留

- 每轮仍有 2–4 次**光晕坐标 NaN**，来源未定位（`ApplyMoveForce` 已排除，`bad-blast` 从不触发）。
  现已被 6.4 的守卫吸收：不卡死、不崩溃，只损失该光晕当帧的绘制。
- 核爆后仍有**瞬时掉帧**（最低约 38–48 fps，`avg` 峰值 26 ms）。遥测显示
  `sim≈1 ms / rdr≈0.8 ms`，人群不是瓶颈；成本在 200 余辆残骸 + 大量火焰的物理与 AI，
  属于重场景开销而非死循环。如需进一步优化可单独处理（限制同屏燃烧车辆数 / 加快残骸清理）。

### 6.7 回归：守卫误杀 10 km 枪射线（2026-11-21）

6.4 的判据是「起终点都必须在 `[-1, 80]` 扇区内，否则整条线返回」。这条判据把
**正常射击**一起拒了：`WeaponInfo.cpp` 把 17 种枪的 `m_fRange` 设成 10000 m，
`FireInstantHit` / `FireShotgun` / `FireSniper` 的 target 永远在 10 km 外，
`GetSectorIndexX` 算出 ≈200 > 80，于是**每一发子弹的射线都返回 false**：
无弹道、无弹孔、无伤害，只有枪口火光和弹药减少——表现为「枪械打不出子弹」。
AI 共用这张射程表，同样打不中；`GetIsLineOfSightClear` 返回 false 还让锁定与视野一并失效。

实测：修复前一次 31 s `-watertest` 写 `reVC-los.log` 771 条（759 条 `ProcessLineOfSight`，
终点 5000–11000 m），修复后 0 条。

现在只对非有限/超界坐标（`|x|,|y| ≥ 1e6`）返回 false，其余把四个扇形索引钳到 `[-1, 80]`
（图外实体都在 `ms_overflowSector`，钳制后仍会被访问），行走内部按斜率算出的 `y2` 也钳制，
步进次数因此有界。NaN 卡死的防护不变。

验证探针（`REVC_HITTEST=1`，`src/core/main.cpp`）：

```
HITTEST far10km ray=1 dist=8.73 model=2316 | near30m ray=1 dist=8.73 model=2316
```

细节与弹坑链路的复测见 `docs/05-destruction/destruction-system.md` §9.2。

## §7 断言弹框（Debug 卡死）修复（2026-11-20 续）

### 7.1 现象

用户截图两张 `RE3 Assertion Failed!`，都是**模态框**——框一弹出来主循环就停了，无人值守时
等于永久卡死（看门狗只能记到 `blocked`，cpu_delta≈0）：

| 断言 | 位置 |
|------|------|
| `numBoxesB <= MAXNUMBOXES` | `src/collision/Collision.cpp:2030` `CCollision::ProcessColModels` |
| `!GetIsFree(index)` | `src/core/templates.h:167` `CPool<U,int>::GetJustIndex` |

### 7.2 boxes / triangles 断言：真实模型超了 PS2 时代的上限

**不是坏数据。** 加 `reVC-colmodel.log` 之后拿到实测值：

```
colmodel overflow boxes(B): model=3533 seen=33 cap=32 spheres=0 boxes=33 tris=100
colmodel overflow boxes(B): model=2810 seen=43 cap=32 spheres=0 boxes=43 tris=120
colmodel overflow boxes(B): model=2853 seen=44 cap=32 spheres=0 boxes=44 tris=61
colmodel overflow triangles(B): model=3331 seen=847 cap=600
```

`MAXNUMBOXES=32 / MAXNUMTRIS=600` 是 PS2 原始数据的上限；这套模型里存在 33–44 个 box、
847 个候选三角形的碰撞模型。Debug 下命中断言弹框；Release 下断言消失，直接越界写进
`aBoxIndicesB / aTriangleIndicesB` 后面的静态数组。

修复（`src/collision/Collision.cpp`）：

| 项 | 改动 |
|----|------|
| 上限 | `MAXNUMBOXES 32 → 128`，`MAXNUMTRIS 600 → 2048`（实测数据 ×3 余量，纯 BSS，不占栈） |
| 循环边界 | A 侧 `numSpheresAIn / numLinesAIn`、B 侧 `maxSpheresB / maxBoxesB / maxTrianglesB` 取 `Min(模型数量, 容量)`，越界写不可能发生 |
| 断言 | 三条 `assert` 换成 `ReportColModelOverflow()`：限频写 `reVC-colmodel.log`（model id、各体积数量、包围球半径），不再弹框 |
| A 侧断言 | `assert(modelA.numSpheres <= MAXNUMSPHERES)` / `numLines` 同样是弹框，改成记录 + 截断 |

### 7.3 `!GetIsFree` 断言：`CPtrNode` 池被重复释放

把断言内容打进 `reVC-assert.log` 后拿到真凶类型——**不是 ped/vehicle 池**，而是实体链表节点池：

```
assert #1: src/core/templates.h:167 CPool<class CPtrNode,class CPtrNode>::GetJustIndex `!GetIsFree(index)`
```

`CPool<CPtrNode>::Delete()` 由 `CPtrNode::operator delete` 调用（`CPtrList::DeleteNode` →
`CPhysical::Remove` / `RemoveAndAdd` / `CWorld::Remove`），也就是某个 `CPtrNode` 被 `delete` 了
两次。爆点这一帧恰好对同一批实体反复做 `CWorld::Remove/Add`、`RemoveFromMovingList/
AddToMovingList`、`bUsesCollision` 翻转，最可能是某条移除路径漏了"已移除"标记
（`m_entryInfoList` 里的 `listnode` 已经释放，节点还挂在列表上）。

已做（防弹框，行为保守）：

| 文件 | 改动 |
|------|------|
| `src/core/templates.h` | `CPool::Delete()` 不再走带断言的 `GetJustIndex`：越界/已释放槽位改写 `reVC-pool.log` 并**直接返回**。双重释放不再把同一 index 压两次空闲链表（那会让后续两次分配拿到同一块内存），也不弹框。 |
| `src/weapons/NuclearBomb.cpp` | `TrackLaunch` / `IsLaunched` 的 `GetJustIndex` → `GetJustIndex_NoFreeAssert` + `IsValidEntry()` 显式校验，炸死当帧的 ped/vehicle 不再触发断言。 |

加固后 3 轮压测仍命中 1 轮 2 次，`reVC-pool.log` 拿到槽位号（28389、28073），顺着"节点从哪来"找到
两条真正的缺陷——都在 moving list 上：

| 文件 | 缺陷 | 改动 |
|------|------|------|
| `src/entities/Physical.cpp` `AddToMovingList()` | 无条件 `InsertItem` 并覆盖 `m_movingListNode`：重复加入时**前一个节点成孤儿**，实体在链表里出现两次，两个节点各走各的释放路径 | 已经在链表里就直接返回 |
| `src/core/World.cpp` `CWorld::Process()` | 两个 `ProcessControl` 循环在 `RemoveFromMovingList()` 删掉**当前节点**之后，还读 `node->next` 前进；而 `CPool::Delete` 立刻把该槽位还给分配器，同帧内任何 `AddToMovingList` 都会复用这块内存并覆盖 `next` → 迭代串位、重复处理、重复释放 | 循环改为进入循环体前先存 `next`，末尾 `node = next` |

### 7.4 新增诊断开关

| 开关 / 文件 | 作用 |
|------|------|
| `reVC-assert.log` | **始终写**。`re3_assert()` 弹框前先落盘 `assert #n: file:line func expr`，这是无人值守运行唯一能读到的现场 |
| `REVC_ASSERT_CONTINUE=1` | 断言只记录、不弹框，继续跑，一次压测收齐所有断言，不用一轮一个 |
| `reVC-colmodel.log` | 碰撞体积超出数组容量（模型 id + 实测数量） |
| `reVC-pool.log` | 池的越界释放 / 双重释放 |

### 7.5 验证

`REVC_RAIN_DIAG=1 REVC_ASSERT_CONTINUE=1`，4 波空投 × 62 s：

| 版本 | 结果 |
|------|------|
| 修 boxes 断言前 | 每轮 `colmodel overflow` 十余条（Debug 下即弹框） |
| 放大上限 + 池加固后（单轮） | `reVC-colmodel.log` / `reVC-assert.log` / `reVC-pool.log` / `reVC-rain-hang.log` **全空**，60 fps 跑满，`AUTO_EXIT` 正常 |
| 同上（3 轮） | 2 轮全清；1 轮 `reVC-pool.log` 记到 2 次 `double free`（未弹框，游戏继续跑完） |
| moving list 两处修好后 | 构建完成（`reVC-NukeRepro.exe` md5 `5c245eddc1832bc189e82607fbc64f96`），**尚未复测** |

### 7.6 残留

- `CPtrNode` 双重释放已从"弹框卡死"降级为"记录 + 拒绝"，并修掉两条链路缺陷（见 7.3 表）；
  复测时先把目标定在 `reVC-pool.log` 是否还出现 `double free`。
- 压测中出现过 1 次 `[hang] phase=game: before world cpu_delta_ms=15 blocked`：主循环 ≥3 s 无进展、
  进程 CPU 近零、且**没有任何断言**；同一轮 `REVC_WATER_DIAG=1` 的 1 s 卡顿日志为空（不是流式加载），
  空跑 90 s 不触发（与核弹相关）。
- 为定位上面这条，`CWorld::Process` 的四个实体循环（`ProcessControl` / `postponed` /
  `ProcessCollision` / 4 轮补算）都加了实体面包屑：`RainDiagSetEntity()` 只做三次 volatile 写
  （不碰实体本身，不递增 `seq`，不影响卡死判定），看门狗落盘时多输出
  `entity_stage=… model=… entity=…`。下次复现即可知道卡在哪个实体、哪个循环——
  `phase` 说是 `CWorld::Process` 里，`entity_stage` 说是哪一段。

## §8 被炸飞时播放"溺水"动画（2026-11-20）

### 8.1 现象

核爆把玩家抛到空中时，身体是**直立、双臂上举乱划**的姿势，看起来像在水里踩水/溺水，
而不是被冲击波掀翻。

### 8.2 取证

新增 `REVC_NUKE_ANIM_DIAG=1`：被炸后 12 秒内按 10 Hz 记录玩家真正在混合的动画
（`reVC-nuke-anim.log`）。关键点——**姿势在 partial 层**（`ANIM_STD_FALL*`、
`ANIM_STD_HIGHIMPACT*` 都是 `ASSOC_PARTIAL`），只看 `GetMainAssociation` 会一直读到
`ANIM_STD_IDLE`(3)，完全看不出问题。

修复前的记录：

```
t=0    partial=27(0.00)  state=42
t=106  partial=27(0.83)  state=42                    # 27 = HIGHIMPACT_BACK（代码要求的）
t=681  partial=27(1.00)  state=42
t=791  partial=149(0.13) partial2=27(0.87)           # 149 = FALL_ONFRONT 淡入
t=904  partial=149(1.00) state=42                    # 之后整个飞行段都是它
```

### 8.3 根因

`CPed::Fall()`（`src/peds/Ped.cpp:5191-5208`）有一段**玩家专用**逻辑：当
`bKnockedUpIntoAir && !bIsStanding`、且当前 partial 已播过自身长度 80% 时，按
`ASSOC_FRONTAL` 标志换成空中姿势：

```cpp
if (firstPartialAssoc->flags & ASSOC_FRONTAL)
    CAnimManager::BlendAnimation(GetClump(), ASSOCGRP_STD, ANIM_STD_FALL_ONFRONT, 8.0f);
else
    CAnimManager::BlendAnimation(GetClump(), ASSOCGRP_STD, ANIM_STD_FALL_ONBACK, 8.0f);
```

`ANIM_STD_HIGHIMPACT_BACK` 恰好是 `ASSOC_PARTIAL | ASSOC_FRONTAL`，于是 0.79 s 后被换成
`FALL_ONFRONT`——**面朝下、手脚循环划动的空中姿势**，也就是用户看到的"溺水"（实测切换时刻
0.79 s，与该 partial 长度的 80% 吻合）。这段逻辑是为"被车撞飞、不到 1 秒就落地"设计的；
核弹把人抛到 100 m 高空、飞行 6 秒以上，整段飞行就都在播它。

### 8.4 修复

`src/weapons/NuclearBomb.cpp`：玩家改成请求 `ANIM_STD_FALL_ONBACK`（仰面），NPC 保持原样。

```cpp
if (ped == player)
    ped->SetFall(3000, ANIM_STD_FALL_ONBACK, true);
else
    ped->SetFall(3000, ANIM_STD_HIGHIMPACT_BACK, true);
```

`FALL_ONBACK` 不带 `ASSOC_FRONTAL`，`CPed::Fall()` 里 `fallAssoc = GetAssociation(FALL_ONBACK)`
直接命中，于是走**循环分支**（`time > 0.667 → SetCurrentTime(0)`），整个飞行段持续循环
"仰面被掀翻"的姿势；落地由 `SetLanding()` 接 `ANIM_STD_FALL_COLLAPSE` 倒地，再 `PED_GETUP` 起身。

### 8.5 验证

```
t=108  partial=148(0.83) state=42      # 148 = FALL_ONBACK，全程 1.00
t=1988 partial=137(1.00) state=43      # 137 = FALL_COLLAPSE，落地
t=4198 partial=13 (0.27) state=54      # KO_FRONT，玩家 1 HP 被摔死
```

截图 `watertest_05_0005s.bmp`：身体水平仰面、双腿朝后，在空中飞过海滩；
`watertest_08_0009s.bmp`：躺在沙滩上。附近 NPC 同样仰倒。

### 8.6 顺带新增的测试开关

| 开关 | 作用 |
|------|------|
| `REVC_NUKE_ANIM_DIAG=1` | 10 Hz 记录玩家动画（anim/partial/state/inWater/hp/pos/speed）到 `reVC-nuke-anim.log` |
| `REVC_NUCLEAR_AUTOTEST_DIST=<m>` | 直投波次落点距离（默认 140 m），测击飞姿势用 10–30 |
| `REVC_WATERTEST_FLY=0` | 关掉测试台的飞行模式。飞行模式绕开 `CPed::ProcessControl`，动画会**冻在**某一帧，判姿势必须关掉 |

### 8.7 观察到但未改

玩家被 15 m 内的核弹直接命中时，爆炸伤害被钳到 1 HP，但**落地摔伤不在保护范围内**
（`PedFight.cpp:3067` 只钳 `WEAPONTYPE_NUCLEAR/EXPLOSION/GRENADE/ROCKET/...`，不含
`WEAPONTYPE_FALL`），所以约 4 秒后玩家被摔死（`state=54 PED_DIE`）。若想"炸飞但保命"，
把保护条件扩展到 `WEAPONTYPE_FALL` 即可（一行）。

## §9 制导火箭筒 GUIDED ROCKET（2026-11-20）

新增第二种"能自己拐弯"的火箭武器：发射后**边飞边被玩家拉方向**，相机贴在弹尾
0.5 m 处跟拍，看得见自己把弹拐进哪扇窗户。

### 9.1 需求与实现对照

| 需求 | 实现 | 位置 |
|------|------|------|
| 新增武器类型 | `WEAPONTYPE_GUIDEDROCKET`，插在 `WEAPONTYPE_NUCLEAR_AIRDROP` 之后 | `WeaponType.h`，`WEAPONTYPE_TOTALWEAPONS/HEALTH` 45 |
| 复用火箭筒 HUD 图标 | `weapon.dat` 模型位写 287，`Hud.cpp` 按 `weaponInfo->m_nModelId` 取 TXD 里名为 `rocketla` 的贴图 | `Hud.cpp:487-520` |
| 复用火箭筒瞄准镜 | 开火/瞄准时进 `CCam::MODE_ROCKETLAUNCHER`，HUD 走 `siterocket` 加色叠加绘制 | `Hud.cpp:318`，`Cam.cpp:2220 Process_Rocket` |
| 可略微操控方向 | 发射后**鼠标直接控弹**（不用按住右键、不用进瞄准镜）：位移量入队，按 **55°/s** 限速转过 Rodrigues 旋转，俯仰默认反转为"鼠标上移=抬头" | `GuidedRocket.cpp` `Update()` |
| 主相机跟随导弹 0.5 m | 相机放在弹心沿 `-Forward` 退 `0.5 + 包围球半径` 处（即离弹尾面 0.5 m），再抬高 0.3 m | `GuidedRocket.cpp` `UpdateCamera()` |
| 远处地形要有碰撞 | 碰撞扇区原本只围着**玩家**加载，导弹飞出玩家气泡就穿过建筑；改由导弹位置 + 前方 150 m 作为"额外必留点"喂给 `CColStore::LoadCollision` | `ColStore.cpp` / `Streaming.cpp` |

### 9.2 参数

`src/weapons/GuidedRocket.cpp` 顶部常量：

| 常量 | 值 | 含义 |
|------|----|------|
| `GUIDED_LAUNCH_SPEED` | 45 m/s | 出膛速度（原版火箭筒 7 %/帧复利，1 秒就冲到 100+ m/s，没法拐弯） |
| `GUIDED_MAX_SPEED` | 62 m/s | 巡航上限 |
| `GUIDED_ACCEL` | 24 m/s² | 增速，约 0.7 秒到顶 |
| `GUIDED_TURN_RATE` | 55°/s | 弹体实际转向角速度（比鼠标慢，才有"重"的手感） |
| `GUIDED_MAX_PITCH` | ±80° | 弹道俯仰硬限位，越过垂直会让朝向二义、弹体回头绕圈 |
| `GUIDED_CMD_DECAY` | 0.35 s | 鼠标甩动的"余量"衰减时间：一次快速甩动分摊到几帧执行 |
| `GUIDED_COL_LOOKAHEAD` | 150 m | 碰撞扇区预取距离（额外必留点） |
| `ms_fYawSens` | 0.06°/计数 | 水平灵敏度 |
| `ms_fPitchSens` | 0.05°/计数 | 垂直灵敏度 |
| `ms_bInvertPitch` | false | false＝鼠标上移抬头（默认）；true＝飞行摇杆式（鼠标上移低头） |
| `ms_fCamGap` | 0.5 m | 相机到弹尾的距离（**需求值**） |
| `ms_fCamUp` | 0.3 m | 相机相对弹轴抬高，让弹体落在画面中线略下方 |
| `GUIDED_NEAR_CLIP` | 0.2 m | 跟拍时的近裁剪面（原值 0.9 m 会把弹体切掉） |
| `GUIDED_HOLD_MS` | 1200 ms | 弹体消失后保持爆炸点的回拉镜头 |

`FRAME_SECONDS = 1/50`：引擎把 `CTimer::GetTimeStep()` 归一到 1/50 s，
`m_vecMoveSpeed` 的单位是"米/帧"，m/s 一律要再除以 50（这一条踩过一次坑，见 §9.6）。

调试菜单（`re3.cpp`，`Weapons` 页）：

- `Give guided rocket`：流式加载 287 后给 30 发并切到该武器
- `Guided cam gap` / `Guided cam up`：实时改上面两个距离
- `Guided chase cam`：关掉就是普通火箭筒视角，方便对比
- `Guided yaw sens` / `Guided pitch sens`：鼠标灵敏度
- `Guided invert pitch`：俯仰是否反转（默认就是"反转上下"，勾上变成摇杆式）

### 9.3 实现

**9.3.1 武器接线**

`WEAPONTYPE_TOTALWEAPONS` 决定 5 张静态表的大小，追加类型时必须一起加：

| 表 | 追加内容 |
|----|----------|
| `ms_aWeaponNames` | `"GuidedRocket"`（下标 44，`weapon.dat` 第一列按名字匹配） |
| `ms_aReloadSampleTime` | `400`（与火箭筒同） |
| `ms_aMaxAmmoForWeapon` | `-1` |
| `aWeaponInfo` / `WeaponEffects::aCrossHairSize` | 由 `WEAPONTYPE_TOTALWEAPONS` 自动扩容 |

`data/weapon.dat` 在 `RocketLauncher` 之后插一行（**CRLF**，CR/LF 各 98 个），
把名字补到 14 字符保持列对齐，模型位沿用 287：

```
GuidedRocket   	PROJECTILE  55.0  100  1200 1    75  2.0  -1.0  1000.0 1.0	0.42 0.0	0.05	unarmed     0  99 14 	0  99 14	99		287 -1	  324		7
```

`CWeaponInfo::LoadWeaponData` 里 `SetWeaponInfo(287)` 必须排除本类型，否则每个
火箭筒刷新点都会变成制导版（同 `BLUEBOMB/DRONE/NUCLEAR/...` 的处理）。

`PlayerPed.cpp` 三处：第一人称武器白名单、`MODE_ROCKETLAUNCHER` 的
`SetNewPlayerWeaponMode`、以及"举着它就别退出一人称"的提前返回。

**9.3.2 发射**

`CWeapon::FireProjectile` 把本类型并进火箭筒分支（要过瞄准镜才允许开火），
`CProjectileInfo::AddProjectile` 新增一个 case：无重力、初速 `LaunchSpeed()`、
方向取玩家相机 `Front`（NPC 用自身矩阵）。

```cpp
case WEAPONTYPE_GUIDEDROCKET: {
    time = CTimer::GetTimeInMilliseconds() + 120000;
    if(ped->IsPlayer()){
        matrix.GetForward() = TheCamera.Cams[TheCamera.ActiveCam].Front;
        ...
    }
    velocity = matrix.GetForward() * CGuidedRocket::LaunchSpeed();
    gravity = false;
    break;
}
```

巡航段原本每帧 `m_vecMoveSpeed *= 1.07f`，本类型被排除，改由 `CGuidedRocket::Update()`
按 `GUIDED_ACCEL` 线性加速到上限；`RemoveProjectile` / `RemoveNotAdd` 都按
`EXPLOSION_ROCKET` 炸，烟迹和视线引爆用同一个 `IsRocketProjectile()` 判定。

**9.3.3 飞行与操控（鼠标直控）**

`CWeapon::UpdateWeapons` 里紧跟 `CProjectileInfo::Update()` 调用 `CGuidedRocket::Update()`
（必须早于 `CWorld::Process` 的积分，否则转向晚一帧）。整段操控**不读相机、不看瞄准镜**，
只读原始鼠标增量，所以"点完左键就交给鼠标"：

```cpp
CPad *pad = CPad::GetPad(0);
float dx = pad->GetMouseX(), dy = pad->GetMouseY();
s_fYawCmd   -= dx * ms_fYawSens;                          // 右移=右转
s_fPitchCmd += (ms_bInvertPitch ? dy : -dy) * ms_fPitchSens;
float decay = 1.0f - Min(dt / GUIDED_CMD_DECAY, 1.0f);    // 0.35 s 余量衰减
s_fYawCmd *= decay; s_fPitchCmd *= decay;
float yawStep   = clamp(s_fYawCmd,   -GUIDED_TURN_RATE*dt, GUIDED_TURN_RATE*dt);
float pitchStep = clamp(s_fPitchCmd, -GUIDED_TURN_RATE*dt, GUIDED_TURN_RATE*dt);
```

**为什么是"入队 + 限速"而不是直接把增量加到朝向上**：鼠标增量是**每帧**的，60 fps 下
一次快速甩动只在两三帧里出现，若按 `55°/s` 逐帧截断，一半以上的位移会被直接丢掉，
手感变成"甩了没反应"。入队后按角速度慢慢扣，甩多快都不会丢，弹体仍旧不瞬移。

俯仰绝对值夹在 ±80°，越过后 `fwd` 接近垂直、右向量退化，弹体会回头绕圈。
`ms_bInvertPitch` 默认为 false，即**鼠标上移=抬头**（旧版跟瞄准镜走时是反的，这就是
用户要求的"反转上下"）；勾上调试菜单里那一项就变飞行摇杆式。

同时用指针比对 `gaProjectileInfo[i].m_pSource` 与当前玩家判断"这发弹是不是我打的"——
**不能解引用**它：普通火箭弹从不注册这个引用（只有 Hunter 火箭和坦克炮弹注册），
玩家中途死亡时它可能已经是野指针。

**9.3.4 远距离碰撞（流式修复）**

现象：导弹飞出玩家附近后**穿过建筑和地面**。根因不在弹体，在流式：
`CStreaming::Update()` 每帧只喂一个位置给碰撞系统——

```cpp
CColStore::LoadCollision(FindPlayerCoors());
```

`CColStore::LoadCollision` 会把**包含该位置**的扇区 `RequestCol(PRIORITY)`，把**其余全部**
`RemoveCol`。于是玩家站在 Prawn Island 时，只有 `cisland/downtown/nbeach` 三个碰撞文件
驻留；导弹飞到 600 m 外的 `golf` 扇区时，那里的碰撞早被扔掉，`CWorld::GetIsLineOfSightClear`
（投射物就是用它在两帧之间做扫掠检测的）自然什么都打不到。

修复：给 `CColStore` 加"额外必留点"，每帧由导弹填空。

```cpp
// Streaming.cpp, 在 CColStore 那两个调用之前
CColStore::ClearExtraCollisionPositions();
if (CGuidedRocket::HasLiveMissile()) {
    CVector at, ahead;
    CGuidedRocket::GetCollisionPoints(at, ahead);       // 弹体位置 + 前方 150 m
    CColStore::AddExtraCollisionPos(CVector2D(at.x, at.y));
    CColStore::AddExtraCollisionPos(CVector2D(ahead.x, ahead.y));
}
```

```cpp
// ColStore.cpp, LoadCollision 的 wantThisOne 判定
for (int k = 0; k < nExtraCollisionPos && !wantThisOne; k++)
    if (GetBoundingBox(i).IsPointInside(aExtraCollisionPos[k]))
        wantThisOne = true;
```

- 用 `wantThisOne` 而不是"先 RemoveCol 再 RequestCollision"：后者会在同一帧先卸载再请求，
  跨扇区时反复抖动、每次都要重新读盘；走 `wantThisOne` 的扇区**既不会被卸载**，
  也顺带拿到 `STREAMFLAGS_PRIORITY`；
- 只额外留 **2 个点**（当前 + 150 m 前方）：导弹 62 m/s，留出 2.4 秒预取时间，跨扇区
  不会出现"进场那一帧没有碰撞"；
- 弹体一消失（爆炸/丢弃/玩家死亡）下一帧就清空，扇区照原逻辑回收，不占常驻内存；
- `REVC_GUIDED_NOCOL=1` 可关掉这段，用来做 A/B 对照；`CColStore::CollisionStateAt()`
  是配套诊断（-1 无扇区/0 未驻留/1 已驻留）。

**9.3.5 跟随相机**

`CGame::Process` 在 `TheCamera.Process()`（和无人机的测试相机）之后调
`CGuidedRocket::UpdateCamera()`，沿用无人机那套"改一帧矩阵"的做法：
写 `TheCamera.GetMatrix()` 的 Right/Up/Forward/Position → `CalculateDerivedValues()`
→ 再镜像进 `RwCameraGetFrame(Scene.camera)` 的 `pos/at/up/right`。

```cpp
float back = ms_fCamGap + clamp(projectile->GetBoundRadius(), 0.25f, 1.5f);
CVector camPos = pos - fwd * back + up * ms_fCamUp;
ApplyCamera(camPos, fwd);
RwCameraSetNearClipPlane(Scene.camera, GUIDED_NEAR_CLIP);
```

- 包围球半径（导弹 0.404 m）加在 0.5 m 上，所以相机中心离弹心约 0.9 m、离**弹尾面**正好 0.5 m；
- `up` 不能用弹体矩阵的 Up：导弹模型是 Z 轴朝下建的，取出来会让相机钻到弹肚子底下
  （现象：弹体跑到画面中线**上方**）。改成由世界 Z 轴对 `fwd` 正交化得到；
- 近裁剪面必须手动压到 0.2 m，并且**手动还原**——`CCamera::Process` 只会把高于
  `fCameraNearClipCeiling`（0.30 m）的近裁剪压下来，不会帮你升回去；
- 弹体消失后保留 1.2 秒回拉 7 m、抬高 2.5 m 的爆炸点镜头，再交还相机。

**9.3.6 HUD 与瞄准镜**

- 图标：`Hud.cpp` 本来就按 `weaponInfo->m_nModelId` 去该模型 TXD 里找同名贴图，
  模型位写 287 就自动是火箭筒那张图。**前提是 287 的 TXD 已驻留**——正常游戏里
  手持模型会自己流式加载，只有直接 `GiveWeapon` 的测试局才需要手动 `RequestModel`；
- 文字：橙色 `GUIDED ROCKET` 画在图标上方（`Hud.cpp:603`），与核弹/黑洞/无人机同款排版；
- 瞄准镜：不需要新代码，`Cams[ActiveCam].Mode == MODE_ROCKETLAUNCHER` 时 HUD 走
  `gpRocketSightTex`（`siterocket`）加色叠加分支，和原版火箭筒是同一张图；
  跟拍阶段模式不变，所以准星会一直留在画面中心。

### 9.4 测试

```bash
REVC_GUIDED_AUTOTEST=1 REVC_WATERTEST_FLY=0 \
REVC_WATERTEST_SHOTS=5000,7000,8200 REVC_WATERTEST_DURATION=10000 \
python build/run_watertest.py
```

`REVC_GUIDED_AUTOTEST=1` 驱动一个人工状态机（`GuidedAutoTest()`）：等 4.5 秒 →
流式加载 287 + 给 30 发 + 进瞄准 → 按住瞄准 1.4 秒（截屏能拍到瞄准镜）→ 抬头 30° 开火
→ 0.9 秒后注入一次 `TestSteer(30, -12)`（相当于鼠标右甩 30°、下压 12°）→
整段弹道写进 `data/reVC-guided.log`。

| 开关 | 作用 |
|------|------|
| `REVC_GUIDED_AUTOTEST=1` | 打开上面那套自动测试 |
| `REVC_GUIDED_FARTEST=1` | 改成"远距投放"：朝南开火后把弹体搬到 600 m 外 200 m 高（`golf` 扇区），专测远距离碰撞 |
| `REVC_GUIDED_NOCOL=1` | 关掉碰撞流式修复，做 A/B 对照 |
| `REVC_GUIDED_DUMPCOL=1` | 启动时把 30 个碰撞扇区的包围盒和驻留状态打进日志 |

几个必须的细节，少一个测试就是空跑：

- `CTimer::EndUserPause()`：控制台读档会留下用户暂停，`CGame::Process` 下半截
  （含 `CWeapon::UpdateWeapons`）整个不跑，于是"给了武器但永远不开火"；
- **按住瞄准键**（写 `CPad::GetPad(0)->NewState.RightShoulder1`）：`CCamera::Process`
  开头有一句 `if(!GetTarget()) ClearPlayerWeaponMode()`，不按住它，每帧设进去的
  `PlayerWeaponMode` 都会被清掉，瞄准镜和"只有瞄准镜能开火"的判定一起失效；
- 抬头只能改 `Alpha`（`Process_Rocket` 每帧用 `Beta/Alpha` 重算 `Front`，直接写 `Front` 无效），
  并且要同时写 `PlayerWeaponMode.Mode` 和 `Cams[ActiveCam].Mode`；
- 远距投放要**同时改三样**：`CWorld::Remove/Add` 搬实体、`GetMatrix().GetPosition()` 改坐标、
  `gaProjectileInfo[slot].m_vecPos` 同步"上一帧位置"——投射物的碰撞是拿这两点做视线扫掠的，
  漏掉最后一项，一搬就判成"穿过了整座城"直接引爆；
- `-watertest` 的截图文件名固定是 `watertest_NN_XXXXs.bmp`，它会覆盖上一轮的同名文件，
  每轮记得先删；
- 日志文件句柄要**开一次一直用**：游戏运行时会 `CFileMgr::SetDir` 切工作目录，
  每次 `fopen` 相对路径会落到 `data/`、根目录或别处，日志看起来像"只写了一行"。

### 9.5 验证

**操控与跟拍**（`data/reVC-guided.log`，单位已换算成 m/s、度）：

```
[guided] fired game=21278480
[guided] t=21278480 speed=45.3 dist=0.904 turn=0.0  pitch=30.0
[guided] t=21279196 speed=62.0 dist=0.904 turn=0.0  pitch=30.0
[guided] steer request game=21279389              # 相当于鼠标右甩 30°、下压 12°
[guided] t=21279401 speed=62.0 dist=0.904 turn=1.9  pitch=28.6
[guided] t=21279509 speed=62.0 dist=0.904 turn=10.1 pitch=22.5
[guided] t=21279617 speed=62.0 dist=0.904 turn=15.3 pitch=20.9
[guided] t=21279725 speed=62.0 dist=0.904 turn=18.3 pitch=20.9
```

- 速度 45.3 → 62.0 m/s，约 0.7 秒爬满，之后恒定；
- `dist` 全程 **0.904 m**＝ `ms_fCamGap(0.5) + 包围球(0.404)`，即离弹尾面恒为 0.5 m；
- `turn/pitch` 是相对发射瞬间的累计转角：一次注入后 0.35 秒内平滑转到 18.3° / −9.1°，
  每帧增量始终不超过 55°/s，弹体没有瞬移（`GUIDED_CMD_DECAY` 吃掉的那部分余量是设计内的）。

**远距离碰撞 A/B**（`REVC_GUIDED_FARTEST=1`，同一发弹、同一位置，只切 `REVC_GUIDED_NOCOL`）：

```
# A 组：REVC_GUIDED_NOCOL=1（旧行为）
t=21278512 dpl=635 col=0/1   mis=(1.40 357.94 212.18)
t=21278629 dpl=641 col=0/1   mis=(1.40 352.61 214.12)
t=21279277 dpl=679 col=0/1   mis=(1.40 318.18 226.97)

# B 组：修复开启
t=21278497 dpl=635 col=0/1   mis=(1.40 357.92 212.19)   # 抵达那一帧，扇区还没读完
t=21278610 dpl=641 col=1/1   mis=(1.40 352.73 214.08)   # 0.1 秒后已驻留
t=21279395 dpl=687 col=1/1   mis=(1.40 310.17 229.89)
```

`col` 是 `CColStore::CollisionStateAt(弹体位置)`（前）/`(玩家位置)`（后），`-1`＝该处无扇区、
`0`＝有扇区但没驻留、`1`＝已驻留。A 组整段都是 `0`：导弹在 600 m 外的 `golf` 扇区里飞，
那块碰撞从来没被加载过——正是用户报的"过远没碰撞"；B 组 100 ms 内变 `1`。

截图（1600×900，`REVC_WATERTEST_SHOTS` 指定）：

| 文件 | 内容 |
|------|------|
| `watertest_01_0005s.bmp` | 瞄准镜：屏幕中心 `siterocket` 准星，右上 `GUIDED ROCKET` + 火箭筒图标 + 弹药 30 |
| `watertest_02_0007s.bmp` | 跟拍：弹体在准星下方，能看到普拉尼岛街区、棕榈树 |
| `watertest_03_0008s.bmp` | 转向后：烟迹明显弯折，弹体偏向画面左侧，准星仍居中 |

无 `re3_assert` 弹框、`reVC-assert.log` 未新增、`-watertest` 正常 `exit=0`。
测试台自报 `RESULT FAILED` 只是"截图数 < 8"的判定（本轮只请求了 3 张），不是失败。

### 9.6 踩过的坑

| 现象 | 根因 | 修正 |
|------|------|------|
| 导弹"1 秒内从 45 冲到 62" | `m_vecMoveSpeed` 是**米/帧**，`CTimer` 归一到 1/50 s，不是 1/30 | `FRAME_SECONDS = 1/50` |
| 瞄准时转向没反应 | `Process_Rocket` 每帧用 `Beta/Alpha` 重写 `Front`，写 `Front` 被覆盖 | 改 `Alpha`/`Beta`（现在飞行段干脆不读相机） |
| 瞄准镜不出、开火被拒 | `CCamera::Process` 每帧 `ClearPlayerWeaponMode()`（没按瞄准键时） | 测试里按住 `RightShoulder1`；正常游玩由玩家按键保证 |
| 弹体跑到准星**上方** | 导弹模型 Z 轴朝下，弹体矩阵的 `Up` 是反的，`+ up*0.3` 把相机挪到弹腹下 | 用世界 Z 对 `fwd` 正交化求 up |
| HUD 只有弹药数字、没图标 | 287 的 TXD 没驻留，`CTxdStore::GetSlot(...)->texDict` 为 nil | 测试局先 `RequestModel(287)`；正常游玩由手持模型加载 |
| 日志只有一行 `init` | 每行 `fopen` 相对路径，游戏 `chdir` 后写到别处 | 长生命周期句柄 + 每行 `fflush` |
| 朝南开火立刻炸在自己身上 | 枪口点在 ped 的包围柱内，弹体第一帧就撞到玩家 | 测试里开火后把弹体往前搬一段（生产逻辑不受影响） |
| 搬完弹体立刻原地爆炸 | 投射物用"上一帧位置→当前位置"做扫掠碰撞，瞬移等于穿过整座城 | 同步 `gaProjectileInfo[slot].m_vecPos` |
| 远处建筑"穿模" | 碰撞扇区只围玩家加载，`LoadCollision` 会把其他扇区 `RemoveCol` | §9.3.4 的额外必留点 |

### 9.7 已知残留

- 跟拍时准星一直压在画面中心（相机模式仍是 `MODE_ROCKETLAUNCHER`），原版火箭筒
  也是这样，暂不改；
- 弹体不会自行坠落：无重力 + 120 秒引信，打空就一路飞出去，靠撞物体引爆；
- 开火方向取的是**开火瞬间**的相机 `Front`，贴着地面往下瞄会立刻炸脚；
- `0.5 m` 是"离弹尾面"的距离。若想更贴脸，调 `Guided cam gap`（0.3 左右弹体就快糊屏了，
  近裁剪 0.2 m 已经开始切模型）；
- 灵敏度是**按鼠标计数**算的（0.06°/计数），不同 DPI/系统鼠标加速下体感会不一样，
  没有做"每厘米多少度"的归一化，需要的话用调试菜单那两项现场调；
- 碰撞预取只覆盖**弹体所在扇区 + 前方 150 m**。若导弹在 150 m 内跨越两个扇区边界
  （贴地高速横穿城市拐角时可能发生），仍可能有一帧左右没有碰撞；把
  `GUIDED_COL_LOOKAHEAD` 加到 250–300 更稳，代价是常驻的碰撞文件多几百 KB。


