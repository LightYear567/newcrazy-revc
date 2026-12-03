# 全地图远景灯光方案

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 来源：从《docs/02-performance/beach-10000-60fps.md》§12.20 / §12.21 / §12.22 / §12.24 / §12.26-B 分离，人群/车流内容仍留在主文档
> 文档版本：v1.3（2026-11-06，新增 §7 状态隔离：灯光层不再污染后续场景绘制）
> 本文所有资产数字均为实测（解析 IPL/IDE、引擎日志），耗时数字标注了测量环境。

---

## §0 TLDR

| 结论 | 内容 |
|------|------|
| 光点层 | 全图 4,004 个 2dfx 光源点（§6 过滤空中/室内副本后 3,935），D3D9 实例化加性通道，1–3 draw，`rdr≈0.03 ms`，1000 m 可见 |
| 分区 | 7 套色温/亮度/尺寸/光晕/视距（桥/海滩/东城/市中心/贫民窟/富人区/工业），故障灯 126 坏 + 225 闪 |
| 曝光 | `CCoronas::LightsMult` 10 倍环境光修复，夜间月光方向光 `(44/54/82)/255` |
| 大气 | 相机 >120 m 时雾起始推到 1,100 m、远裁剪 3,400 m；夜间雾色恢复 timecycle 原色 |
| 桥灯 | 桥灯绘制期 +1 m 与灯头重合；Roosbridge 417 改双灯球、`-294` 实例世界 z=37.0 |
| 清理 | 基座 z>140 m 的空中/室内地图副本不再收集光点，空中跑道灯消失 |
| 开关 | `-nomaplights` 关闭整层 |

---

## §1 全图路灯层、夜景曝光与大气（原 §12.20）

本轮针对「1000 m 看全图路灯 + 全城夜景明暗细节 + 雾/光照/阴影」三件事，全部落在渲染层，不动人群和车流模拟。

### 全图路灯：`src/control/MapLights3D.cpp`

原版 corona 池只有 `NUMCORONAS = 56` 个槽位，且每个 2dfx 光效都按自己的 `dist`（多为 40–100 m）提前剔除。从 1000 m 看，整座城市一盏路灯都不会提交。

新模块不做资源烘焙，直接复用地图已有数据：

- IDE 的 `2dfx` 段在 `CFileLoader::Load2dEffect` 中已经解析进 `CBaseModelInfo`，早于 IPL 加载；
- 在 `CFileLoader::LoadObjectInstance` 里拿到每个实例的 `RwMatrix`，把模型所有 `EFFECT_LIGHT` 的局部坐标变换到世界坐标，追加进 `ms_aLights[]`。
- 实测全图 **138 个带光效模型 / 834 条光效定义 / 4,004 个世界光点**，加载时一次性收集（约 10k 次 IPL 实例遍历），之后每帧零模拟；§6 的高度过滤再剔除 69 个空中/室内副本，实际进入光点层 3,935 个。

渲染是一条 D3D9 实例化加性通道（复用 Traffic3D 的 `SetStreamSourceFreq` + `vs_3_0` 方案）：

- stream 0 一个 quad，stream 1 每光点 32 B（中心+尺寸 / 颜色 / 雾衰减）；
- 每帧 CPU 只做距离、视锥、近距淡出和一次 32 B 写入；`D3DLOCK_DISCARD` 分批上传，每 2048 个一次 draw。
- 光点尺寸按角度恒定：`size = max(0.55*scale, dist*0.0042)`，1 km 处约 2 px 核心 + 宽光晕，不会再退化成亚像素。
- 亮度：`alpha × night × 1.45（灯柱类加成）`，PS 用 `halo + core^8 + 暖白热核`，加性混合后核心直接被裁剪成白色高光。
- 远处与 `Traffic3D` 共用同一套高度因子：相机 >120 m 时视野距离 900→3200 m，雾只削 22%，不会被夜雾吃掉。
- 近距 45→140 m 淡入，把 0–100 m 让给原版带贴图的 corona；45 m 内不重复发光。
- `LIGHT_FLICKER` / `LIGHT_RANDOM_FLICKER` 按位置哈希做低频闪烁，几乎不增加成本。

实测（夜晚落地）：`total=4004 visible=17..607 draws=1 rdr=0.03ms`；相机越高可见数越多，1000 m 时预计 2–3 个 instanced draw。

二分开关：`-nomaplights` 完全关闭该层，便于 A/B。

### 夜景曝光：`CCoronas::LightsMult` 的 10 倍环境光

`Coronas.cpp:115` 原来是 `LightsMult = 10.0f + Min(..., 1.0f)`。这个值会乘进 `AmbientLightColourForFrame` / `DirectionalLightColourForFrame`，而 timecyc 的午夜环境光是 55/255——乘 10 后整个场景被压成白色，路灯、窗灯、车灯全部失去对比（这也是 21:27 截图里墙面发白的原因）。

改回原版 `Min(LightsMult + 0.03*dt, 1.0f)`。同时 `src/rw/Lights.cpp` 增加**夜间月光方向光**：太阳落到地平线以下后，把方向光的朝向平滑插值到一个固定的月光方向，颜色从 timecyc 的 255 白降到 `(44,54,82)` 的冷蓝。这样夜里建筑和人物有正常的受光面/背光面，白天路径完全不变。

### 大气雾与高空视距：`main.cpp` / `RwHelper.cpp`

- 新增 `SetAtmosphereFogAndClip()`：相机高度 >120 m 时，把雾起始从 100 m 推到最高 1,100 m，远裁剪从 2,000 m 推到 3,400 m。地面雾不变，空中看全图不再是一块均匀灰色。
- `DefinedState` 的雾色在夜间加 `(+16,+12,+8)` 的暖色光污染，远处城市边缘带一点钠灯光晕，而不是直接落到死黑（§4 已删除，恢复 timecycle 原色）。

### 阴影：上限扩容

`src/render/Shadows.h`：`MAX_STATICSHADOWS` / `MAX_PERMAMENTSHADOWS` 48→128，`MAX_STOREDSHADOWS` 48→96，`MAX_POLYBUNCHES` 380→1024。VC 的路灯地面光池、灯杆影、车灯影都走这套 static shadow；原来 48 个槽位在一条街就会占满，夜里地面只剩零星几块光斑。扩容后每条街的光池能完整铺开，渲染循环仍只是几十个加性多边形。

### 全局光照 / 阴影映射的边界

这套引擎是 D3D9 固定管线时代的顶点光照 + 预烘焙 prelit，没有延迟渲染 G-Buffer：

- 真 GI、SSAO、shadow map 需要改 librw 的世界着色器并新增多张 RT，1650 上 1440p 的预算不够，且与现有 `default_VS/PS` 的常量槽位（主文档 §12.8 的 c0–c41）冲突风险高，本轮不做。
- 目前的近似是：月光方向光（形体）、4000+ 灯点加性光（光源）、128 个静态光池（地面反弹感）、夜间雾色（空气散射）。这四项加起来是低成本的「看起来像 GI」的组合。

### 验证与交付（原 §12.20 批次）

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 运行：干净构建连续 60 s 无崩溃；日志 `[maplights] total=4004 visible=... draws=1 rdr=0.03ms`
- 交付：`reVC-HunterTest.exe` md5 `ef0e6de75dd972f540a95d1e08dbe8fe`（官方 `reVC.exe` 未改动）
- 二分开关：`-nomaplights`

### 仍需实机确认

- 1000 m 夜间俯瞰：路灯应形成沿道路的连续亮点，且不被雾吞掉；白天不应出现灯点。
- 街道近景：45–140 m 淡入带内，新光点与原版 corona 不应出现明显双亮。
- 长夜运行：`[maplights]` 的 `rdr` 应稳定在 0.05 ms 以内，`draws` 随高度在 1–3 之间。

---

## §2 分区路灯、桥梁加亮与故障灯（原 §12.21）

在 §1 的实例化光点层上增加「同一条街的路灯不再完全一样」的细节，全部仍是 CPU 每帧一次 32 B 写入，draw 数不变。

### 地区分类与配色

光点收集时只存原始 2dfx 数据；第一次夜间渲染时（此时 `waterpro.dat` 水网格与 `INFO.ZON` 都已就绪）用 `CTheZones::FindInformationZoneForPosition` + `CWaterLevel::GetWaterLevelNoWaves` 做一次性分类，结果缓存在 `SMapLight::style`：

| 风格 | 判定 | 色温 | 亮度 | 尺寸 | 光晕 | 视距 | 坏/闪概率 |
|------|------|------|------|------|------|------|-----------|
| BRIDGE | 灯柱且在水面上方 >10 m | 冷蓝白 `(0.76,0.86,1.00)` | 1.85× | 1.90× | 2.20× | 1.35× | 0.4% / 1.5% |
| EAST_BEACH | `beach*`、`OceanD*`，或东岛 y<-600 的街道 | 珊瑚琥珀 `(1.00,0.78,0.58)` | 1.18× | 1.14× | 1.16× | 1.05× | 1.8% / 4.5% |
| EAST_CITY | 东岛其余街道/商店/俱乐部 | 暖白 `(1.00,0.83,0.72)` | 1.12× | 1.08× | 1.08× | 1.02× | 2.2% / 5.5% |
| DOWNTOWN | `Busines`，及西岛 y>780 的街道 | 冷白蓝 `(0.80,0.90,1.00)` | 1.28× | 1.06× | 1.12× | 1.10× | 1.4% / 3.5% |
| SLUM | `Ghetto*`、`Gang*`、`Printwk`、`Kaufcab`、`Constru` | 脏钠橙 `(1.00,0.62,0.34)` | 0.70× | 0.82× | 0.76× | 0.90× | 9% / 15% |
| RICH | `Rich*`、`Golf*` | 奶油白 `(1.00,0.92,0.80)` | 1.16× | 1.10× | 1.10× | 1.05× | 0.8% / 2.0% |
| INDUSTRIAL | `Docks`、`Airport`、`Armybas`、`Terminl`、`Baggag`、`Boatyrd`、`Caryrd`、`Iccream` | 汞青 `(0.78,0.92,0.88)` | 0.86× | 0.96× | 0.94× | 1.00× | 5% / 10% |

实测分布（过滤前的 4,004 个光点）：`bridge=126 beach=672 city=945 downtown=376 slum=1194 rich=451 industrial=240`。霓虹招牌只吃亮度/视距，不参与染色，保留原本的 2dfx 颜色。

桥梁判定不依赖 IPL 文件名：灯头在世界坐标上位于水面上方超过 10 m（桥面在 z≈18–27，海面约 6）即视为大桥灯。桥上视角实测能看到整排冷白大光晕光点横跨海湾。

### 故障灯

每盏灯用位置哈希做确定性抽取（同一存档每次加载结果一致）：坏灯（broken）常年熄灭，约每十几秒有一次 0.3 s 的「回光」；闪灯（flicker）用两个不同频率的正弦叠加做不规则掉电，不出现机械式频闪。整层实测 `broken=126 flicker=225`，贫民窟占大头。

故障灯会同时屏蔽引擎自己的常亮效果，避免「我们的灯灭了但原版 corona 还亮着」：`MapLights3D::SuppressCorona` 把故障灯位置放进 64 m 的 x 分桶（每桶约 3 个），`CEntity::ProcessLightsForEntity` 在注册 corona / 点光源 / 雾光 / 地面光池前做一次 O(1) 查询（容差 0.8 m），命中则整条 effect 跳过。

### 城区 / 贫民窟氛围

- 雾色按相机所在地区分色：贫民窟 `(+26,+10,-4)` 偏脏橙，市中心 `(+4,+10,+20)` 偏冷蓝，海滩 `(+20,+10,+4)` 偏珊瑚，工业区 `(+8,+14,+12)` 偏青；仅夜间生效，白天仍是 timecyc 原色（§4 起夜间染色已删除）。
- 雾距：贫民窟 `fogStart ×0.84`（更闷），工业区 ×0.90，市中心 ×1.07（更通透），海滩 ×1.02。高度因子仍优先，1000 m 俯瞰不受影响。
- **雾面必须留在远裁剪以内**（2026-11-04 修正）：`Timecycle.cpp` 把雾起点钳到 ≥7,500 m、远裁剪钳到 ≥8,000 m，市中心 ×1.07 = 8,025 m 反而越过了远裁剪。librw 的雾因子是 `(w - farPlane)/(fogPlane - farPlane)`，分母变正后 `clamp(..., 0, 1)` 把视距内所有像素压到 0，`lerp(fogColor, color, 0)` 只剩雾色——整个 DOWNTOWN-GM 变成一堵纯雾色墙，其他地区系数都 <1 所以不发作。`SetAtmosphereFogAndClip` 现统一 `fogStart = Min(fogStart, farClip - 400)`，保证任何地区、任何高度都留出 400 m 雾带。
- 地区查询按相机位置缓存 500 ms，`DefinedState` 每帧多次调用也不产生额外开销。

### 着色器与带宽

每个实例仍是 32 B，新增 1 个 `halo` 通道（offset 24，`TEXCOORD4`），只放大 PS 的宽光晕项 `q²`，不放大 `q⁸` 热核——桥灯看起来「更大更亮」而不是变成更大的白盘。顶点声明、VS/PS 输入输出同步增加该通道。

### 远景人群与真实 ped 的光照/雾一致（80 m LOD 接缝）

> 本节当时对光照常量单位的判断有误（把已经是 0..1 的值当成 0..255 再除了一次），导致夜景反向出现"近处高模亮、远处低模黑"。正确结论与修复见 §3。

现象：站上海滩时，85 m 外由 `Crowd3D` 实例化绘制的人群比身边的真 ped 更亮，LOD 切换痕迹明显。

根因：真实 ped 走 librw 的灯光常量，帧颜色在进入着色器前会从 0..255 归一化到 0..1；而 `Crowd3D` / `Traffic3D` 的自定义着色器把 `AmbientLightColourForFrame_*` 和 `DirectionalLightColourForFrame` **按 0..255 原值**上传，`clamp(lit, 0, 1)` 后永远是满亮度。`LightsMult` 修复后真实 ped/世界正常变暗，实例化 LOD 仍保持满亮度，接缝就暴露出来了。同时两个着色器还在用 timecycle 原始太阳方向与未染色的雾色，和夜景月光/分区雾也不一致。

修复（`Crowd3D.cpp` / `Traffic3D.cpp`）：

- 环境光、方向光常量除以 255，与 librw 对真实 ped/车的归一化完全一致；
- 方向光改用 `DirectionalLightDirectionForFrame`（`Lights.cpp` 每帧写入夜间月光混合后的实际方向），不再用原始太阳向量；
- 雾色改用 `CurrentFogColourForFrame`（`DefinedState` 写入的最终含夜间/分区染色的雾色），远景人群与世界其他物体融进同一层雾。

---

## §3 夜间 80 m LOD 光照接缝：单位归一的修正（原 §12.22）

### 现象

夜晚站在沙滩：约 80 m 内的高模 `CPed` 明显比 80 m 外的 `Crowd3D` 实例更亮，接缝比 §2 修复前更明显；`Traffic3D` 的远景车流同样偏暗。

### 根因：`0..255` 与 `0..1` 混用，且方向被除、又被放大

| 环节 | 实际行为 |
|---|---|
| `CTimeCycle::Update()` | 函数末尾已把 `m_fCurrentAmbient*_Obj` / `m_fCurrentDirectional*` 全部 `/255`（`Timecycle.cpp:507-521`），所以 `AmbientLightColourForFrame_*`、`DirectionalLightColourForFrame` 是 **0..1** |
| §1 月光 | 夜间把 `(44,54,82)` 直接写进 `DirectionalLightColourForFrame`（`Lights.cpp:89-94`），相当于把方向光放大 44–82 倍；真 ped/车/物件走 librw，夜间被推到接近满亮 |
| §2 的 `/255` | 以为这两个全局量是 0..255，又在 `Crowd3D` / `Traffic3D` 里除了一次 255：环境光只剩约 `0.37/255 ≈ 0.0015`，远处实例几乎不受光 |

于是两边都错、方向相反：真 ped 方向光 ×44 接近白色，实例环境光 ÷255 接近黑色。`CurrentFogColourForFrame` 是 `RwRGBA`（0..255），那里的 `/255` 是对的，保留。

### 修复

- `src/rw/Lights.cpp`：月光色改为 `(44/255, 54/255, 82/255)`，回到与 timecycle 相同的 0..1 单位。
- `src/control/Crowd3D.cpp` / `src/control/Traffic3D.cpp`：删除 ambient/directional 的二次 `/255`，直接上传 0..1。
- 实测 ped DFF 的 surface properties 为 `amb=1, spec=1, diff=1`，且未置 `PRELIT`；librw 对缺失的 prelit 使用常量黑（`d3ddevice.cpp:1652`）。因此真 ped 的着色公式就是 `ambient + dir*dot(N,L)` 后乘纹理，与实例 PS 完全同构，只剩纹理采样差异。

### 验证与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 交付：`reVC-HunterTest.exe` md5 `4f26381303e0c9de3671b9436b753ef4`（官方 `reVC.exe` 未改动）
- 夜间期望值（midnight，`timecyc.dat`）：实例 ambient ≈ `95/255 = 0.373`，月光 ≈ `(0.173,0.212,0.322)`；与真 ped 同单位
- 仍需实机：夜晚沙滩同屏对比 80 m 两侧亮度、远处车流车身亮度；白天路径不受影响

---

## §4 桥灯远景点对齐、亮橘黄色与移除夜间雾色（原 §12.24）

### 桥灯远景点整体上移 1 m

大桥灯柱的 2dfx 光效锚点比可见灯头低约 1 m，远距离只剩光点时明显吊在灯杆下方。`MapLights3D::Render` 现在对 `STYLE_BRIDGE` 的光点在**绘制期**加 `+1.0 m`：

- 只改实例中心，不改 `ms_aLights` 里存的原始坐标；
- 故障灯的 corona 抑制桶、坏灯/闪灯判定仍用原坐标，近处原版 corona 不会被错误屏蔽；
- 桥灯仍按 `lamp && z>8 && 水面低于灯点 10 m` 分类，126 盏全部生效。

### 桥灯改为亮橘黄色

`ms_aStyles[STYLE_BRIDGE]` 的色温由冷白 `(0.76,0.86,1.00)` 改为 `(1.00,0.70,0.26)`，`tint` 0.85→0.92，桥灯保留 1.85× 亮度 / 1.90× 尺寸 / 2.20× 光晕。像素着色器的白热核心叠加暖色后呈亮橘黄，与近处暖色路灯统一，不再出现一排冷白点。

### 删除夜间雾色

`RwHelper.cpp::DefinedState` 不再按时间与分区给雾色加暖色光污染，只上传 timecycle 的原始 `GetFogRed/Green/Blue`。`CurrentFogColourForFrame` 继续保存这个纯雾色，`Crowd3D` / `Traffic3D` 的实例化 shader 用它做雾混合，保证与 librw 默认管线一致。`main.cpp` 的分区雾距与高空视距不受影响。同时移除 `RwHelper.cpp` 为雾色引入的 `Camera.h` / `MapLights3D.h` 依赖。

### 验证与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 交付：`reVC-HunterTest.exe` md5 `fe6f6c9b173bbbdcbb1c0a2577013603`（官方 `reVC.exe` 仍为 `e59b548a60ef9e0d1ff834f497961c84`）
- 仍需实机：桥面视角确认光点与灯头重合、整排呈暖橘黄；夜间雾色恢复 timecycle 原色后地面上不再有暖色雾罩

---

## §5 Roosbridge 双灯球与 417 中间光点剔除（原 §12.26-B）

用户指出位置约 `(-293, 44, 37)` 的大桥路灯应是**两个**灯球，我们的光层却画了 3 个，且中间那个悬空。

数据侧原因：该桥灯模型是 IDE 417 `lamppost2`，模型自带 3 条 `EFFECT_LIGHT` 2dfx：

| 2dfx 局部坐标 (x, y, z) | 说明 |
|---|---|
| `+2.88123, -0.0624, 5.4208` | 右侧灯球锚点 |
| `0.0287704, -0.0624, 3.89494` | 两个灯球之间的中心锚点（模型里没有可见灯球） |
| `-3.05613, -0.0624, 5.4208` | 左侧灯球锚点 |

而且 2dfx 的 z≈5.42 只到灯杆中段，可见玻璃灯球在模型空间约 **10.32315 m** 高处。桥的实例在 `data/maps/bridge/bridge.IPL`：`417, lamppost2, 0, -294.035553, 45.58004761, 26.67684937, ...`，`26.67684937 + 10.32315 = 37.0000`，正好是用户给出的世界 z=37。

### 修正

`MapLights3D.cpp` 的 `AddMapObject`（`src/control/MapLights3D.cpp:627`）：

- 新增 `IsRoosbridgeLamp()`：模型 417 且实例位于 `x∈(-730,-90) y∈(10,90) z∈(15,30)`（覆盖整座桥 11 盏灯，基座 z 18.3–26.8）。
- 中间 2dfx（`|local x| < 1.5`）直接 `continue`，不再生成光点。
- 两侧光点保留原 x/y，局部 z 改为 `ROOSBRIDGE_GLOBE_Z = 10.32315`：
  `lightZ = xform.right.z*fx->pos.x + xform.up.z*fx->pos.y + xform.at.z*10.32315 + xform.pos.z`，
  在 `-294` 实例上得到世界 z=37.0，其余灯沿桥面坡度自动跟随（约 28.6–37.1）。
- `SMapLight` 新增两个字段：
  - `anchorZ`：保留原始 2dfx 世界 z，corona/点光抑制桶（`AddFault`）继续按原锚点匹配，原版光晕不会因为抬高了 z 而漏屏蔽；
  - `fixedZ`：标记 z 已指向可见灯球，`Render` 里桥灯统一的 `+1 m` 抬升（§4）对这批灯不再叠加，避免变成 z=38。
- 只影响 Roosbridge 这一型号/区域，其余桥灯仍走 §4 的 `+1 m` 规则。

### 实机确认

- 到桥上 `(-293, 44, 37)` 附近看该型路灯：应只有左右两个光点，且与可见灯球重合，世界 z≈37；其余桥灯仍保持 §4 的对齐效果。

---

## §6 空中跑道灯清理（2026-11-03）

### 现象

用户报告约 `(-1075, -1151, 266)` 的空中有一段跑道灯，要求删除。

### 根因：地图里的「空中副本」也带 2dfx

`data/maps/oceandn/oceandn.IPL:788` 有一份机场引导灯桥的空中副本：

```
938, air_brway_32, 0, -1076.92773427, -1304.84643533, 263.99507236, ...
```

模型 938 在 `airport.ide` 里有 22 条 `EFFECT_LIGHT`（局部 x -180.3..+189.3，两排 ±15.94 加中心排），实例旋转 90° 后正好在 z≈264–265、y≈-1485..-1115 排成一整条跑道灯，与用户坐标吻合。机场地面上的 936–940 实例（`airport.ipl`，z≈13.99）是正常引导灯，需要保留。

`AddMapObject` 只按 IPL 实例原样收集，不区分地面副本和空中副本，于是这 22 个光点被画到天上。按 IPL/IDE 解析，全图基座高于 140 m 的光点共 69 个，全部来自这类空中/室内副本（938 空中副本 22 个、`stadint.IPL` 体育场内部 46 个、`dt_nitelites2` 422 m 副本 1 个），没有任何真实路灯在这个高度。

### 修正

`MapLights3D::AddMapObject` 收集前增加高度门限：

```cpp
if(xform.pos.z > 140.0f)
    return;
```

- 空中副本、体育场内部副本不再进入光点层，`(-1075, -1151, 266)` 的跑道灯消失；
- 机场地面引导灯（z≈14）不受影响；
- 体育场内部本来就不会绘制（`Render` 在 `CGame::IsInInterior()` 时直接返回），删除其光点没有可见副作用。

---

## §7 构建与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- **状态隔离（2026-11-06）**：`MapLights3D::RenderFrom` 的实例化通道直接写 D3D 设备状态，原先 `RestoreState()` 恢复硬编码默认值，其中 `D3DCULL_CCW` 在 librw 中等价于 `rwCULLMODECULLFRONT`，导致夜间帧按“剔除正面”绘制（建筑/地面消失、露出远裁剪背景灰）。现改为：入口 `rw::d3d::flushCache()` 后用 `GetRenderState` 保存真实的 ALPHABLEND/SRCBLEND/DESTBLEND/ALPHATEST/ZENABLE/ZWRITE/CULL，fog/vertexAlpha 经 `RwRenderStateGet/Set` 保存，结束时按保存值恢复；raw 区不再调用 `RwRenderStateSet`。详见主文档 §12.57。
- 交付：`reVC-HunterTest.exe` md5 `603141d4bc0b514216d13fc222a8012d`，PDB md5 `dbff9b22f0395ec15d9abf8c3fc63ea3`；官方 `reVC.exe` 仍为 `e59b548a60ef9e0d1ff834f497961c84`
- 开关：`-nomaplights` 关闭整层光点（含 §5 桥灯与 §6 高度过滤）

---

## §8 仍需人工实机确认

- 夜间 1000 m 俯瞰：路灯沿道路连续，不被雾吞掉；空中不应再出现 `(-1075, -1151, 266)` 附近的跑道灯。
- 街道近景 45–140 m：新光点与原版 corona 无双亮；故障灯处原版 corona 同步熄灭。
- 桥面：Roosbridge 该型灯只有两个光点并与灯球重合，其余桥灯保持 +1 m 对齐。
- 长夜运行：`[maplights]` 的 `rdr` 稳定在 0.05 ms 以内，`draws` 随高度 1–3。

---

## §9 修订记录

| 本文版本 | 日期 | 内容 | 对应主文档 |
|----------|------|------|-----------|
| v1.3 | 2026-11-06 | 灯光层状态隔离：入口 flushCache 后保存真实设备状态并原样恢复，删除 `D3DCULL_CCW` 等硬编码恢复；修复夜间整帧剔除正面导致的世界缺失/灰屏；交付 md5 `603141d4bc0b514216d13fc222a8012d` | v2.52 |
| v1.2 | 2026-11-04 | 修复 DOWNTOWN-GM 整片浓雾：市中心雾距 ×1.07 把 7,500 m 推到 8,025 m，越过 8,000 m 远裁剪后 librw 雾因子反号，视距内全部变成雾色；`SetAtmosphereFogAndClip` 统一 `fogStart = Min(fogStart, farClip - 400)`；交付 md5 `dd9ac932d98444d40a2b0aaf3e0b48e1` | v2.20 |
| v1.1 | 2026-11-03 | 新增 §6：`AddMapObject` 跳过基座 z>140 m 的空中/室内副本，删除 `(-1075,-1151,266)` 空中跑道灯；交付 md5 `15de7b79a2be511e7d6bf752d942038f`（PDB `66a6ecfc41d383f15fd5997fca0505b8`） | v2.18 |
| v1.0 | 2026-11-03 | 从主文档分离：§12.20→§1、§12.21→§2、§12.22→§3、§12.24→§4、§12.26-B→§5 | v2.17 |
| 历史 | 2026-11-03 | 主文档 v2.10 建立光点层（§1）、v2.11 分区路灯（§2）、v2.12/v2.13 光照单位修正（§3）、v2.15 桥灯对齐（§4）、v2.17 Roosbridge 双灯球（§5） | v2.10–v2.17 |
