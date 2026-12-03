# 手雷系武器「粘手」修复：投出几个后扔不出去

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 交付：`reVC-GrenadeFixTest.exe` md5 `86dccf1f9a16ea037a7e2b782b15686c`（+ 同名 pdb）
> 官方 `reVC.exe` 未改动：md5 `e59b548a60ef9e0d1ff834f497961c84`
> 日期：2026-11-18

## §0 TLDR

BLUE BOMB / BLACK HOLE / 普通手雷在「投出几个后炸弹留在手上、弹药照扣但扔不出去」，
根因不是投掷动画或武器模型状态机，而是**对象池（`NUMOBJECTS = 460`）被爆炸/球体
秒杀产生的尸体掉落物（金钱、武器拾取物）塞满**：`CProjectile` 是 `CObject`，
池满时 `new CProjectile()` 返回空，`CProjectileInfo::AddProjectile` 静默 `return false`，
而 `CWeapon::FireProjectile` 无视这个返回值照报成功 —— 弹药被扣、投掷动画播完、
`FinishedAttackCB` 依据「还有弹药」把手持模型重新挂回手里，于是手雷永远出不了手。

修复三层：

| 层 | 改动 | 效果 |
|----|------|------|
| 正确性 | `FireProjectile` 返回真实的 `AddProjectile` 结果 | 抛不出来就报失败，不再假装成功 |
| 表现 | `CPed::Attack` 仅在 `Fire()` 返回 true 时移除手持模型 | 失败的投掷不再「模型消失又出现」 |
| 容量 | 尸体掉落物在对象池剩余 < 48 时停止生成（`CreateDeadPedMoney` / `CreateDeadPedWeaponPickups`） | 给弹道/脚本对象留出保底空间，武器不再被掉落物锁死 |

## §1 根因链（实测证据）

用自建 `REVC_THROWTEST` 复现（§5）：默认存档点（Prawn Island 室内）站定，
按「握 12 帧 / 松 24 帧」循环投掷 BLUE BOMB。日志节选：

```
POOL give objects used=370/460 free=90          ← 开局对象池余量
PROJ ok slot=0 ... ok=1  ← #1 正常
...
objects used=436/460 free=24
objects used=450/460 free=10
POOL ctor-nil objects used=460/460 free=0       ← #7 起对象池满
FIRE #7 type=37 power=0.000 state=0 ammo=93 clip=4 fired=1
FIRE #8 ... ammo=92 ... fired=1                 ← 弹药照扣、动画照播、无 PROJ 行
```

池内构成（`POOLDUMP`）：

```
model 337 Money x103        model 410 package1 x100
model 383 killfrenzy x35    model 366 health x26
model 368 bodyarmour x19    model 367 adrenaline x16
...
```

即：BLUE BOMB 的 300 m 伤害球（`CBlueBomb`，100 HP/s）把半径内行人全部打死，
`CPed::CreateDeadPedMoney`（每具尸体最多 7 个金钱拾取物）与
`CPed::CreateDeadPedWeaponPickups`（每具尸体每把武器 1–2 个对象）在几秒内产生
近百个 `CObject`，把 90 个空槽吃光。

之后每次投掷：

1. `CProjectileInfo::AddProjectile` → `new CProjectile(MI_GRENADE)` →
   `CPool::New()` 池满返回 `nil` → `return false`（**无日志、无提示**）；
2. `CWeapon::FireProjectile` 丢掉了这个返回值，末尾 `return true`；
3. `CWeapon::Fire` 按成功处理：扣弹、置 `WEAPONSTATE_FIRING`；
4. `CPed::Attack` 见到手雷类武器就 `RemoveWeaponModel`；
5. 投掷动画结束 → `FinishedAttackCB`：`m_nAmmoTotal > 0` → `RemoveWeaponModel + AddWeaponModel`
   把手雷模型重新挂回手里。

净效果 = 「手雷粘在手上、弹药白扣、怎么按都扔不出去」。

BLACK HOLE 不产生掉落物（吸入是 `CWorld::Remove + delete`），单独测试时对象池稳定
（372/460），所以复现要点是 **BLUE BOMB 的 300 m 秒杀**把池子灌满；池子一旦满，
同一进程内 BLACK HOLE 与普通手雷也会一起失效——这正是「BLUE BOMB 等手雷模型的武器」的现象。

## §2 修复

### 2.1 `CWeapon::FireProjectile` 返回真实结果

```cpp
bool spawned = true;
if (!losClear) {
    if (m_eWeaponType != WEAPONTYPE_GRENADE)
        CProjectileInfo::RemoveNotAdd(...);          // 原地触发，算成功
    else if (...) spawned = CProjectileInfo::AddProjectile(...);
} else {
    spawned = CProjectileInfo::AddProjectile(shooter, projectileType, target, power);
    if (spawned) CParticle::AddParticlesAlongLine(...);  // 没弹丸就不放火焰串
}
...
return spawned;
```

抛掷物创建失败时 `CWeapon::Fire` 的 `if (fired)` 整块跳过：不扣弹药、不置
`FIRING/RELOADING`、不播音效 —— 下一帧即可重试。

### 2.2 `CPed::Attack` 只有真投出才放手

```cpp
bool weaponFired = GetWeapon()->Fire(this, &firePos);
if (weaponFired && (手雷/燃烧瓶/催泪弹/蓝圈/黑洞/遥控雷)) {
    RemoveWeaponModel(...);
}
```

失败时模型留在手里（本来也没扔出去），不再出现「手一空、下一帧又出现一颗」的假投掷。

### 2.3 掉落物保底：对象池预留 48 槽

`src/control/Pickups.cpp`：

```cpp
static const int32 OBJECT_POOL_LOOT_RESERVE = 48;
static bool ObjectPoolHasLootRoom(void) {
    return CPools::GetObjectPool()->GetNoOfFreeSpaces() >= OBJECT_POOL_LOOT_RESERVE;
}
```

- `CPed::CreateDeadPedMoney`：池余量不足直接不掉钱；
- `CPed::CreateDeadPedWeaponPickups`：池余量不足则只 `ClearWeapons()` 不掉武器。

脚本拾取物不受影响（守卫只加在这两个尸体掉落入口）。尸体掉落本身有寿命
（钱 30 s、武器拾取物 20 s），所以这层只限制「瞬时洪水」的峰值，不改变长期掉落。

## §3 验证

自建 `REVC_THROWTEST` 自动投掷（`-watertest` 载入存档 1，禁用调试飞行，合成手柄
Circle 键循环投掷，`REVC_THROWTEST_KEEPALIVE=1` 每帧回满血避免被自己的球体炸死）：

| 武器 | 投掷次数 | 弹丸成功 | 失败 | 对象池最低余量 |
|------|----------|----------|------|----------------|
| BlueBomb（`=1`） | 21 | 21 | 0 | 45 |
| BlackHole（`=2`） | 24 | 24 | 0 | 79 |
| Grenade（`=3`） | 25 | 25 | 0 | 69 |

修复前后同场景对比：

```
修复前：第 7 发起 free=0，此后 FIRE 全部 fired=1 但无 PROJ，弹药 99→79 白扣
修复后：全程 PROJ ok == FIRE，对象池稳定停在 45–48 余量（掉落物守卫生效）
```

**失败路径专项验证**：用 `REVC_THROWTEST_FILL=200` 预填金钱拾取物把池子压到 460/460：

```
FIRE #1  type=41 ... fired=0    ammo=9999 clip=9999
...
FIRE #23 ... fired=0            ammo=9999 clip=9999   ← 23 次失败投掷，弹药分毫未扣
PROJ ok slot=0 ... ok=1
FIRE #24 ... fired=1            AMMO 9999 -> 9998      ← 槽位释放后立刻恢复投掷
TICK  weapon=41 ... model=... wepModelID=270            ← 失败期间模型始终在手上
```

## §4 文件索引

| 文件 | 改动 |
|------|------|
| `src/weapons/Weapon.cpp` | `FireProjectile` 返回真实生成结果；投掷威力局部变量化（值不变）；诊断挂点 |
| `src/peds/PedFight.cpp` | `RemoveWeaponModel` 以 `Fire()` 返回值门控 |
| `src/control/Pickups.cpp` | 尸体掉落物 48 槽保底守卫 |
| `src/weapons/ProjectileInfo.cpp` | 诊断日志（模型未加载 / 池满 / 生成成功） |
| `src/core/ThrowDiag.h` / `.cpp` | `REVC_THROWTEST` 自测驱动（默认完全不生效） |
| `src/core/Game.cpp` | `CGame::Process` 中 `WaterAutoTestProcess()` 之后调用 `ThrowDiagProcess()` |
| `build/reVC.vcxproj` | 加入 `ThrowDiag.h/.cpp` |

## §5 复现 / 回归方法

```bash
# 投 BlueBomb（自动握-松循环，回血防自杀），日志 reVC-throwtest.log
REVC_THROWTEST=1 REVC_THROWTEST_KEEPALIVE=1 python build/run_watertest.py

# 换成 BLACKHOLE / 普通手雷
REVC_THROWTEST=2 ...   REVC_THROWTEST=3 ...

# 失败路径：预填 200 个金钱拾取物压满对象池
REVC_THROWTEST=2 REVC_THROWTEST_FILL=200 ...
```

日志关注 `FIRE`（`fired=`）、`PROJ ok`、`POOL`、`objects used`、`STALL`。

## §6 已知限制

- 48 槽保底只约束「尸体掉落」两个入口；脚本、其他系统若把对象池吃空，投掷仍会失败，
  但现在会**优雅失败**（不扣弹、模型不脱手），不再出现「弹药白扣的假投掷」。
- 若后续还有别的对象池吞噬源，可把 `OBJECT_POOL_LOOT_RESERVE` 调大或扩大守卫范围；
  本次未改 `NUMOBJECTS`（保持原池尺寸，避免存档/内存口径变化）。
- BLUE BOMB 本身会伤害投掷者（300 m 球、100 HP/s），实机测试建议配合回血/无敌，
  与本 bug 无关但会干扰「能扔几个」的观察。
