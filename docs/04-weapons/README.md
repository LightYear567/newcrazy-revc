# 武器模块总览

在原版 GTA VC 的武器体系上新增了 **8 种武器类型**，并修掉了一个把玩家卡死的
对象池 bug。所有新武器都走原版的「投掷/引信」或「瞄准/射线」链路，不另起一套。

---

## §0 TLDR

| 武器 | 类型枚举 | HUD | 一句话 | 详细文档 |
|------|----------|-----|--------|----------|
| 核弹 | `WEAPONTYPE_NUCLEAR` | `NUCLEAR BOMB` | 蓄力投掷，500 m 伤害 / 5000 m 特效 / 20 s | [nuclear-bomb.md](nuclear-bomb.md) |
| 空投核弹 | `WEAPONTYPE_NUCLEAR_AIRDROP` | `NUCLEAR AIRDROP` | 呼叫 15 架运输机，1000 m 高度人字形，各投 1 枚 | [nuclear-airdrop.md](nuclear-airdrop.md) |
| 无人机雨 | `WEAPONTYPE_DRONE_RAIN` | `DRONE RAIN` | 50 m 圆盘内 10 架无人机，2 s 间隔到达 | [drone-rain.md](drone-rain.md) |
| 黑洞手雷 | `WEAPONTYPE_BLACKHOLE` | `BLACK HOLE` | 直径 3 m 黑洞，9 m 吸入，10 s，可多洞互相绕转合并 | [blackhole-grenade.md](blackhole-grenade.md) |
| 蓝圈炸弹 | `WEAPONTYPE_BLUEBOMB` | `BLUE BOMB` | 300 m 蓝球，球内每秒 100 伤害 | [../07-gameplay/wanted-and-apache.md](../07-gameplay/wanted-and-apache.md) §16 |
| 无人机 | `WEAPONTYPE_DRONE` | `DRONE` | 5000 m 高空客机 10 s 准时命中标记点 | [../07-gameplay/wanted-and-apache.md](../07-gameplay/wanted-and-apache.md) §20 |
| 制导火箭 | `WEAPONTYPE_GUIDEDROCKET` | — | 手动制导，10 km 射程 | 见调试菜单 `Guided` |
| 炮击（调试） | `WEAPONTYPE_ARTILLERY` | — | 20 s 无限炮弹从 1000 m 缓降 | [../07-gameplay/wanted-and-apache.md](../07-gameplay/wanted-and-apache.md) §14 |

另有 **粘手修复**：手雷投出几个后扔不出去，根因是对象池被掉落物塞满，
与武器状态机无关 → [grenade-sticky-fix.md](grenade-sticky-fix.md)

---

## §1 新增一把武器的接线清单

按顺序做，漏一步的表现写在右边。全部新增类型集中在 `src/weapons/WeaponType.h`
（当前 `WEAPONTYPE_TOTALWEAPONS = 45`）。

| # | 位置 | 做什么 | 漏了会怎样 |
|---|------|--------|-----------|
| 1 | `src/weapons/WeaponType.h` | 在 `WEAPONTYPE_TOTALWEAPONS` **之前**加枚举 | 数组越界/编译失败 |
| 2 | `data/weapon.dat` | 占一个槽位，写模型 id、动画组、弹药 | 武器不出现在任何列表里 |
| 3 | `src/weapons/Weapon.cpp` `Fire*` | 按类型分发到投掷或射线分支 | 开火无反应 |
| 4 | `src/weapons/WeaponInfo.cpp` | 射程/伤害/弹药/是否投掷武器 | 手感与 HUD 弹药显示错 |
| 5 | `src/render/Hud.cpp` | HUD 文本与图标（`NUCLEAR BOMB` 用琥珀色 `CRGBA(255,190,80)`） | 显示成 `UNKNOWN` 或空白 |
| 6 | `src/core/re3.cpp` `DebugMenuPopulate()` | `Weapons → Give xxx` | 只能靠作弊码/存档拿到 |
| 7 | 动画块 | 投掷武器必须有 `WEAPONTYPE_*` 对应的动画关联 | **一开火就闪退**（蓝圈炸弹就踩过，见 07 §18） |
| 8 | 手持模型 | 投掷成功后要移除；失败时不要移除 | 手雷"粘手"（见 `grenade-sticky-fix.md`） |
| 9 | `build/reVC.vcxproj` | 新 `.cpp` 登记 | 链接期找不到符号 |

---

## §2 爆炸类武器的共同约定

- **伤害壳与特效壳分开**：核弹伤害 500 m、特效 5000 m。写代码时不要用同一个半径，
  否则要么玩家在 500 m 外被吹飞，要么 5 km 处看不到蘑菇云。
- **玩家保命**：核弹把玩家血量钳到 ≥1、20 s 内免疫爆炸伤害。任何"范围秒杀"武器
  都要先想清楚玩家怎么活下来。
- **虚拟层也要吃伤害**：`CBeachNightlife`（人群）和 `Traffic3D`（车流）是实例化的
  虚拟对象，不是 `CPed`/`CVehicle`。爆炸必须显式遍历它们的**可见记录**，
  否则会出现"真人被炸飞、旁边的纸片人站着不动"。
- **实体池**：爆炸帧不要 `CWorld::Remove/Add` 大量实体，会触发 `CPtrNode` 双释放。
  破坏系统只换几何指针，不动链表。

---

## §3 复现

```bash
# 核弹特效与全图破碎
REVC_DESTRUCTTEST=1 REVC_DESTRUCT_NUKE=1 python build/run_watertest.py

# 手雷投掷（含对象池压满的失败路径）
REVC_THROWTEST=1 python build/run_watertest.py
REVC_THROWTEST=1 REVC_THROWTEST_FILL=1 python build/run_watertest.py

# 黑洞：三洞系统 / 合并
REVC_BLACKHOLE_AUTOTEST=1 python build/run_watertest.py

# 无人机 / 无人机雨
REVC_DRONE_AUTOTEST=1 / REVC_DRONE_RAIN_AUTOTEST=1 python build/run_watertest.py
```

进游戏后的取用方式：`M` → `Weapons → Give nuclear bomb`（10 发）。

---

## §4 已知限制

- 核弹特效 20 s，期间同一场景再投核弹会有两套特效叠加（没有排队）。
- 空投核弹 15 枚在 1.5 s 内连爆，是刻意设计的错峰，不是卡顿。
- 黑洞不设同屏上限（2 倍扩容动态数组），极端情况下几十个洞会明显掉帧。
