# 风格化动态天空方案

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 参考：`D:\BaiduNetdiskDownload\01_风格化动态天空`（UE 商城 **So Stylized Environment** 动态天空）
> 文档版本：v1.1（2026-11-08 收尾：右向量/地平线填充/旧太阳门控，见 §8）
> 关联：天空层代码 `src/render/Clouds3D.{h,cpp}`、`src/render/Clouds.cpp`

---

## §0 TLDR

| 项目 | 结论 |
|------|------|
| 参考管线 | UE 资产是 **2D 分层云景 + 天空穹顶 + 太阳/月亮 + 星空 + 昼夜颜色曲线 + 地平线雾**，明确不是体积云/Lumen |
| 本实现 | 一个全屏天空穹顶 pass（`vs_3_0/ps_3_0`）完成天空渐变、太阳光晕、月亮、星空、3 层滚动云；启动时用 CPU 烘焙 2 张云层纹理（768×384 + 384×192） |
| 云层结构 | 远层卷云（wisp）+ 主积云 + 近层积云；每层两次采样做“流动 + 演化”，不同角尺度/漂移速度形成视差；大尺度生命场控制云团生成/消散 |
| 天气覆盖 | EXTRA_SUNNY 无云、SUNNY 大片积云、CLOUDY 碎片云变多、RAINY 全覆盖灰云；由 `CloudCoverage/Rain/ExtraSunnyness` 映射 |
| 光照 | 每像素按烘焙明暗 + 太阳方向合成三段式（暗部/中间调/亮部），带太阳侧暖边与遮挡式日晕；云影随太阳高度和时段变色 |
| 时段 | 白天蓝白积云、黄昏暖金边+紫影、夜间深蓝月光云、雨天低对比灰云；全部由 timecycle + 天气驱动 |
| 倒影 | `Water3D::RenderPlanarReflection` 的镜像通道复用同一 pass，水面能看到云层 |
| 性能 | 云纹理烘焙 **0.95 s**（加载期一次）；每帧云 pass 约 6–8 次纹理采样，无逐帧 CPU 生成 |
| 退出 | 同时修复了 `CWorld::ShutDown` 用全局 `delete` 释放池对象导致的 Debug 堆断言（见 §4） |
| 2026-11-08 收尾 | 修正天空水平镜像（GTA 的 `right` 实际是 Left）、地平线填充按主/镜像 pass 分离并与云层/远海连续、旧 `CCoronas` 太阳与旧水面太阳条带在 stylized 路径门控、太阳盘移入 `CLOUD3D_PS`；最终 md5 `869c6205532501d276440892ae838c12`，见 §8 |

---

## §1 参考资产拆解

参考目录为 UE5 的 **So Stylized Environment**（5.2/5.3/5.4 三版），关键资产：

| 资产 | 作用 |
|------|------|
| `SM_StylizedSkyDome` + `M_StylizedSky` | 天穹网格与天空渐变材质 |
| `SM_StylizedSkyDome_Clouds` + `M_StylizedClouds` | 独立云穹，采样 2D 云纹理 |
| `SM_SunAndMoonPlane` + `M_CelestialBody` | 太阳/月亮面片与光晕 |
| `Curve_Sky_*` / `Curve_Clouds_*` / `Curve_Sun*` / `Curve_Moon*` | 按时段的天空、云、太阳、月亮颜色曲线 |
| `M_StylizedFogPP` | 风格化雾/地平线后期 |
| 说明文档 | “2D customizable cloudscapes”“cloud flow, animation, and evolution”“cloud lighting reacts with sun and moon”“faked cloud shadows” |

因此复刻重点是 **分层 2D 云 + 曲线驱动颜色 + 太阳/月亮反应**，而不是体积云。

---

## §2 渲染顺序（reVC 实际路径，`NewRenderer = 0`）

| # | 阶段 | 代码位置 |
|---|------|----------|
| 1 | 构建渲染列表 / PreRender | `src/core/main.cpp:2024` |
| 2 | 帧开始（地平线模式）：安装 INTZ 深度、清屏、相机 BeginUpdate | `main.cpp:583` |
| 3 | 旧天空渐变底 `RenderBackground` | `main.cpp:595` → `Clouds.cpp:303` |
| 4 | `RenderScene()` | `main.cpp:1688` |
| 4a | 水面平面倒影（镜像天空 + 镜像世界） | `main.cpp:1699` |
| 4b | **新天空/云穹 pass** | `CClouds::Render()` 开头调用 `Clouds3D::Render()` |
| 4c | 旧地平线带（新路径下跳过） | `CClouds::RenderHorizon()` 开头 `if(Clouds3D::IsActive()) return;` |
| 5 | 道路/世界/人群/车流/水面/灯光/雨 | `main.cpp` 后续 |
| 6 | `RenderEffects()`：阴影、粒子、corona（太阳圆盘） | `main.cpp:1742` |
| 7 | 2D/HUD、淡入淡出、Present | `main.cpp` 后续 |

新 pass 在旧 `CClouds` 层内执行，但**完全接管**了天空：渐变、月亮、星空、云。旧的 `cloud1/2/3`、`cloudmasked`、`cloudhilit` 精灵只在 `-noclouds3d` 回退时才会被绘制。

---

## §3 实现

### 3.1 云层纹理烘焙（CPU，加载期一次）

`Clouds3D.cpp` 的 `BakeCloudSheet()`：

- **周期性圆斑并集**：`PuffPeriodic()` 在整数格点上放抖动圆斑（中心、半径由位置哈希决定），并集天然产生圆润的积云轮廓；所有频率的格点数整除纹理，因此可无缝平铺。
- 主云纹理 `cloudTex 768×384`：
  - 大斑（4×2 格）+ 小斑（9×5 格）+ 3×2 簇遮罩，形成“有大块、有大空隙”的云团分布；
  - 细噪声腐蚀边缘，得到软边；
  - G 通道烘焙“朝左上光照”的高度差，运行时再按太阳方向使用；
  - A 通道烘焙边缘遮罩，用于高光/边缘光。
- 卷云纹理 `wispTex 384×192`：横向拉伸的斑块，低透明度，用于高层云。
- 通道布局做了**字节序鲁棒**处理：alpha 同时写入 R/B，shade 在 G，rim 在 A；无论 `A8R8G8B8` 以 B,G,R,A 还是 A,R,G,B 解释，采样 `.r` 都能得到 alpha。
- 实测烘焙 **0.94–0.95 s**（Debug，x64），只在 `CClouds::Init()` 时执行一次。

### 3.2 天空着色器

`CLOUD3D_PS`（`ps_3_0`）按像素重建世界射线，球面立体投影 `dome = ray.xy / (1 + ray.z)`：

1. **天空渐变**：天顶/中间/地平线三色（颜色曲线），叠加太阳方向暖散射、地平线雾带。
2. **星空**：两层哈希星点（170/330 网格），带闪烁与夜间强度；被后面的云层自然遮挡。
3. **月亮**：位于太阳反方向并抬到地平线以上；圆盘 + 两种尺度的光晕 + 轻微噪声“月面”；夜间可见。
4. **太阳光晕/圆盘**：`pow(dot(ray,sunDir), 10/160)` 两层光晕；硬圆盘在云层之前由 `CLOUD3D_PS` 绘制，使云层 alpha 能遮挡它；旧 `CCoronas` 太阳在 stylized 路径已门控（见 §8.3）。
5. **三层云**：
   - 层 0：`wispTex`，角尺度 0.90，alpha 0.12，流动倍率 0.55；
   - 层 1：`cloudTex`，角尺度 1.40，alpha 1.0，主积云；
   - 层 2：`cloudTex`，角尺度 2.10，alpha 0.20，近层小云。
   - 每层采样两次：一次当前 UV，一次旋转 31°、放大 1.13、反向漂移的第二 UV，取 `max` 做“云在演化而不是整体平移”；
   - 用 `shade` 做三段式明暗（暗部/中间调/亮部），太阳侧加暖边，靠近太阳加银边；
   - 覆盖度 `coverage` 通过密度阈值控制，雨天把明暗压平并降低边缘光。
6. **合成**：远层→主层→近层按 alpha 叠加；地平线以下不再 discard，而是由全屏填充接管（见 §3.2.3/§8.2），在 z=0 处与天空连续、向下过渡到远海色。

### 3.2.1 云的生成与消散

`cloudLayer()` 里在密度之后乘一个**大尺度生命场**：

```
lifeUV  = dome*0.55 + wind*time*0.0008
lifeMix = lerp(valueNoise(lifeUV), valueNoise(lifeUV*1.07), 0.5+0.5*sin(time*0.012))
born    = smoothstep(0.28, 0.60, lifeMix)
density *= lerp(born, 1.0, overcastK)
```

- 生命场随时间缓慢漂移、并在两个噪声场之间来回混合，因此整片云团会**淡入/淡出**，而不是只平移；
- 雨天的 `overcastK` 把生命场关掉，保证云盖不出现“消散空洞”；
- 加速时间（`REVC_WATERTEST_TIMESCALE`）同时作用于 `time` 与流动，20× 下几秒就能看到云的生成/消散。

### 3.2.2 天气覆盖率映射

CPU 每帧由 **强制天气优先** 的 `CWeather::ForcedWeatherType / NewWeatherType` 与 `CloudCoverage / Rain` 计算（避免强制 SUNNY 紧接 EXTRA_SUNNY 时仍走晴空调色板）：

| 天气 | coverage | fragment | 表现 |
|------|---------:|---------:|------|
| EXTRA_SUNNY | 0.02 + 0.20·cloudiness | 0.85 | 几乎无云（`outA` 再乘 `smoothstep(0.03,0.15,coverage)`） |
| SUNNY | 0.28 + 0.20·cloudiness | 0.82 | 大块积云，保留大片蓝天空隙 |
| CLOUDY | 0.80 + 0.20·cloudiness | 1.25 | 角尺度放大、云块更碎、云量明显增多 |
| RAINY | 0.75 + 0.25·rain | 1.30 | 全覆盖灰云 + 半透阴云幕（overcast veil）补缝 |

`fragment` 乘到三层云的角尺度上；雨天在三层云之后再叠加一层带缓慢噪声的灰云幕，保证“云覆盖全部天空”。
生命场最低保留 65% 密度（`0.65+0.35*born`），因此云团仍会淡入/淡出，但不会把晴天云整体抹掉。

### 3.2.3 地平线无缝

- 旧 `CClouds::RenderBackground` 的屏幕空间渐变/地平线小条带在风格化天空激活时跳过（深色调试背景除外）；
- 天空 pass 改为**全屏输出**：`ray.z <= 0` 时先在地平线处合成云层/overcast（与 z=0 以上的天空连续），再向远海色过渡；主/镜像两个 pass 使用不同填充（镜像保留天空地平线色作为掠射反射），见 §8.2。早期版本直接填 `skyGradient(x,y,0)` 并在 800 m/阴雨形成平色带，已废弃；
- 旧贴图云/月亮只在显式 `-noclouds3d` 时启用；新 pass 失败时也**不会**回退到旧旋转层（日志写 `stylised pass failed, old sky suppressed`）。

### 3.2.4 主相机世界基（旋转 bug 根因）

> **2026-11-08 修正**：本节只解决了“局部矩阵”问题，未解决右向量 handedness。GTA 相机矩阵存的 `right` 实际是 Left（`Camera.cpp:547`），全屏 quad 的 NDC -1 是屏幕左，必须用 `CrossProduct(fwd, up)` 构建真实世界右；否则天空水平镜像，转向时云/太阳会**跟着相机同向转**。详见 §8.1。

- 曝光日志显示主相机 `frame->matrix` 的 `up=(…, -1)`、位置 z=-1080（局部/镜像式矩阵），直接拿它构建全屏射线会让天空随相机产生**额外旋转**（看起来比相机转得快），并使高空地平线带随高度异常扩大；
- 修复：主 pass 改为使用 `TheCamera.GetPosition/GetUp/GetForward` 的世界基（实测 `up=+Z`、`pos.z=143/804`）；镜像 pass 保留镜像相机自身的 frame；
- 验证日志：`cam main=1 ... up=(…, +0.98) pos=(…, 143.48)`。



### 3.3 时段/天气颜色

`UpdateFrameConstants()` 同时使用 **timecycle** 与参考资产的“曲线”思路：

- 白天：天顶深蓝、地平线浅蓝；云亮面暖白、暗面蓝紫；
- 黄昏：`lowSun` 提高暖色权重，云亮面转蜜桃色、暗面转紫蓝；
- 夜间：天空近黑蓝、星星/月亮出现；云压到深蓝灰，仅月光边缘发亮；
- 雨天/雾天：天空向 timecycle 的天空色收敛，云层低对比灰化，地平线雾增强。

`lowSun`、`night`、`rain` 均来自太阳高度与 `CWeather`，无需额外配置。

### 3.4 水面倒影

`Water3D::RenderPlanarReflection()` 在 `DrawPlanarSky()` 之后调用 `Clouds3D::RenderForCamera(ms_pReflCam)`，把同一云穹画进镜像 RT；主场景水面 pass 仍然只采样这一张反射纹理，不新增采样路径。

### 3.5 状态隔离

与 `Water3D` 相同：

- 入口 `rw::d3d::flushCache()`，保存真实设备的 Z/ZWrite/Cull/Blend/AlphaTest、采样器 0/1、纹理 0/1、PS c20–c35；
- 画完原样恢复；
- 全程不调用 `RwRenderStateSet`，避免 librw 缓存与设备失步（§12.57 的教训）。

---

## §4 退出断言修复（2026-11-08）

### 现象

退出游戏时弹出 Debug CRT 断言：

```
Assertion failed: _CrtIsValidHeapPointer(block)
  operator delete
  CWorld::ShutDown  (src/core/World.cpp:1688)
```

点“忽略”后还需再退一次。

### 根因

所有 `CEntity` 子类（`CBuilding`/`CTreadable`/`CDummyObject`/`CVehicle`/`CPed`/`CObject`）都重载了 `operator new/delete`，内存来自 `CPools` 的池；而 `CWorld::ShutDown` 用 `CEntity*` 去 `delete`，静态类型决定了它调用**全局** `operator delete`，把池内地址交给 CRT 调试堆 → `_CrtIsValidHeapPointer` 必然失败。这不是云层改动引入的，是既有代码在 Debug 下的必然行为。

### 修复

`src/core/World.cpp`：

- 五类实体列表改为 `ShutdownEntityList()`：只 `CWorld::Remove()` 并从链表摘节点，**不在关服时 delete**；
- 实体内存由随后的 `CPools::ShutDown()` 统一释放（CGame::ShutDown 的调用顺序保证）；
- 大建筑列表同样不再 `delete`，只清节点；
- 加 `REVC_SHUTDOWN_LOG=1` 可输出每个被摘除实体的类型/模型，便于排查；
- 删除后若 `Remove()` 因陈旧扇区记录未摘掉节点，主动 `list.DeleteNode()` 保证循环前进（避免上一版测试中的关服卡死）。

### 验证

- `-watertest` 自动退出：`exit=0`，`reVC-assert.log` 无新增；
- 不再弹断言框、不需要二次退出。

---

## §5 开关与调试

| 开关 | 作用 |
|------|------|
| `-noclouds3d` | 回退旧 CClouds 精灵云（月亮/星空/低云/主云/高光） |
| `REVC_CLOUD_DEBUG=1` | 主云层 alpha 灰度 |
| `2` | 主云层颜色 |
| `3` | 云纹理直接可视化 |
| `4` | 三层 alpha 分别写入 R/G/B |
| `5` | `cloudLit.r / cloudShadow.g / skyTop.b` 常量校验 |
| `8` | 纯红（通道/管线测试） |
| `REVC_CLOUD_WIND_DIR=<度>` | 云漂移方向（0=+X，90=+Y） |
| `REVC_CLOUD_DUMP=1` | 烘焙后导出 `cloudtex_main.ppm` / `cloudtex_wisp.ppm` |
| `REVC_WATERTEST_TIMESCALE=20` | 游戏时间加速 20×（同时作用于 CClock、云流动/生消和天气切换） |
| `REVC_WATERTEST_WEATHER_CYCLE=1` | 每 2 个游戏小时循环 EXTRA_SUNNY → SUNNY → CLOUDY → RAINY |
| `REVC_WATERTEST_WEATHER=sunny/extra/cloudy/rainy/foggy` | 强制指定天气（验收单一天气用） |
| 日志 | `reVC-clouds.log`：初始化、烘焙耗时、每 5 s 的 draws/cov/rain/day/night；`reVC-watertest.log` 记录 `WEATHER_CYCLE` |

构建门槛：`build/check_cloud_shader.py` 强制 VS/PS 5 s 内编译通过，已接入 `build/run_build.py`。

---

## §6 验证记录（2026-11-08）

| 场景 | 结果 |
|------|------|
| 正午 12:00，140 m | 蓝天三色渐变 + 大块白色积云 + 蓝灰云影；见 `sky_v14_day_sky.png` |
| 黄昏 18:00 | 暖色调进入云亮面，天空转深，保留云影 |
| 夜间 23:00 | 深蓝夜空 + 星点 + 深色云层，月光边缘可见；见 `sky_v13_night_sky.png` |
| 雨天 12:00（`REVC_WATERTEST_RAIN=1`） | 低对比灰蓝阴云、雨帘，天空明显压暗；见 `sky_v14_rain_sky.png` |
| 近水面 30 m（`REVC_WATERTEST_ON_WATER=1`） | 水面倒影包含镜像天空/云层；见 `sky_v14_water_full.png` |
| 退出 | `exit=0`，无 CRT 断言，无新增 `reVC-assert.log` |

### 20× 时间加速验收（`REVC_WATERTEST_TIMESCALE=20 REVC_WATERTEST_WEATHER_CYCLE=1`）

| 时间点 | 天气（日志） | 画面 |
|-------|--------------|------|
| 5 s（13:00） | CLOUDY | 碎片云明显增多，见 `finacc_02_sky.png` |
| 8 s（14:00） | RAINY | 灰云覆盖整个天空 + 雨帘，见 `finacc_03_sky.png` |
| 16 s（16:00） | EXTRA_SUNNY | 全天无云（仅飞机尾迹），见 `finacc_05_sky.png` |
| 20 s（18:00） | SUNNY | 大块积云 + 黄昏冷紫天空，见 `finacc_06_sky.png` |
| 28 s（20:00） | CLOUDY→夜间 | 月光/星点 + 深色云团，云形与 20 s 前明显不同（生成/消散），见 `finacc_08_sky.png` |

- 日志确认 20× 时钟：12:00 → 22:00 约 28 s；天气每 2 游戏小时切换一次，`WEATHER_CYCLE phase=...` 逐条记录。
- 验收结论：**晴天大片云/无云、阴天碎片云增多、雨天全覆盖、云团生消与昼夜/月光动态均成立**。

### 旋转锚定与地平线回归

| 测试 | 结果 |
|------|------|
| `REVC_WATERTEST_SPIN=30`（云层视角 30°/s） | 云图案随视角在屏幕上移动，说明按世界方向采样；不是旧贴图云的相机空间旋转 |
| 日志 | `render: stylised=1 active=1`，旧月亮/星空/低云/主云块全部跳过 |
| 地平线 | 旧背景小条带跳过 + 全屏天空 pass，海/天之间不再出现暗色粗线；见 `fin_extra_crop.png` / `fin_rainy_crop.png` |
| 天气静态验收 | `fin_extra_crop.png`（无云）、`wea7_sunny_crop.png`（大片云）、`fin_cloudy_crop.png`（碎片云）、`fin_rainy_crop.png`（全覆盖） |
| 冻结云时间 + 180°/s 旋转 | 两次截图云图案不同，证明按世界射线采样，不是相机空间贴图（`spb_02_crop.png` / `spb_04_crop.png`） |
| 800 m 夜间 | 高空不再出现灰/黑色背景带，地平线以下为天空霾色；见 `alt800c_crop.png` |
| 主相机世界基 | 日志 `cam main=1 up.z=+0.98 pos.z=143.48`（140 m）/`804`（800 m），不再出现局部 z=-1080 |

构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`。
交付：`reVC-HunterTest.exe` md5 `869c6205532501d276440892ae838c12`（收尾修正后；修正前为 `bcd024c68228f36cb8443ad6757657e5`；官方 `reVC.exe` md5 `e59b548a60ef9e0d1ff834f497961c84` 未改动）。

### 2026-11-08 收尾回归（v1.1）

| 场景 | 结果 |
|------|------|
| 正午朝太阳（140 m，FACE=0/PITCH=50） | 只有新太阳盘 + 光晕；旧 SUN_CORE/SUN_CORONA/flare 全部消失；太阳盘在屏幕中心附近 |
| 日落偏航方向性（800 m，HOUR=18，FACE=120/PITCH=10） | 相机 fwd 比太阳方位右偏约 14.6°，太阳盘出现在屏幕**左侧**约 230 px；若天空仍是镜像，它会出现在右侧。证明右向量已恢复世界锚定 |
| 800 m 正午 | 地平线从云/天空平滑过渡到远海色；填充末端 `(74,137,180)` vs 水面 `(65,132,172)`，无平色带 |
| 800 m 夜间 | 填充过渡到 `(64,67,72)`，水面 `(76,78,82)`；无旧蓝色平带 |
| 800 m CLOUDY | 地平线起点与云层连续（约 197,200,197），末端 `(90,110,123)`，水面 `(86,109,118)`；无硬切 |
| 800 m RAIN | 地貌/水色一致（填充末端约 `(56,69,72)`，水面约 `(44,61,62)`）；旧太阳不可见 |
| 140 m 水平视角 | 海/天为细地平线，无厚背景色条带 |
| 垂直俯视（PITCH=-85） | 城市/水面正常，无 NaN/黑屏（新增 nadir 保护） |
| 构建/性能 | 两个 shader gate PASS；`reVC-clouds.log` 天空 pass 仍约 `0.02 ms`；`reVC-assert.log` 无新增 |

> 旧 §6 的 `REVC_WATERTEST_SPIN` 只证明“云会随视角移动”，镜像天空也会移动，所以方向错误漏过；后续方向性验收必须以“太阳/固定地标相对屏幕的左右”为准。

---

## §7 已知边界

- 云是 **2D 分层**，不是体积云；极端俯视（>60°）时看不到云的垂直厚度，与参考资产一致。
- 云层纹理是程序化烘焙，形状重复度高于参考的手绘 93 张纹理；可通过 `REVC_CLOUD_DUMP` 导出后替换为手绘图集。
- 水面的块状反射来自既有平面反射/水着色器，不是本次天空改动的回归。
- 云影目前只作用于天空；参考资产的“地面假云影”未接入（需要世界材质层配合）。
- 地平线填充是对“有限海面到数学地平线”空隙的近似；极端相机角度/天气切换下仍可能看到轻微色差。当前以 800 m 正午/夜间/CLOUDY/RAIN 的像素对齐为验收基线（见 §8.2）。
- 太阳盘为 `CLOUD3D_PS` 程序化圆盘（`smoothstep(0.99930,0.99975)` + `sunColor`）；尺寸/色温若需完全对齐参考资产，直接调这两个参数，不需要再改 CCoronas。
- `CPools` 关服释放依赖 `CGame::ShutDown` 的执行顺序；如果将来有人把 `CPools::ShutDown` 提前，需要重新审视 `ShutdownEntityList`。

---

## §8 2026-11-08 收尾修正（v1.1）

### 8.1 天空随相机左右转动：右向量 handedness

**现象**：转视角时云、太阳光晕跟着相机同向走；旧 `REVC_WATERTEST_SPIN` 只看到“云在动”，没发现方向反了。

**根因**：GTA 相机矩阵的 `right` 列实际是 Left（`src/core/Camera.cpp:547` 注释 `// actually Left`）。`Clouds3D` 用 `CrossProduct(up, fwd)` 复制了这个存储约定，但全屏 quad 的 NDC `x=-1` 是屏幕左边缘，于是屏幕左采样到世界右——整张天空水平镜像。用日志机位验算，NDC 左边缘射线与真实世界右的点积为 **+0.6**。

**修复**（`src/render/Clouds3D.cpp`）：主/镜像统一 `camRight = CrossProduct(camFwd, camUp); camRight.Normalise();`，与 `Camera.cpp:541` 的内部 `CamRight` 约定一致。镜像相机用自身 `at/up` 做同样交叉，保持水平方向不翻转。

**方向性验收**：800 m、HOUR=18、FACE=120（相机 fwd 比太阳方位右偏约 14.6°），太阳盘出现在屏幕左侧约 230 px；若仍是镜像，它会出现在右侧。

### 8.2 天际线背景色条带：有限海面 + 同一份填充

**现象**：地面是一条亮蓝细线；800 m 变成几十到上百像素的平色带；雨天/阴天是灰/棕色条带；并同时进入水面倒影 RT。

**根因**：
1. 无限海网格虽然 ±12000 m，但高空远裁剪只有 3400 m（`main.cpp:1922-1925`），有限平面永远到不了数学地平线；`CLOUD3D_PS` 对 `ray.z<=0` 的填充色就是这个"空隙"。
2. 旧版本直接用 `skyGradient(x,y,0)`，与远海水面色、云层/overcast 都不连续；同一个填充又被镜像 pass 复用，水面掠射反射也跟着偏色。
3. 早期排查的旧 `RenderBackground`/`RenderHorizon` 条带确实已关闭（`Clouds.cpp:340/448`），不是本次根因。

**修复**（`Clouds3D.cpp`）：
- 在 z=0 先做一套与主天空相同的云层/overcast 合成（`cloudLayer` ×3 + veil），保证地平线以上/以下连续；
- 主 pass 与镜像 pass 用不同填充：镜像保留 `horizonCol`（水面掠射反射看到的是天空地平线色）；主 pass 用 CPU 预计算的 `seaFill`；
- `seaFill = fog + 水体色`：清水用 `deepSea`（0.15/0.32 随昼夜），雨天用 Water3D 的 `dayBody/nightBody`，高云量按 `ms_coverage` 做红/绿吸收衰减；镜像 pass 不再使用这个颜色；
- 垂直俯视时 `ray.xy≈0`，填充用 `max(length,1e-4)` 归一化，避免 NaN。

实测：800 m 正午填充末端 `(74,137,180)` vs 水面 `(65,132,172)`；夜间 `(64,67,72)` vs `(76,78,82)`；CLOUDY `(90,110,123)` vs `(86,109,118)`；RAIN `(56,69,72)` vs `(44,61,62)`，均为平滑渐变而非平色带。

### 8.3 原太阳仍绘制、颜色漏进水面

**根因**：
- `CCoronas::DoSunAndMoon`（`Game.cpp:944` → `Coronas.cpp:652`）在 `sun.z>-0.2` 时注册 `SUN_CORE`，`sun.z>0` 时注册 `SUN_CORONA`；`SunBlockedByClouds` 只对 `SUN_CORONA` 生效（`Coronas.cpp:691-693`），`SUN_CORE` 永远绘制；
- `SUN_CORE` 被强制放到 `0.95*farClip`，`SUN_CORONA` 关闭 ZTEST 并绘制屏幕空间 flare（`Coronas.cpp:321-380`），低太阳时会落在地平线填充里并叠到水面；
- `CCoronas::RenderSunReflection`（`Coronas.cpp:527`，`main.cpp:1752` 调用）仍用 timecycle 太阳色在水面画旧条带，没有 Clouds3D 门控；Water3D 本身已有太阳/月光 specular（`Water3D.cpp:803-828`）。

**修复**：
- `Coronas.cpp`：`DoSunAndMoon` 在 `Clouds3D::IsActive()` 时跳过 SUN_CORE/SUN_CORONA；`RenderSunReflection` 在激活时直接返回；`-noclouds3d` 回退路径保留旧太阳；
- `CLOUD3D_PS`：新增 `sunDirRaw`（c37，未 clamp 的真实太阳方向）在云层之前绘制硬圆盘，`sunUp` 控制日出/日落，云层 alpha 可正常遮挡；原有 `sunColor` 光晕保留。

### 8.4 交付/回退

- 最终测试版：`reVC-HunterTest.exe` md5 `869c6205532501d276440892ae838c12`（2026-11-08，Debug x64）。
- 官方 `reVC.exe` md5 `e59b548a60ef9e0d1ff834f497961c84` 未改动。
- `-noclouds3d`：恢复旧 CClouds 精灵天空，同时恢复旧太阳/水面太阳条带（fallback 语义）。
- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`，`check_cloud_shader.py`/`check_water_shader.py` 均 PASS。

---

## §9 云层按 UE SoStylized 参考重写（v1.2，2026-11-08）

### 9.0 §8.1 更正：镜像 pass 的右向量

**现象**：主视角天空已正确，但水面倒影里的云/天空仍随相机转动。

**根因**：水面平面反射相机的 `up` 由主相机 z 取负构造（日志：主 `up=(0,0,1)`，镜像 `up=(0,0,-1)`）。`CrossProduct(fwd, up)` 在镜像 pass 会指向镜像后的左侧；水平反射只翻转 y、不翻转 x，镜像的屏幕 x 必须与主画面一致，因此镜像必须反序交叉。

**修复**（`Clouds3D.cpp` DrawCloudQuad）：

```cpp
CVector camRight = mainCam ? CrossProduct(camFwd, camUp)
                           : CrossProduct(camUp, camFwd);
```

§8.1 的“主/镜像统一”只对主 pass 成立；镜像 pass 以本节为准。自动截图只验证主 pass，水面倒影需要实机转动视角验收。

### 9.1 参考资产拆解（UE 5.8，`D:\QoderWorkSpace\UEDump`）

- `M_StylizedClouds`：4 层；每层 Texture / StretchVertical / OffsetVertical / OffsetHorizontal / Strength / CloudSpeed / Day|Sunset|Night|SunriseFlow / RandomFlowOffset；默认 Speed 1.0/1.4，Stretch 0.6/1.0，Strength 1.2。
- `MF_CloudLayer`：R=BC（密度）、G=Highlight、B=Flow、A=Mask。
- Highlight：`pow(saturate(remap(max(dot(V,sun), dot(V,moon)), 0.6, 1)), 3) * 2`。
- Flow：`saturate(remap(B, 1 - flow*1.1, flow*1.1))`；opacity = Mask × Flow × (1 - overcast)。
- UV：stretch + flow offset + 噪声扰动（Noise Strength ≈0.003，panner 0.02/0.05 × Noise Speed）。
- 结论：参考云不是单张贴图平移，而是多层独立速度/流向/遮罩 + 视角相关高光；单层平移叠加太阳反光，正是“云看起来沿太阳方向走”的观感来源。

### 9.2 烘焙与通道

- 程序化烘焙 768×384 + 384×192 两张图；`A8R8G8B8` 字节序 B,G,R,A 对应着色器 `.b=Flow, .g=Highlight, .r=Density, .a=Mask`。
- 第二张半分辨率图用于 wisp/brushed 细节，与主图双采样混合，避免同图案直接叠加的死板感。

### 9.3 着色实现（3 层，`ps_3_0`）

- 参考的 4 层超出 `ps_3_0` 临时寄存器上限（X4505），合并为 3 层：wisp（半透明丝云）、main（主积云）、near（低层大块云）；每层有独立 `kLayerOffset/Rot/Speed/Stretch/Phase/Wisp/Lit/Shadow`。
- 漂移：`drift = wdir*t*(0.0012 + 0.0048*wind)*speed*flowMul*(0.25 + 0.75*dayK)`；默认风向 `(0.34, 0.94)`，与太阳东西向路径解耦；`REVC_CLOUD_WIND_DIR=<deg>` 可覆盖。
- 形状：双采样 `density=max(a.r, b.r*0.72)` → smoothstep → Mask 调制；参考 Flow 通道做 erode remap；UV 加低频噪声扰动。
- 层间变化：每层旋转/拉伸/相位/速度不同，近层更快、更蓝，远层更慢、更暖，形成视差。
- 光照层次：
  - `litK` 混合 shadow/lit，加每层 tint；`AO = smoothstep(0.05,0.65,density)*(1-b.r*0.20)`；
  - 中间密度带 `edge` 提亮为云缘；`silver = pow(dot(V,sun),3)` 与 `highlightAlpha = pow(saturate((max(dot(V,sun),dot(V,moon)*moonW)-0.55)/0.45),3)` 叠 `Highlight` 通道，产生银边/逆光；
  - `forward = pow(dot(V,sun),8)*density*0.20` 模拟前向散射；夜间同一路径走月光。
- 地平线：`outA *= smoothstep(0.0, 0.12, ray.z)`，云在近地平线自然淡出，消除 800 m 视角下的“云墙硬切”。

### 9.4 生命周期与聚合/消散

- 三个噪声场随流向缓慢推进（`born`/`aggregate`/`localLife`），分别控制大区生成、多团聚合、单团消散；乘子 0.60–1.0 / 0.70–1.05 / 0.80–1.0。
- 低覆盖率时 dead 区被阈值切掉，cloud 会整体消失；覆盖率高的 overcast 时乘子被 `overcastK` 压制，云盖保持连续，不出现破洞。
- 这是噪声场近似，不是逐云对象的生命周期；更强的消散对比参数曾使 cov=0.28 的晴天几乎无云，已回退到当前档位。
- `ms_time` 不再按 3600 s 取模；旧实现每小时让 drift 跳变 21+ 个 UV，长局会看到天空瞬移。

### 9.5 验证与交付（v1.2）

- `check_cloud_shader.py`：`PS ps_3_0 OK bytes=9179`，5 s budget PASS；运行时日志同为 9179 bytes。
- 正午 `HOUR=12 WEATHER=sunny`（cov=0.28，140 m）：云量正常，双层形状可辨，16 s 内可见形变。
- 正午 `WEATHER=rainy`（cov=0.88，800 m）：云盖连续，近地平线淡出为灰霾，无矩形块/硬色带。
- 夜间/黄昏沿用 §6/§8 的基线；银边与前向散射在黄昏逆光下最明显。
- 测试版 `reVC-HunterTest.exe` md5 `8c39fcfae07277a7ddfdf6738cbc6dca`；官方 `reVC.exe` md5 `e59b548a60ef9e0d1ff834f497961c84` 未改动。
- 构建：`build\build_beach.cmd` → `exit=0 errors=0 warnings=0`（OutDir 固定到 `build\beach-build\`，不会覆盖官方 exe）。

### 9.6 已知边界（v1.2 追加）

- 第 4 层参考云未实现；如需完整 4 层，需要拆两趟 pass，或在 `ps_3_0` 预算内进一步压缩现有 3 层。
- 生命周期是场驱动近似，单云“整体消散”的可见度取决于覆盖率与 life 噪声位置，不是每朵云独立计时。
- 云阴影仍未投到地面；“地面假云影”需要世界材质层配合。
- 云纹理为程序化烘焙，重复度高于参考的 93 张手绘纹理。

---

## §10 晴空太阳、云轮廓与天气透明度修正（v1.3，2026-11-08）

### 10.1 晴天太阳发灰

**现象**：9:15 晴天，太阳盘呈暗棕灰色，不像发光体（实机截图）。

**根因**：盘色直接取 `CTimeCycle::GetSunCore*` 后只按 35% 混白；9 点档的 SunCore 本身偏棕，且盘在云层前合成，薄云 alpha 再压一层，结果发灰。

**修复**（`Clouds3D.cpp` 的 `sunBody`）：盘色改为独立的暖白档位，`sunDirRaw.z` 在 0.05–0.55 之间从暖橙过渡到暖白，再混入 25% 的 timecycle 太阳色保留时段倾向。光晕仍走 `sunColor`，日盘尺寸/遮挡逻辑不变。

**验收**：`HOUR=9 WEATHER=extra FACE=57 PITCH=25` 清空场景，盘心为暖白、外圈暖黄光晕（`sun_clear_08.png`）。

### 10.2 云轮廓阴影与天空色描边

- 新增 `rimShadow = lerp(cloudShadow*kLayerShadow, skyCol, 0.35)*0.90`，沿云缘按 `smoothstep(0.10, 0.32, density)` 羽化混合：低密度边缘得到带天空色的冷阴影，内部密度上来后回到云体色，避免“贴纸描边”。
- AO 收紧为 `smoothstep(0.08,0.60)`、下限 0.55；原来的亮边缘带从 0.08–0.45 内移到 0.40–0.58，给轮廓阴影让出空间。
- `skyBase` 作为 `cloudLayer` 的第 7 个参数传入（主 pass 只算一次 `skyGradient`）。
- 失败路径记录：把 overcast 主层做成 `smoothstep(0.03,0.12,density)` 的硬 alpha 后，烘焙图的高频孔洞全部显形，出现“迷彩/破纸”斑点；已废弃，最终用软 alpha + 1.45× 密度增益。

### 10.3 非晴天云的透明度

- `deckK = max(overcastK, smoothstep(0.45,0.75,cloudiness))`；`cloudiness` 通过 `extraParams.x`（原未用分量）传入，覆盖 CLOUDY 以及 CLOUDY→SUNNY 过渡段（旧天气云量高、新天气已判晴时）。
- `outA *= lerp(1.0, 1.45, deckK)`，配合 `ms_fragment` 调到 sunny 0.95 / cloudy 1.35 / rainy 1.40；薄云层 `ms_wispAlpha` 从 0.20 降到 0.05–0.06，去掉大面积半透明椭圆“水渍”。
- 保留 0.02–0.20 的软 alpha 边，避免硬阈值；实测 9:15 CLOUDY（cov=1.0）云体为不透明白团，12:00 RAIN（800 m）为连续灰盖，均无半透明片状污渍。

### 10.4 20× 测试时间加速

`REVC_WATERTEST_TIMESCALE` 现在只在 `gbWaterAutoTest`（`-watertest`）为真时读取（`Clock.cpp` 与 `Clouds3D.cpp`）。正常启动测试版即使环境变量存在也固定 1×；只有自动验收命令 `-watertest` 才会加速。

### 10.5 交付（v1.3）

- 测试版 `reVC-HunterTest.exe` md5 `d7cc797dae3b23b646f1155868b524bc`；官方 `reVC.exe` md5 `e59b548a60ef9e0d1ff834f497961c84` 未改动。
- `check_cloud_shader.py`：PS `ps_3_0` 9454 bytes，budget PASS；运行时日志一致。
- 构建 `build\build_beach.cmd` → `exit=0 errors=0 warnings=0`。
- 验证场景：9:15 `extra` 清空太阳（暖白盘）；9:15 `sunny`（轮廓阴影、云缘羽化）；9:15 `cloudy`（实心云团）；12:00 `rainy` 800 m（实心灰盖，无半透明污渍）。

## §11 云体噪声与异常加速/反向（v1.4，2026-11-08）

### 11.1 根因与修正

- 旧 `drift = 累计游戏时间 × 当前风速 × 昼夜系数` 不是速度积分。读取长时间存档后，风速/昼夜的微小变化会重算全部历史位移；测试中 t=21272.567 s、60 FPS，风速从 0.4000 降至 0.3999，旧公式单帧位移为 -0.01015884 UV。上一版仅门控测试倍速，未解决此错误。
- `UpdateCloudMotion` 改用 QPC 帧间时间，double 累积动画时间与风位移；每帧只更新一次，主/镜像共用。`c33.z` 改为已积分位移，日夜仅影响光照，不再重算漂移。
- 去掉整层正弦摆动、第二采样的反向位移抵消；两次采样共享同一平移。天气不再缩放整张云图，固定角尺度 0.95，避免切天气时出现放大/缩小运动。
- 移除 `Clock.cpp` 与 `Clouds3D.cpp` 的 `REVC_WATERTEST_TIMESCALE`，并移除云动画的 `REVC_CLOUD_FREEZE`；上述变量即使在 `-watertest` 下也不生效，取代 §10.4。保留正常游戏暂停。
- 云体明暗改为低频 Mask 的弱变化（litK=0.88–1.0），移除 Flow 对全云体着色的调制、第二采样密度的全片 AO。保留天空色轮廓羽化、银边和软透明边；内部微弱纹理与层间明暗仍在，不宣称消除所有纹理。

### 11.2 验证与边界

- `python build/check_cloud_motion.py` 编译并测试从当前源文件提取的原生 C++ 运动函数；30/60/120 FPS 各模拟两小时风速切换（含静风），位移始终正向且结果一致。另测同帧镜像、暂停恢复、长时间无渲染和计时倒退样本。
- 新公式在上述微小降风案例下仍正向 +0.00005199 UV/帧。两小时是数值回归，不是两小时真人游玩。
- 晴/阴/雨各运行一次 31 秒自动场景（12:00、140 m、FACE=57、PITCH=25），故意同时注入旧倍速=20、冻结=1；每组均退出0、8张截图成功，时钟仅推进约30游戏分钟，动画累计约29秒。晴天位移0.069796、阴天0.132350、雨天0.174429 UV，日志中的位移/动画秒符合对应风速。
- 截图和独立运行日志保存于 `build/cloud-motion-v14/{sunny,cloudy,rainy}/`；源文件和旧测试版备份位于 `build/cloud-motion-v14/`。
- 编译及 `ps_3_0` 门槛通过。检查脚本报告的9227 bytes是HLSL源文本长度，不是编译后二进制长度；先前§9/§10的字节数应同样解读。
- 暂停有场景绘制时不推进；菜单完全停止场景绘制后，恢复首帧最多积分0.1秒，不追赶整段暂停时间。此处仍有极小的恢复偏移上限。

### 11.3 交付

- `reVC-HunterTest.exe` MD5 `ac6f3a27085690b2f4948c2b002c60ea`，同步交付对应 PDB。
- 正式 `reVC.exe` MD5 `e59b548a60ef9e0d1ff834f497961c84`，未修改。
