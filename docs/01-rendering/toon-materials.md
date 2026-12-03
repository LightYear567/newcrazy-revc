# 卡通风格材质渲染测试（ToonShade3D）

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 交付：`reVC-HunterTest.exe` md5 `d4287c2a92d0a5820c7ef65fecaf1d8c`（7,066,112 B）
> 官方 `reVC.exe` 全程未改动：md5 `e59b548a60ef9e0d1ff834f497961c84`
> 日期：2026-11-11（v2.0）
> 关联：`docs/01-rendering/sky.md` §3.5（状态隔离）、`docs/02-performance/beach-10000-60fps.md` §12（着色器常量/状态坑）、`docs/01-rendering/lighting.md`（模块骨架）

---

## §0 TLDR

| 结论 | 内容 |
|------|------|
| 形态 | **无展台、无基座**：8 个材质球悬空排成一行，间距 2.2 m，球心离地 2.0 m |
| 材质 | 玻璃 ×1、棉布 ×1、钢 ×4（粗糙度 0.05 / 0.30 / 0.55 / 0.82）、金 ×1、铜 ×1 |
| 金属 | 程序化天空/地平线/地面环境反射；粗糙度同时控制地平线宽度、太阳反射锐度和高光强度 |
| 玻璃 | 加法混合 + **写深度**；透视可见背后的码头/行人，Fresnel 边缘光；不写深度会被随后的水面 pass 盖掉 |
| 棉布 | 软分段色阶 + 程序织纹 + 0.06 高光 + 低边缘光，高光与色阶都明显不同于金属 |
| 调试 | 调试菜单 `M` → **Toon**：4 条命令 + 21 个参数（含 3 个开关），改完下一帧生效 |
| 测试 | `-toontest` 复用"启动直接进关卡"链路（加载存档 0 → 自动截图 → 31 s 退出）；`python build/run_toontest.py` |
| 实测 | 8 球 / 15 draw / 8 张截图 / `DETECT_3S OK` / `GALLERY n=8`；1600×900 窗口封顶 75 fps |
| 构建门槛 | `build/check_toon_shader.py` 已接入 `build/run_build.py`，三个着色器 <0.06 s 编译 |
| 边界 | 纯视觉，无碰撞/反射/雾/贴图；玻璃只有 1 个，无需透明排序 |

---

## §1 需求与模块设计

本轮需求（原话）："把展台都删除；增加玻璃，棉布，和粗糙度不同的金属球，往上面一行排列"。

实现取舍：

1. **删除展台**：v1 的 7 个基座、7 个底座方块和 14.4 m 找平基台全部移除，场景里只留球。
2. **一行排列**：8 个球沿视线右向量等距排列，中心高度 = 逐列地面最高值 + `rowHeight`（默认 2.0 m），所以是悬空一行，不需要任何支撑物。
3. **材质分工**：玻璃和棉布各 1 个，钢 4 个只改粗糙度（颜色相同，便于只读粗糙度差异），金/铜各 1 个提供有色金属对照。

### 1.1 材质表

| # | 材质 | 预设粗糙度 | 底色 RGB | 说明 |
|---|------|-----------|----------|------|
| 0 | 玻璃 | — | (0.70, 0.88, 1.00) | 加法混合、写深度、Fresnel 边缘 |
| 1 | 棉布 | — | (0.93, 0.90, 0.84) | 软色阶 + 织纹，无硬高光 |
| 2 | 钢 | 0.05 | (0.88, 0.90, 0.94) | 近似镜面：硬地平线 + 尖锐太阳反射 |
| 3 | 钢 | 0.30 | (0.88, 0.90, 0.94) | 拉丝感：地平线变宽 |
| 4 | 钢 | 0.55 | (0.88, 0.90, 0.94) | 缎面：反射明显变灰 |
| 5 | 钢 | 0.82 | (0.88, 0.90, 0.94) | 哑光：环境几乎压平，高光弱 |
| 6 | 金 | 0.15 | (1.00, 0.80, 0.35) | 有色金属，暖色环境 |
| 7 | 铜 | 0.35 | (1.00, 0.55, 0.35) | 有色金属，较粗糙 |

- 间距/高度/球径分别由 `rowSpacing` / `rowHeight` / `ballScale` 控制；三者改动会在下一帧触发重建（`LayoutChanged()` 比较锚点参数）。
- 行的锚点 = 相机位置 + 前向 × `dist` + 右向 × `shift`（`shift` 仅自动测试用，菜单放置固定为 0）。
- 地面采样只用于求"整行最高的地面"，避免沙丘把某一端埋住；球本身不落地、不碰撞。

---

## §2 渲染实现

### 2.1 挂载点

- 渲染：`src/core/main.cpp` 的 `RenderScene()`，在 `Traffic3D::Render()` 之后、水面之前调用 `CToonShade3D::Render()`。
- 逻辑：`src/core/Game.cpp` 的 `CGame::Process()`，紧接 `WaterAutoTestProcess()` 之后调用 `CToonShade3D::Process()`。
- 释放：`CGame::ShutdownRenderWare()` 中 `CToonShade3D::Shutdown()`。
- 编译单元：`build/reVC.vcxproj` 增加 `ClCompile/ClInclude`；`.vcxproj.filters` 未维护 Water3D/Clouds3D 等新文件，本次同样不追加，不影响构建。

### 2.2 着色器与常量

| 阶段 | 内容 |
|------|------|
| `TOON_VS` | c0–c3 `viewProj`，c144–c147 `world`，c148.x 描边外扩；传世界位置/法线/UV |
| `TOON_FILL_PS` | 按 `matParams.x` 分支：金属 / 玻璃 / 棉布 |
| `TOON_OUTLINE_PS` | 直接输出描边色（c136） |

PS 常量布局：

```
c128 baseColor.rgb
c129 rampParams : bands, softness, specStrength, specPower
c130 lookParams : rimStrength, rimPower, ambient, envStrength
c131 lightDir   c132 lightColor  c133 shadowColor  c134 rimColor
c135 camPos     c136 outlineColor c137 shadowTint
c138 matParams : 材质(0玻璃/1棉布/2金属), 粗糙度, 玻璃增益, 织纹强度
```

VS：c144–c147 世界矩阵、c148 描边外扩（`TSVS_WORLD` / `TSVS_PARAMS`）。

**为什么从 c60/c64 搬到这里**：D3D9 的常量寄存器是**全局设备状态，不跟着着色器走**——最后一次 `SetPixelShaderConstantF` 写进去的值，对之后所有 draw 都有效。`BuildingLight3D` 占着 PS c64–c82（太阳方向/颜色、阴影矩阵、近裁剪面），本模块原来写 c60/c64–c74，等于每帧把关卡打光常量覆盖一次，于是**整张地图变成纯白无贴图的几何体**。现在按模块分区，见下表；新增模块必须另取更高的区间。

| 占用者 | 区间 |
|--------|------|
| librw | VS c0–c40、PS c0（雾色） |
| `BuildingLight3D` | PS c64–c82 |
| `ToonChar3D` | PS c96–c106、VS c112–c116 |
| `ToonShade3D`（本模块） | PS c128–c138、VS c144–c148 |

排查手法：`grep -rn "register(c" src/` 把所有模块的占用按数值排序，一眼看出重叠。

### 2.3 金属：程序化环境

没有 cubemap / 反射 RT，金属用一个三色环境探针：

```
h = reflect(-V, N).z
w = 0.015 + 0.30*rough
c = ground -> horizon (smoothstep(-w, w, h))
c = c -> sky          (smoothstep(0.04, 0.50 + 0.40*rough, h))
c = lerp(c, avg, saturate(pow(rough, 1.2)*1.25))
```

- 光滑金属：`w≈0.03`，地平线是一条硬边，天空/太阳反射清晰。
- 粗糙金属：`w` 变宽、向平均色压平（0.82 时约 0.99 压平），加上 `metal *= lerp(1, 0.78, rough)`，读起来是哑光金属。
- 高光：`pow(N·H, lerp(320, 8, rough))`，强度 `lerp(1.2, 0.06, rough)`，再用 `smoothstep` 切硬边；太阳反射 `pow(R·L, lerp(96, 4, rough))`。
- 最终颜色 = 底色 × (环境 × 环境增益 × 1.15 + 0.08) + 少量半兰伯特 + 太阳反射 + 硬高光。

### 2.4 玻璃：加法混合 + 写深度

```
fres  = pow(1 - N·V, 2.2)
refl  = EnvColor(reflect(-V, N), 0.12)
color = base*(0.06 + 0.75*fres) + refl*(0.20 + 0.35*envGain) + lightColor*spec*1.5
alpha = saturate(glassGain + (1-glassGain)*fres*0.70)
```

- 混合：`SRCALPHA / ONE`（加法），高光与边缘叠加在背景上，背景不会被球体压暗。
- **深度写入必须开**。本模块画在 `RenderInfiniteOcean/RenderWater` 之前；透明球若不写深度，随后水面 pass 在自己的像素上做深度测试时会以"背景很远"通过，把玻璃整块盖掉。v2.0 调试中玻璃完全不可见就是这个原因，改成 `ZWRITE=TRUE` 后恢复。
- 玻璃跳过描边（实心黑圈会像洞），轮廓由 Fresnel 边缘负责。

### 2.5 棉布

- 半兰伯特 → `bands` 段（`softness` 最低钳到 0.15，避免布料出现硬切）。
- UV 织纹：`sin(u*2π*56) * sin(v*2π*56)`，按 `clothWeave` 压暗最多 12%，球面 UV 由球网格直接生成。
- 高光只有全局高光强度的 6%，边缘光只有 35%，阴影侧走 `shadowTint` 冷色；整体是哑光织物而不是塑料。

### 2.6 绘制顺序与状态

1. 描边：非玻璃球，`CULL_CCW`（保留背面），z 写开。
2. 不透明填充：棉布 + 金属，`CULL_CW`（与 `rwCULLMODECULLBACK` 一致）。
3. 玻璃填充：加法混合、z 写开，`CULL_CW`，每个玻璃球一次 draw。

入口 `rw::d3d::flushCache()`，抓取真实设备的 blend/src/dest/**blendOp**/alphaTest/Z/ZWrite/Cull，结束原值恢复；stream/indices/decl/vs/ps/texture 置 nil。BLENDOP 也是本轮补上的：玻璃设为 ADD 后若不复原，会污染后续 pass。

---

## §3 调试菜单

键 `M`，组名 **Toon**。

| 类型 | 条目 | 范围 / 说明 |
|------|------|-------------|
| 开关 | Enabled | 只停渲染，保留球 |
| 命令 | Place at player | 玩家前方 10 m |
| 命令 | Place ahead (camera) | 相机前方 14 m |
| 命令 | Remove gallery | 清空 |
| 命令 | Reset tuning | 恢复默认 |
| 参数 | Row height | 0.6–6.0 m（相对最高地面） |
| 参数 | Row spacing | 1.5–4.0 m |
| 参数 | Ball scale | 0.5–1.6 |
| 参数 | Glass opacity | 0.02–0.98（加法增益） |
| 参数 | Cloth weave | 0–1 |
| 参数 | Cloth bands | 1–8 |
| 参数 | Cloth softness | 0.15–0.49 |
| 参数 | Metal rough bias | 0–1，0.5 为预设；最终粗糙度 = 预设 + (bias-0.5)×0.6 |
| 参数 | Metal env gain | 0–2.5 |
| 参数 | Spec strength / Spec power | 0–3 / 1–256 |
| 参数 | Rim strength / Rim power | 0–3 / 0.25–8 |
| 参数 | Ambient | 0–1.5 |
| 参数 | Shadow tint | 0–1（棉布阴影侧） |
| 参数 | Outline width | 0–0.2 m |
| 开关 | Outline | 描边总开关 |
| 开关 | Track sun | 跟踪 `DirectionalLightDirectionForFrame` |
| 参数 | Light yaw（环绕）/ Light pitch | 0–360° / -10–90° |

菜单直接把 `&ToonTuning.<field>` 交给 `DebugMenuAddVar*`，`Render()` 每帧上传；结构参数（行高/间距/球径）变化时 `Process()` 用保存的锚点重建。

---

## §4 "启动直接进关卡"的测试方法

现有链路（`-watertest`，`src/skel/win/win.cpp:2229`、`src/core/main.cpp:145`）：

1. `-watertest` 置 `gbWaterAutoTest`，`WaterAutoTestInit()` 打开计时/日志。
2. 强制窗口化；加载期 `m_nCurrSaveSlot=0` + `m_bWantToLoad=true`（win.cpp:2624–2635）→ `GenericLoad()` 直接读 `userfiles/GTAVCsf1.b`，**不过前端**。
3. 进入 `GS_PLAYING_GAME` 后传送/朝向/时间/天气；3/5/8/12/16/20/24/28 s 用 `RsGrabScreen` 抓后备缓冲写 BMP；31 s 退出。

本次新增：

- `-toontest` = `-watertest` + `gbToonAutoTest`。区别只是材质行在 2.0 s 放置（等相机稳定）、读 `REVC_TOON_DIST/SHIFT`、允许 `REVC_TOON_*` 覆盖同一组调参全局量。
- `build/run_toontest.py`：只启动进程、读日志、点数截图，不抓桌面、不注入输入。

### 4.1 运行

```
python build/run_build.py          # 先过 check_toon_shader.py，再 MSBuild
python build/run_toontest.py       # 默认：海滩沙丘，25 m 前方，横向 +4 m，12:00
```

判定：日志出现 `DETECT_3S OK` 与 `GALLERY n=8`，且 `watertest_*.bmp` ≥ 8 张。

### 4.2 环境变量

| 变量 | 作用 |
|------|------|
| `REVC_WATERTEST_POS/FACE/PITCH/HOUR/WEATHER` | 传送、朝向、俯仰、时间、天气 |
| `REVC_TOON_DIST` / `REVC_TOON_SHIFT` | 行距离 / 横向偏移（避开第三人称玩家挡镜） |
| `REVC_TOON_ROWH/ROWSP/BALLSCALE` | 行高 / 间距 / 球径 |
| `REVC_TOON_GLASS/WEAVE/ROUGHBIAS/ENV` | 玻璃增益 / 织纹 / 金属粗糙度偏置 / 环境增益 |
| `REVC_TOON_BANDS/SOFT/SHADOW/TRACKSUN/LIGHTYAW/LIGHTPITCH/OUTLINE/OUTLINEW` | 通用观感参数 |

测试默认值：`POS=470,-1600,13`、`FACE=90`、`PITCH=-10`、`DIST=25`、`SHIFT=4`、`HOUR=12`。

---

## §5 验证记录（2026-11-11）

### 5.1 着色器门槛

```
VS vs_3_0 OK hr=0x00000000 bytes=551  time=0.01s
FILL_PS ps_3_0 OK hr=0x00000000 bytes=3163 time=0.05s
OUTLINE_PS ps_3_0 OK hr=0x00000000 bytes=102  time=0.00s
budget 5.0s per shader: PASS
```

### 5.2 构建

- `python build/run_build.py`，Debug `win-amd64-librw_d3d9-oal` / x64，0 errors。
- 交付 `reVC-HunterTest.exe` md5 `d4287c2a92d0a5820c7ef65fecaf1d8c`；官方 `reVC.exe` md5 `e59b548a60ef9e0d1ff834f497961c84` 未动。

### 5.3 自动测试

| 项 | 值 |
|----|----|
| 场景 | Ocean Beach 沙丘，相机 (469.0, -1596.6, 14.2)，行中心 (472.2, -1621.8) |
| 行 | `n=8`，`rowZ=12.9`，`groundMax=10.9`，间距 2.20 m，高 2.00 m |
| draw | 15（7 描边 + 8 填充；玻璃不描边） |
| 截图 | 8/8（1600×900 BMP） |
| 帧率 | 75 fps 封顶（Debug，窗口模式） |
| 日志 | `reVC-toon.log`：`GALLERY n=8`、每 5 s 的 draws/glass/weave/roughBias/env |

证据图：

- `toonrow.png`：整帧；`toonrow_crop.png`：材质行。
- `toonrow_glass_zoom.png`：玻璃放大，可看到后面的码头与行人。
- `toonrow_metal_zoom.png`：4 个钢球从镜面到哑光的反射梯度。

---

## §6 与历史问题的对应

1. **常量槽位**：旧的 c60–c63 / PS c64+ 约定是**错的**——它只看 librw 的占用，漏了 `BuildingLight3D` 的 PS c64–c82，结果是"一开材质球，整张地图变白模"。现在各模块分区私用（PS c128–c138 / VS c144–c148），见 §2.2 的表。
2. **状态污染**：入口 flushCache、抓真实设备状态、原值恢复；本轮新增 **BLENDOP** 抓取/还原，避免玻璃的 ADD 泄漏到后续 pass。
3. **硬编码还原**：不猜 CULL/混合值，只还原抓取值（MapLights3D 的教训）。
4. **透明物体与后续 pass**：玻璃不写深度时会被随后水面 pass 覆盖；已改为 z-write ON。这是本轮最关键的渲染 bug，现象是"玻璃完全看不见"，与材质/颜色无关。
5. **加载期卡顿**：`check_water_shader.py` / `check_cloud_shader.py` 的 5 s 预算复用到本模块。
6. **不平地面**：v1 的找平基台随展台一起删除；现在只取整行最高地面并把球悬空，避免沙丘埋球。

---

## §7 已知边界与后续

- **纯视觉**：无碰撞、无实体、不可射击；不进入流式加载。
- **不参与平面反射**：渲染在 `Water3D::RenderPlanarReflection()` 之后；水面倒影里没有这排球。
- **无雾/无贴图**：颜色是常量底色 + 程序织纹/环境；没有 TXD、UV 采样或三平面。
- **玻璃是单层加法近似**：没有折射、没有背面层，亮背景下偏"透明气泡"，暗背景下偏暗；只有一个玻璃球，因此不需要透明排序。
- **金属环境是程序化三色探针**，不是场景捕获；天空/地面颜色固定，不随天气和时间变化，但高光方向跟随太阳。
- **行是悬空的**（按要求删除展台）；如需落地，可把 `Row height` 调到 0.6 左右并自行加支撑物。
- **Debug 帧率**：75 fps 为窗口封顶值；draw 数固定 15，几何仅一个 1024 三角球网格 × 8。

---

## §8 文件与版本

| 文件 | 内容 |
|------|------|
| `src/render/ToonShade3D.h/.cpp` | 材质行、球网格、三材质 HLSL、状态隔离、调参全局量 |
| `src/core/re3.cpp` | `DebugMenuPopulate()` 的 **Toon** 组（4 命令 + 21 参数） |
| `src/core/main.cpp` | `RenderScene()` 挂载、`-toontest` 解析、`gbToonAutoTest` |
| `src/core/Game.cpp` | `Process()` / `ShutdownRenderWare()` 钩子 |
| `src/skel/win/win.cpp` | `-toontest` 解析（复用 `-watertest` 关卡加载链路） |
| `src/core/main.h` | `gbToonAutoTest` 声明 |
| `build/reVC.vcxproj` | 新编译单元/头文件 |
| `build/check_toon_shader.py` | 5 s 着色器编译门槛，接入 `run_build.py` |
| `build/run_toontest.py` | 自动测试驱动 |

| 版本 | 日期 | 内容 |
|------|------|------|
| v1.0 | 2026-11-11 | 7 个基座展台 + 找平基台，Candy/Comic 调色板，色阶/高光/边缘光/描边 |
| v2.0 | 2026-11-11 | 按需求删除全部展台；改为 8 球悬空一行：玻璃、棉布、4 档粗糙度钢、金、铜；新增环境反射、加法玻璃（含 z-write 修复）、织纹、7 个材质参数 |
