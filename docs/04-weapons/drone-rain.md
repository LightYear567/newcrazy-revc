# DRONE RAIN 无人机雨武器

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 交付：`reVC-HunterTest.exe` md5 `7220411b639685c6dd54df645e881e1b`
> 官方 `reVC.exe` 未改动：md5 `e59b548a60ef9e0d1ff834f497961c84`
> 日期：2026-11-10

## §0 TLDR

新增 `WEAPONTYPE_DRONE_RAIN`（武器名 `DroneRain`，HUD 文本 `DRONE RAIN`）。
一次开火在相机标记点周围 **50 m** 圆盘内生成 **10 架无人机**，按 **2 秒间隔**错峰到达；
HUD 倒计时、相机图标、武器槽、动画和爆炸/燃烧/碎片链路全部复用现有 drone。

## §1 实现

### 1.1 武器接线（复用）

| 文件 | 改动 |
|------|------|
| `src/weapons/WeaponType.h` | 新增 `WEAPONTYPE_DRONE_RAIN`，`WEAPONTYPE_TOTALWEAPONS/HEALTH = 40` |
| `data/weapon.dat` | 新增 `DroneRain CAMERA` 行：模型 292（相机）、槽位 9、弹药 10、射速 3000 ms |
| `src/weapons/WeaponInfo.cpp` | 名称表 `DroneRain`、重载/最大弹药数组、相机模型不重绑、射速 3000 |
| `src/weapons/Weapon.cpp` | 开火分支调用 `CDrone::DesignateRain()`；不播放举枪动画 |
| `src/peds/PlayerPed.cpp` | 与 DRONE 相同的相机模式/武器姿势分支 |
| `src/render/Hud.cpp` | 复用 DRONE 的蓝色武器名区域，显示 `DRONE RAIN`；图标仍为相机模型 |
| `src/core/re3.cpp` | 调试菜单 `Weapons → Give drone rain`、`Drone → Rain at crosshair` |

### 1.2 齐射

- `CDrone::DesignateRain()`：相机中心射线标记（8000 m，含建筑模型射线兜底），
  在标记点水平圆盘内均匀取 10 个目标点（半径 11–47 m，角度抖动）。
- `CDrone::LaunchRain()`：要求 10 个空打击槽（`DRONE_MAX_STRIKES=12`）后一次放出；
  每架客机在 5000 m 高度、随机方位生成。
- **到达间隔 2 s**：第 i 架飞行时间 `10 + i*2` 秒（10–28 s）。
- 齐射机体：无碰撞世界（`bUsesCollision=false`）、免爆炸伤害（`bExplosionProof=true`），
  避免 10 架互相引爆；残骸 60 s 回收。
- HUD：复用 `CDrone::DrawHud()` 的中文“无人机来袭倒计时：x 秒”，取最近一架。

### 1.3 碎片与伤害

- 每架雨点机 **10 片 `SpawnBreakupDebris` 粒子碎片**（追加、不清池），
  不走 `CFragmentDebris::Shatter` 的 Voronoi 船体碎片池；
  Voronoi 只保留给单发 drone 和航线客机，避免雨点高频调用共享池造成随机冻结。
- 爆炸伤害延迟 250 ms，在 `CDrone::Update`（`CWorld::Process` 之外）结算；
  雨天每架 **25 m 内最多 8 个行人、20 m 内最多 2 辆车**，避免大规模死亡/连锁；
  齐射跳过 stock 爆炸、持续燃烧场和残骸 cook-off。

## §2 验证状态

- **编译：0 error / 0 warning**（Debug amd64 / D3D9）。
- 按用户要求 **最后一轮取消运行时测试**，最终二进制未再跑自动回归。
- 雨点 **10 片 `SpawnBreakupDebris` 粒子碎片**路径在调试阶段连续 4/4 通过
  `-watertest`；此前会随机冻结的 append/lowPoly Voronoi 路径已从雨点移除。
- 保留风险：10 架客机在 18 s 内错峰到达，且每架有延迟伤害批次；密集城区
  的帧率/连锁爆炸需要用户实机确认。若出现异常，先看 `reVC-drone.log`。
- 交付文件：`reVC-HunterTest.exe`、`reVC-HunterTest.pdb`；官方 `reVC.exe` 未动。
- 备份：`_backup/dronerain-20261110/`（首次改动前的 9 个文件）。

## §3 文件索引

| 文件 | 改动 |
|------|------|
| `src/weapons/WeaponType.h` | 新武器枚举 |
| `src/weapons/WeaponInfo.cpp` | 名称/数组/相机模型/射速 |
| `src/weapons/Weapon.cpp` | 开火分支 |
| `src/peds/PlayerPed.cpp` | 相机模式分支 |
| `src/render/Hud.cpp` | `DRONE RAIN` 文本 |
| `src/weapons/Drone.h/.cpp` | `DesignateRain`、`LaunchRain`、50 m 散布、2 s 错峰、延迟伤害、齐射轻量档 |
| `src/vehicles/Plane.h/.cpp` | `m_bDroneRain`、每架 10 片粒子碎片、轻量燃油云、无碰撞/免爆、雨点跳过 Voronoi Shatter |
| `src/vehicles/PlaneFracture.h/.cpp` | append/lowPoly 碎片池与 `order[]` 越界修复（雨点已不使用，保留给其他调用者的默认路径） |
| `data/weapon.dat` | DroneRain 武器行 |
| `src/core/re3.cpp` | 调试菜单入口 |
| `src/core/Game.cpp`、`src/core/main.cpp` | `REVC_RAIN_DIAG` 阶段诊断（仅环境变量启用） |
