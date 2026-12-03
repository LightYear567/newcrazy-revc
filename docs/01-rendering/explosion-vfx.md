# 爆炸/烟雾 8 km 可见性方案

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 代码基线：`reVC-HunterTest.exe` md5 `6a3b32260065c2fe8de41ae0e44c6e4c`
> 官方 `reVC.exe` 全程未改动：md5 `e59b548a60ef9e0d1ff834f497961c84`
> 日期：2026-11-10
> 关联：`docs/07-gameplay/wanted-and-apache.md` §8.5 远景特效 v1.8/v2.0

---

## §0 TLDR

现象：游戏内爆炸/烟雾特效超过约 50 m 就不绘制，8 km 远景打击看不到任何爆炸。

根因是三层门限叠加，**不是**场景/天空/水面/光照层遮挡：

1. **创建距离被读档路径重置**：`CGame::InitialiseWhenRestarting()` 在
   `CWeapon::InitialiseWeapons()`（内部 `CDrone::Initialise` / `CArtillery::Initialise`
   把爆炸/烟/焰的 `m_fCreateRange` 改成 2000–8500 m）之后又调用
   `CParticle::ReloadConfig()`，后者从 `data/particle.cfg` 重读全部粒子参数，把创建距离
   打回原版 85–200 m。实际游戏里远景粒子根本没有创建。
2. **手雷/火箭初始火球只在 40 m 内生成**：`CExplosion::AddExplosion` 的
   `EXPLOSION_GRENADE` / `EXPLOSION_ROCKET` 分支有
   `Distance(pos, TheCamera.GetPosition()) < 40.0f` 门限；超过 40 m 只剩
   `drawDist` 80–120 m 的 corona，超过 120 m 完全不可见。
3. **渲染端**：`CParticle::Render` 用 `CalcScreenCoors(..., true)`，粒子在 8000 m
   远裁剪处直接返回失败；8 km 处 20–30 m 的火球只有约 2.3 px；`FIREBALL` 的
   fade-to-black 约 0.2 s、`FIREBALL_SMOKE` 的 alpha 约 1 s 就淡完，远景只剩一帧点。

修复后：爆炸/烟雾相关的 13 种粒子创建距离统一 8500 m，并在每次
`ReloadConfig()` 后重新应用；渲染对远景效果**绕开 far clip**、保证最小 26 px
屏幕高度、放缓远景淡出；粒子池保留 25% 给近景；天空/水面/灯光层经验证不遮挡粒子。

---

## §1 根因与代码证据

### 1.1 读档重置创建距离（主因）

调用链（2026-11-10 源码）：

| 位置 | 行为 |
|------|------|
| `src/core/Game.cpp:678` | `CWeapon::InitialiseWeapons();` |
| `src/weapons/Weapon.cpp:85-87` | `CArtillery::Initialise(); ... CDrone::Initialise();` |
| `src/weapons/Drone.cpp:116-132` | 10 种爆炸/烟/焰 `m_fCreateRange = SQR(8500)` |
| `src/weapons/Artillery.cpp:50-58` | 炮击烟 `2000 m`、火球/焰 `600 m` |
| `src/core/Game.cpp:708` | `CParticle::ReloadConfig();` ← **把上面全部重置** |
| `src/render/ParticleMgr.cpp:24-55` | 从 `DATA/PARTICLE.CFG` 重读，默认 85–200 m |

`particle.cfg` 原始值（节选）：`FIREBALL 200`、`EXPLOSION_* 200`、
`CARFLAME 100`、`FIREBALL_SMOKE/CARFLAME_SMOKE/ENGINE_SMOKE2 85`。
因此每次读档/开局后，远景爆炸/烟雾的 `AddParticle` 直接返回 `nil`。

**修复**：`src/render/Particle.cpp` 新增 `CParticle::ApplyFarEffectConfig()`，在
`ReloadConfig()` 末尾无条件重新应用 8500 m（同时覆盖初始化和重开两条路径）。
修复后 `reVC-watertest.log` 在 500/2000/8000 m 均记录到 `fireball=1 smoke=1`。

### 1.2 40 m 初始火球门限

修复前 `src/weapons/Explosion.cpp:165`（手雷）与 `:225`（火箭）：

```cpp
if (Distance(explosion.m_vecPosition, TheCamera.GetPosition()) < 40.0f)
    CParticle::AddParticle(PARTICLE_EXPLOSION_LFAST, ...);
```

40–120 m 还能看到 corona，>120 m（corona `drawDist`）就完全无视觉。
**修复**：删除两处距离判断，由粒子创建距离统一门控；手雷的 gunship 额外 6 发火球
保留原逻辑。

### 1.3 渲染端距离/尺寸/淡出

`src/render/Particle.cpp`（修复前）：

- `CalcScreenCoors(pos, ..., true)`：`out->z >= CDraw::GetFarClipZ()` 即
  `return false`（`src/render/Sprite.cpp:28`）。远裁剪 8000 m，8 km 边缘必丢。
- 世界单位尺寸不随距离补偿：20 m 火球在 8 km 约 2.3 px。
- `FIREBALL`：`m_nFadeToBlackTimer = -10`，约 0.2 s 淡黑；
  `FIREBALL_SMOKE`：alpha 128、每帧 -2，约 1 s 淡完。

**修复**：见 §2。

### 1.4 场景/天空/水面/光照层检查结论

帧顺序（`src/core/main.cpp`）：

```
RenderScene():  CClouds::Render()（天空/云，ZTEST/ZWRITE OFF）
                → 世界/道路 → CWaterLevel::RenderInfiniteOcean/Water（ZWRITE OFF）
                → MapLights3D::Render()（加性，ZWRITE OFF）
RenderEffects(): CGlass → CSpecialFX → CShadows → CCoronas → CParticle::Render()
```

- 天空：`Clouds3D` 入口 `D3DRS_ZENABLE/ZWRITEENABLE=FALSE`，退出恢复；
  `CClouds::Render` 也是 `ZWRITE FALSE / ZTEST FALSE`。
- 水面：`Water3D` / 无限海面均 `ZWRITE=FALSE`，平面反射使用独立相机与 RT，
  主相机 backbuffer/depth 未被镜像通道污染（`Water3D::RenderPlanarReflection`）。
- 灯光：`MapLights3D` 为加性实例层，`ZWRITE=FALSE`；`Traffic3D` 相同。
- 粒子在所有上述层之后绘制；本次又在 `CParticle::Render()` 入口显式
  `ZTEST=TRUE`，防止其它层状态泄漏。

结论：**这些层不会覆盖远景粒子**。能挡住的只有真实世界几何（建筑/山体/地形），
这属于正确遮挡。测试截图里 8 km 效果位于水线以上、天空之前，正常显示。

---

## §2 改动清单

### 2.1 `src/render/Particle.cpp` / `Particle.h`

1. 远景创建距离集合（13 种）：`SMOKE`、`FIREBALL`、
   `EXPLOSION_MEDIUM/LARGE/MFAST/LFAST`、`ENGINE_SMOKE`、`ENGINE_SMOKE2`、
   `CARFLAME`、`CARFLAME_SMOKE`、`FIREBALL_SMOKE`、`ROCKET_SMOKE`、`HELI_DEBRIS`；
   其中除 `HELI_DEBRIS` 外的 12 种同时参与下面的渲染补偿与远景淡出处理。
2. `ApplyFarEffectConfig()`：统一 `m_fCreateRange = SQR(8500)`；在
   `ReloadConfig()` 末尾调用，修掉 §1.1 的重置。
3. `AddParticle()`：
   - 只计算一次 `fDistToCameraSqr`；
   - 距离 > 400 m 的远景效果放缓 fade-to-black（÷4），烟雾停止 alpha 淡出并把
     alpha 提到 ≥150，保证 8 km 的烟柱能活到几秒；
   - 新增 `ms_nNumFree` 空闲粒子计数：远景非爆炸类粒子在池剩余 <25% 时直接丢弃，
     把粒子池留给近景爆炸。
4. `CParticle::Render()`：
   - 入口显式 `ZTEST=TRUE`；
   - 远景类型 `CalcScreenCoors(..., false)` 绕开 far clip，并把 `coors.z` 钳到
     `farClip * 0.999`，保证 Im2D sprite 的屏幕 z 落在 [0,1]；
   - 屏幕高度不足 26 px 时按比例放大（上限 256×），远景不再是一两个像素。
5. `Update()`：`FIREBALL` 的 `HEATHAZE` 只在相机 200 m 内生成，避免 8 km 火球
   触发覆盖全屏的屏幕空间热扰动。

### 2.2 `src/weapons/Explosion.cpp`

删除手雷/火箭初始火球的 `< 40.0f` 相机距离门限（§1.2）。

### 2.3 `src/core/main.cpp`

新增 `FxTestTick()`，只在 `REVC_FXTEST` 环境变量存在且走 `-watertest` 时启用：
沿相机前方 50/500/2000/8000 m 生成 `FIREBALL` + `FIREBALL_SMOKE`，并记录
创建结果、屏幕坐标、原始像素高度与 viewZ。正常启动与其它自动测试不受影响。

---

## §3 测试方法（启动直接进关卡）

沿用文档 §12.36 的 `-watertest`：正常存档链加载第 1 个存档
（`userfiles\GTAVCsf1.b`），自动开 player 飞行、升到 140 m、抓 8 张游戏后缓冲
截图、31 s 自动退出，不抓桌面、不注入键鼠。

```bat
python build/run_build.py
set REVC_FXTEST=1
set REVC_WATERTEST_HOUR=12
python build/run_watertest.py
```

`REVC_WATERTEST_HOUR=12` 只用于把光照固定在正午，便于截图对比。

日志节选（`reVC-watertest.log`）：

```
PLAYING ped=(1.4 960.7 11.2) cam=(-0.9 960.2 12.8) inVehicle=0 level=1
FXTEST dist=50   fireball=1 smoke=1 onScreen=1 screen=(886,-2224) rawH=416.22px viewZ=43   far=8000
FXTEST dist=500  fireball=1 smoke=1 onScreen=1 screen=(826,176)  rawH=36.54px  viewZ=493  far=8000
FXTEST dist=2000 fireball=1 smoke=1 onScreen=1 screen=(774,350)  rawH=9.04px   viewZ=1990 far=8000
FXTEST dist=8000 fireball=1 smoke=1 onScreen=1 screen=(725,393)  rawH=2.26px   viewZ=7953 far=8000
DETECT_3S OK ped=(1.4 960.7 143.4) cam=(-2.2 960.4 145.0) hp=100 fps=75.4
SHOT watertest_01_0003s.bmp OK readback=24ms write=8ms
...
SHOT watertest_08_0028s.bmp OK readback=23ms write=9ms
AUTO_EXIT after 31010ms
RESULT OK
```

稳定后 8000 m 行固定为 `rawH=2.31px viewZ=7777`；渲染补偿后约 26 px。
（首帧 50 m 的 `screen.y=-2224` 是相机还在爬升/转向，后续截图四组效果都在 y≈258。）

### 证据文件

- `watertest_02_0005s.bmp` … `watertest_08_0028s.bmp`（1600×900，游戏内截图）
- `build/farfx_shots_noon/fxtest_annotated_crop.png`（8000/2000/500/50 m 四条烟柱标注图）
- `reVC-watertest.log`（FXTEST / DETECT / SHOT / AUTO_EXIT 全记录）

截图中四条烟柱从左到右对应 8000/2000/500/50 m；8000 m 烟柱清晰可见，
且位于水线以上、没有被天空/水面/灯光层覆盖。

---

## §4 验证状态

| 项目 | 结果 |
|------|------|
| 编译 | 0 error / 0 warning（最终版；Debug amd64 D3D9） |
| 自动测试 | `DETECT_3S OK`，8 张截图，`RESULT OK`，exit=0 |
| 8000 m 粒子创建 | `fireball=1 smoke=1`（修复前应被 85–200 m 门限拒绝） |
| 8000 m 渲染 | rawH 2.31 px → 最小 26 px；截图可见烟柱 |
| 层遮挡 | 天空/水面/灯光均在粒子之前且 ZWRITE=OFF；截图无覆盖 |
| FPS | 测试场景约 68–75 fps（与修复前同档） |
| 稳定性 | `reVC-crash.txt` 未更新（仍为 2026-11-10 01:41），`reVC-assert.log` 未更新 |
| 官方 exe | `reVC.exe` md5 `e59b548a60ef9e0d1ff834f497961c84`，未改动 |

---

## §5 风险与回退

1. **全局创建距离**：读档后 `SMOKE/ENGINE_SMOKE/ENGINE_SMOKE2` 等也会在 8.5 km 内
   创建。实际车辆只在玩家附近流式加载（真实载具池有限），且新增 25% 池保留策略：
   远景非爆炸类粒子在池紧张时先丢弃，优先保障近景爆炸。
2. **远景烟雾更持久**：>400 m 的烟停止 alpha 淡出，可能增加同屏粒子数；已有池保留
   与 8500 m 上限约束。若大范围纵火出现掉帧，优先缩短远景烟雾 lifespan 或降低
   150 的 alpha 下限。
3. **最小 26 px 是观感取舍**：极小的原版烟团在 400–800 m 会被放大到 26 px，
   看起来比原版“更明显”。需要更克制时调 `PARTICLE_FAR_FX_MIN_PIXELS`。
4. **far clip 边缘**：粒子本身绕开 8000 m far clip，但其背后的世界几何仍按 8000 m
   裁剪；8 km 目标若正好贴边，背景可能缺失，效果本体仍在。
5. **遮挡语义**：远景 billboard 用中心点深度做 z-test，正前方有建筑/山体时仍会被
   正确遮住；不会出现“穿墙可见”的远景特效。
6. **测试开关**：`REVC_FXTEST` 仅测试用；正常启动不设置即无任何行为变化。

**备份**：改动前源码在 `_backup/farfx-20261110/`
（`Particle.cpp`、`Particle.h`、`Explosion.cpp`、`main.cpp`）。
回退时覆盖回这四个文件并重新 `python build/run_build.py`。

---

## §6 文件索引

| 文件 | 改动 |
|------|------|
| `src/render/Particle.cpp` | §2.1 远景范围重应用、远景淡出、池保留、far clip 绕行、26 px 补偿、heathaze 门控、显式 ZTEST |
| `src/render/Particle.h` | `ms_nNumFree`、`ApplyFarEffectConfig()` 声明 |
| `src/weapons/Explosion.cpp` | 删除手雷/火箭初始火球 40 m 门限 |
| `src/core/main.cpp` | `FxTestTick()` + `REVC_FXTEST` 测试钩子 |
| `_backup/farfx-20261110/` | 改动前源码备份 |

---

## §7 版本记录

| 版本 | 日期 | 内容 |
|------|------|------|
| v1.0 | 2026-11-10 | 首次整理：定位 `ReloadConfig` 重置远景创建距离、40 m 初始火球门限、far clip/亚像素/淡出三层门限；实现 8500 m 创建范围重应用、远景最小 26 px 渲染、绕开 far clip、远景烟雾保持 alpha、粒子池 25% 保留；新增 `REVC_FXTEST` 自动测试；`-watertest` 正午 8 km 截图验证通过；交付 `reVC-HunterTest.exe` md5 `6a3b32260065c2fe8de41ae0e44c6e4c` |
