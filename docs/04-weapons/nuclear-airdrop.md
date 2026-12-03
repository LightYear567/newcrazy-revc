# NUCLEAR AIRDROP 空投核弹武器

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 交付：`reVC-NuclearAirdropTest.exe` md5 `e0fef098f096c5be3086a3fda7999174`（pdb 同名同目录）
> 历史：300 m 爆高版 `fcde9afe…`；50 m 爆高首版 `b50de588…`（补字体样式后为此版）
> 官方 `reVC.exe` 未改动：md5 `e59b548a60ef9e0d1ff834f497961c84`
> 旧测试版未改动：`reVC-HunterTest.exe` `48208e2d…`、`reVC-NuclearTest.exe` `5cc84bb0…`、`reVC-GrenadeFixTest.exe` `86dccf1f…`
> 日期：2026-11-19

## §0 TLDR

新增 `WEAPONTYPE_NUCLEAR_AIRDROP`（武器名 `NuclearAirdrop`，HUD 文本 `NUCLEAR AIRDROP`，
模型复用相机 292）。呼叫方式与无人机武器完全一致：Target 键进入瞄准镜，开火即向镜头
中心命中的地点呼叫编队。

- **15 架运输机**：人字形 1+2+3+4+5，随机方向，**高度 1000 m**（相对标记点），
  编队中心线**精确穿过标记点**（x/y 误差 0，与帧率无关）。
- 每架飞机飞越标记点垂线时**自动投放 1 枚核弹**，共 15 枚；炸弹从 1000 m 竖直下坠，
  在**离地 50 m** 空爆；每枚带 0~0.45 s 随机延迟，加上 5 排 0.23 s/排的天然错峰，
  15 朵蘑菇云在约 1.5 s 内连续炸开。
- HUD：右上角武器名带**炸弹图标**（相机模型本身没有图标，借用 270 炸弹图标）；
  屏幕底部显示 `NUCLEAR IMPACT  N` 倒计时，从呼叫一直数到下一次爆炸。
- 爆炸复用 `CNuclearBomb`：伤害/击飞半径 500 m、玩家击飞保命、虚拟人群/车流参与；
  每朵云特效 5000 m / 20 秒。

需求对照：

| 需求 | 实现 | 参数 |
|------|------|------|
| 用无人机瞄准镜呼叫 | 武器类型 `CAMERA`，`Designate()` 调 `CDrone::AcquireCameraMark` | 8000 m 射线 |
| 人字形 1+2+3+4+5 | 5 排，第 r 排 r+1 架，共 15 架 | 横向半间距 52 m |
| 随机方向 | 每次呼叫随机方位角 | `0 ~ 2π` |
| 高度 1000 m | 编队 z = 标记点 z + 1000 | — |
| 必须正好经过标记点上空 | 编队长机地面航迹精确穿过标记点；炸弹 x/y = 标记点 + 编队横向偏移 | 帧率无关 |
| 自动丢下 15 枚核弹 | 每架飞越垂线时触发 1 枚 | 5 排错峰 0.23 s/排 |
| 离地 50 m 爆炸 | 在炸弹正下方取地面高度 + 50 m | 至少留下 100 m 下落 |
| 爆炸时间略微差异 | 每枚 0~0.45 s 随机延迟 + 排间时间差 | 总错峰约 1.5 s |

## §1 操作与测试

1. 用 **`reVC-NuclearAirdropTest.exe`** 启动游戏。
2. 按 `M` → `Weapons` → `Give nuclear airdrop`（5 发，预加载 `MI_AIRTRAIN`）。
3. 按 Target 键进入瞄准镜，把中心对准目标地面/楼顶，开火：编队呼叫成功才扣弹药；
   模型未加载完成的第一次开火只触发请求，不扣弹药。
4. 也可以：`Nuclear airdrop` → `Drop ahead`（在玩家前方 250 m 地面直接呼叫）、
   `Clear formation`（清掉当前编队与尚未爆炸的炸弹）。
5. 时间线（从开火算）：约 3.8 s 后长机飞越标记点并投弹（编队从 900 m 外进入），
   约 17.7 s 第一枚核弹在 50 m 高度爆炸（950 m 下落约 13.9 s），最后一枚约 1.5 s 后爆炸。
   屏幕底部 `NUCLEAR IMPACT  N` 从呼叫起持续倒计时。
6. 日志（游戏根目录 `reVC-nuclear.log`）：每次呼叫追加一行
   `airdrop game=... target=(...) bearing=... planes=15 alt=1000 ...`，
   每枚核弹爆炸沿用原有 `detonate ...` 行（15 行，可核对命中数/玩家保护）。

## §2 参数表

`src/weapons/NuclearAirdrop.cpp` 顶部集中定义：

| 常量 | 值 | 含义 |
|------|-----|------|
| `AIRDROP_ALTITUDE` | 1000.0 m | 编队相对标记点的高度 |
| `AIRDROP_SPEED` | 240.0 m/s | 编队速度（864 km/h） |
| `AIRDROP_ROWS` | 5 | 排数（1+2+3+4+5） |
| `AIRDROP_PLANES` | 15 | 飞机/炸弹数量 |
| `AIRDROP_ROW_GAP` | 55.0 m | 排间沿航向间距 |
| `AIRDROP_LATERAL_GAP` | 52.0 m | 同排相邻飞机间距 |
| `AIRDROP_LEAD_DISTANCE` | 900.0 m | 长机出生点在标记点之前多远 |
| `AIRDROP_TAIL_DISTANCE` | 1800.0 m | 飞过标记点多远后回收 |
| `AIRDROP_BURST_ALTITUDE` | 50.0 m | 离地爆炸高度 |
| `AIRDROP_GRAVITY` | 9.81 m/s² | 炸弹下坠加速度 |
| `AIRDROP_JITTER_SECONDS` | 0.45 s | 每枚爆点的随机延迟上限 |
| 射速 | 8000 ms | `WeaponInfo.cpp` 覆盖相机动画推导值 |
| 弹药 | 10（dat）/ 5（debug 发放） | 每次呼叫 1 发 |

## §3 实现

### 3.1 文件

| 文件 | 改动 |
|------|------|
| `src/weapons/NuclearAirdrop.h/.cpp` | 新模块：编队、投放、空爆调度 |
| `src/weapons/WeaponType.h` | `WEAPONTYPE_NUCLEAR_AIRDROP`；`TOTALWEAPONS = HEALTH = 44` |
| `src/weapons/WeaponInfo.cpp` | 名称、弹药数组扩 1、射速 8000、模型 292 不重绑 |
| `data/weapon.dat` | 第 97 行 `NuclearAirdrop CAMERA ... 292 ...` |
| `src/weapons/Weapon.cpp` | 开火分支 `CNuclearAirdrop::Designate()`；生命周期 |
| `src/peds/PlayerPed.cpp` | 加入相机类武器判定（瞄准镜/持枪动作） |
| `src/render/Hud.cpp` | 琥珀色 `NUCLEAR AIRDROP` 文本、炸弹图标特判、倒计时绘制 |
| `src/core/re3.cpp` | debug 三项：发放/前方空投/清编队 |
| `src/weapons/NuclearBombFX.cpp` | `MAX_LOBES 384 → 1024`（15 朵云并发） |
| `build/reVC.vcxproj` | 新源文件登记 |

### 3.2 编队几何

```
bearing = 随机(0, 2π)                  dir = (cos, sin, 0)
right = normalize(dir × z)
第 r 排第 w 架：
  lateral   = (w - r/2) × 52          // 左右展开
  spawn     = mark - dir × (900 + r×55) + right × lateral
  spawn.z   = mark.z + 1000
  crossTime = (900 + r×55) / 240      // 飞越标记点垂线的时刻
炸弹爆点 xy = mark + right × lateral  // 与帧率无关，精确落在垂线上
```

长机（r=0）航迹与标记点重合；每排中心同样穿过标记点，只是时间依次延后 0.23 s；
同排左右展开，15 枚炸弹在标记点周围形成与编队一致的 V 形落点。

### 3.3 投放与空爆

- 每帧用模拟时间（`GetTimeStepInSeconds` 累计，暂停不吃时间）推进编队，
  到达 `crossTime` 时投放。
- 投放时在炸弹 xy 处 `CWorld::FindGroundZFor3DCoord` 取地面高度，
  爆炸 z = 地面 + 50 m，并夹到至少离机 100 m（标记点在高层楼顶时仍会下落）。
- 下落时间 `sqrt(2·h/9.81)`（1000→50 m 约 13.9 s），
  再加 0~0.45 s 随机延迟，全部按模拟时间调度。
- 到期调用 `CNuclearBomb::Spawn(burstPos)`，由下一帧统一执行 500 m 伤害/击飞、
  虚拟人群/车流反应和 20 s 特效（沿用核弹武器方案的全部逻辑）。

### 3.4 飞机

- 复用 `CPlane(MI_AIRTRAIN, PERMANENT_VEHICLE)`（与无人机武器同款机体）。
- `STATUS_ABANDONED` + `m_bDroneStrike`：`CPlane::ProcessControl` 直接返回，
  由本模块每帧写入矩阵/速度；`bUsesCollision=false`、`bExplosionProof=true`、
  `bCanBeDamaged=false`，不会被撞落或击落。
- `RegisterReference` 注册指针，实体被引擎回收时自动置空；
  重新呼叫会清掉上一轮编队（未爆的炸弹一并取消），新游戏/读档时 `Shutdown` 清理。

### 3.5 HUD 图标与倒计时

- 武器模型 292（相机）在 HUD 图标路径里找不到纹理；`Hud.cpp` 对
  `WEAPONTYPE_NUCLEAR_AIRDROP` 特判：每帧 `RequestModel(MI_GRENADE)` 并改用 270
  （炸弹）的 TXD 图标，同时保持为常驻模型，所以右上角会显示炸弹图标。
- `CNuclearAirdrop::DrawHud()` 从 `CHud::Draw` 调用（与无人机倒计时同一处）：
  屏幕底部居中显示 `NUCLEAR IMPACT  N`，N 为距下一次爆炸的秒数
  （未投放的炸弹按投放时刻 + 名义下落 13.9 s 估算，已投放的用实际爆点时间），
  颜色琥珀色、带阴影；编队结束自动消失。

### 3.6 与核弹特效的适配

`MAX_LOBES` 提到 1024：15 朵云同时存活时每朵按低细节档 ~39 片云叶，
合计 ~585 片，全部保留（旧值 384 会被截断掉后一半效果）。
并发效果上限仍为 32，单轮 15 枚足够；重复呼叫超过上限时保留旧效果、丢弃新效果。

## §4 构建与交付

```bash
python build/run_nuclear_build.py --name=reVC-NuclearAirdropTest
```

- 输出 `build/nuclear-build/`，目标名由 `--name` 指定；脚本不覆盖 HunterTest。
- 构建 0 错误；`NuclearAirdrop / Weapon / WeaponInfo / PlayerPed / Hud / re3 / Plane`
  均重新编译并链接。
- 交付：`reVC-NuclearAirdropTest.exe`（7,227,904 B，md5 `e0fef098f096c5be3086a3fda7999174`）
  + `reVC-NuclearAirdropTest.pdb`，位于游戏根目录。

## §5 已知限制

1. **未由我启动游戏实测**：按约定由用户亲自 playtest；日志可核对编队与 15 次爆炸。
2. 15 架"无人机"沿用现有无人机武器的客机模型（`MI_AIRTRAIN`），因为这是现成、
   已验证的空中单位；如需更小的无人机外形需另加模型。
3. 下坠中的核弹没有可见弹体（1000 m 高度上弹体只有几像素），只有落点 300 m 处的
   爆炸特效；如需预警可后续给炸弹加烟迹粒子。
4. 飞机数量受车辆池限制：池接近满时会少放几架（日志 planes=<实际数量>）。
5. 编队飞行期间再次呼叫会取消上一轮（包括尚未爆炸的炸弹），防空投叠加刷屏。
