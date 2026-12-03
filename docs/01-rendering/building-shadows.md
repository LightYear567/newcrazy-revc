# 动态建筑太阳阴影 — 终止记录

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 日期：2026-11-09
> 状态：**任务终止，编译默认关闭**
> 交付：`reVC-ShadowTest.exe`（MD5 `7d47a3cd9f912b82e048846f3f6b5ec6`，与 `build\beach-build\reVC.exe` 相同）

---

## §0 TLDR

| 项目 | 结论 |
|------|------|
| 当前默认 | 太阳阴影**关闭**（`ms_shadowsDisabled = true`），启动日志 `shadows=0` |
| 保留功能 | 建筑动态日光照明（`BuildingLight3D`）继续生效，夜景不变 |
| 重新启用 | 仅显式设置 `REVC_SHADOWS=1` 才创建阴影资源 |
| 终止原因 | 用户手动飞行测试后决定终止；阴影的收益不足以匹配其复杂度/风险 |
| 显存占用 | 默认关闭时 0；`REVC_SHADOWS=1` 时约 256 MB（4 张 4096² R32F） |
| 相关文档 | `docs/01-rendering/lighting.md`（建筑日光/夜景部分仍然有效） |

---

## §1 需求与实现范围

需求：给建筑加入动态太阳阴影，且支持远距离（原话“接下来给建筑加入动态阴影，远距离阴影”）。

实现全部落在模块内，不动引擎：

- 主模块：`src/render/BuildingLight3D.cpp`（阴影 resource、级联、渲染、着色器采样）
- 钩子：`src/render/Renderer.cpp` 的 `RenderRoads` / `RenderEverythingBarRoads` 中各调一次 `BuildingLight3D::BeginFrame()`
- 构建：`build/build_beach.cmd`，Debug win-amd64-librw_d3d9-oal / x64（Debug 配置已开 `/O2`）
- 开关：
  - `REVC_SHADOWS=0/1`：关闭/启用（**现在默认关闭**）
  - `-noshadows` / `-nobuildingshadow`：命令行关闭
  - `-nobuildinglight`：连同动态日光一起关闭
  - `REVC_SHADOW_RES`、`REVC_SHADOW_NEAR_RES`、`REVC_SHADOW_STRENGTH`、`REVC_SHADOW_BIAS`、`REVC_SHADOW_OFFSET`、`REVC_SHADOW_SUN_STEP`、`REVC_SHADOW_NEAR_STEP`、`REVC_SHADOW_FAR_STEP`、`REVC_SHADOW_NEAR_SUN_STEP`、`REVC_SHADOW_NEAR=0`：调试/调参
  - `REVC_BUILDING_DEBUG=9/11/12/…`：阴影图与掩码可视化

最终形态（终止前的代码仍在仓库里）：

- **远层**：相机中心 1400 m 光空间方形，4096²，8×8 分块，双缓冲原子交换，边缘 480–650 m 距离淡出；
- **近层**：相机中心 320 m 方形，4096²，4×4 分块，双缓冲，纹素≈7.8 cm；
- **采样**：3×3 PCF；GPU 支持 R32F 线性过滤时自动切换 2×2 双线性 PCF；
- **更新策略**：每帧最多 1 个分块；近层优先（远层每 3 帧让 1 帧）；一轮分块全部完成后才交换图集；
- **淡出**：太阳高度 0.20→0.05（约 11.5°→3°）平滑减弱，低于 3° 完全关闭并停止重建；
- **级联中心按纹素对齐**，避免移动时阴影边缘游动；
- **夜景**：夜间无条件关闭阴影，开/关 A/B 像素级一致（见 §3）。

---

## §2 用户手动测试暴露的问题与根因

用户手动飞行测试时间段约 17:20–18:12（游戏内），反馈：

> “近距离生成很少的阴影，锯齿极大，闪烁几下就消失。接下来无论靠近任何建筑都没有阴影，全图没有阴影。”

定位到的根因：

1. **旧远层是全图光空间 AABB 图集**。太阳越低，投影越接近水平，全图在光空间里的深度/横向范围急剧膨胀，4096² 分到全图后每纹素可达数米——锯齿大、阴影稀疏的直接原因。
2. **旧远层直接覆盖正在采样的图集**。64 个分块逐个 `StretchRect` 进唯一远图集，重建期间新旧快照混合，表现为“闪几下”。
3. **太阳低于约 3° 后阴影已无物理意义**，旧代码仍继续重建，放大了破碎长条；**夜间本来就没有太阳阴影**，而用户测试后半段已进入夜间，所以“之后全图没有阴影”是预期行为，不是崩溃。
4. **建筑渲染 atomic 的流式加载限制**：`missingAtomic` 计数很高，远处/卸载模型不投影；这是低耦合方案无法彻底解决的。
5. 阴影只作用于走 `BuildingLight3D` 管线的 prelit 静态地图批次（含地面/建筑），部分物体不接收。

---

## §3 终止前完成的修复与实测

在决定终止前已按“低耦合”路线完成重构，并做了如下验证（`-watertest` 自动飞行截图，75 fps 左右）：

| 场景 | 结果 |
|------|------|
| 12:00 街道/高空 | 近层/远层阴影正常，建筑墙面投影方向正确 |
| 17:00 屋顶旋转视角 | 长阴影正常，无白屏/破碎掩码 |
| 18:00→18:30 | 阴影随太阳高度平滑变淡直至消失，无碎片 |
| 23:00 阴影开/关 A/B | PSNR 58.9 dB，差异仅来自人物/NPC 动画帧 |
| 垂直上升 224 m（9 次近层重建） | 阴影持续存在，无丢失 |
| 性能 | 近层分块 ≈0.3–1.1 ms，远层 ≈0.1–1.0 ms，帧率 ≈75 |

结论：修复后阴影本身可用了，但用户评估后决定终止该功能，故本次按终止处理，默认关闭。

---

## §4 当前代码状态（重要）

`src/render/BuildingLight3D.cpp` 中 `BuildingLight3D::Init()`：

```cpp
// Sun shadows are shelved: the compiled default is off, and only an
// explicit REVC_SHADOWS=1 re-enables the experimental cascades.
ms_shadowsDisabled = true;
const char *shadows = getenv("REVC_SHADOWS");
if(shadows != nil && atoi(shadows) != 0)
    ms_shadowsDisabled = false;
```

- 默认启动：不编译阴影 pass、不创建图集、不执行 `BeginFrame` 阴影更新，`shadowParams.w = 0`，着色器采样分支直接返回 1（无阴影）。
- 启动日志：`init: dynamic map daylight active (... shadows=0)`；不会出现 `shadow: far ...` / `shadow stats ...`。
- **动态建筑日光照明仍然启用**，夜景路径未改动。
- 代码与资源路径完整保留，便于将来恢复或对比。

验证截图：`noshadow_noon_28s.png`（正午墙面无投影，日光照明正常）。

---

## §5 文件清单

| 文件 | 说明 |
|------|------|
| `src/render/BuildingLight3D.cpp` | 建筑日光 + 阴影模块（阴影默认关闭） |
| `src/render/BuildingLight3D.h` | 接口：`Init/Shutdown/BeginFrame/Render/IsActive` |
| `src/render/Renderer.cpp` | 两处 `BuildingLight3D::BeginFrame()` 钩子 |
| `build/reVC.vcxproj` | Debug x64 开启 `/O2`、ProgramDatabase |
| `build/build_beach.cmd` | 构建脚本（输出 `build\beach-build\reVC.exe`） |
| `reVC-ShadowTest.exe` | 本次交付二进制（阴影默认关闭） |

资产：`REVC_SHADOWS=1` 时创建远/近各两张 4096² R32F 图集（约 256 MB 显存）+ 1024² 临时刻图与深度；默认关闭时为零。

---

## §6 如需恢复

1. 启动时设 `REVC_SHADOWS=1`（不改代码即可本地启用）。
2. 若希望重新评估：优先验证 §2 中的“流式 atomic 缺失”和“远层纹素密度”两项；这两项是当时剩余的主要观感瓶颈。
3. 如确定长期保留，建议把阴影资源改为按需分配（首次 `REVC_SHADOWS=1` 时才创建），避免默认构建的代码体积/维护成本。
