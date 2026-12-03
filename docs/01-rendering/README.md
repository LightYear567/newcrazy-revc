# 渲染模块总览

风格化渲染层：卡通材质、卡通角色、动态天空、远景灯光、爆炸特效可见性。
目标是把原版 GTA VC 的写实色调改成**卡通/漫画风**，同时保证 8 km 视距下
特效和灯光仍然可见。

---

## §0 TLDR

| 子模块 | 一句话 | 状态 | 详细文档 |
|--------|--------|------|----------|
| 卡通材质 | 8 个材质球画廊，验证玻璃/棉布/4 档粗糙度钢/金/铜 | 完成（测试场景） | [toon-materials.md](toon-materials.md) |
| 卡通角色 | 「荧」MMD 模型，硬色阶 + 焊接法线描边 + 脸部 SDF 交界 | 完成（静态姿势） | [toon-characters.md](toon-characters.md) |
| 动态天空 | 全屏穹顶 pass：渐变 + 太阳/月亮 + 星空 + 3 层滚动云 | 完成 | [sky.md](sky.md) |
| 远景灯光 | 4,004 个 2dfx 光点实例化，7 套分区配色，1000 m 可见 | 完成 | [lighting.md](lighting.md) |
| 爆炸特效 | 13 种粒子创建距离 8500 m + 远裁剪绕行 + 最小 26 px | 完成 | [explosion-vfx.md](explosion-vfx.md) |
| 太阳阴影 | 建筑动态日光阴影 | **已终止**（默认关） | [building-shadows.md](building-shadows.md) |

---

## §1 渲染链路现状

主线是 **`NewRenderer = 0`**（旧渲染路径）：每实体 1 次 instance、每材质 1 次 draw，
`RenderEffects` 里按固定顺序提交各层。所有风格化模块都挂在这条路径上，
**没有**改成延迟渲染或 GPU driven。

新增 pass 的挂载点集中在 `src/core/main.cpp` 的 `RenderEffects` / `RenderScene`：
顺序是 世界 → 玻璃 → 水体 → 特效 → 碎片 → 粒子 → corona。
挂错位置的表现通常是「被水面盖掉」或「被雾吃掉」。

---

## §2 硬约束：着色器常量槽位

**这是本工程最容易炸的地方。** D3D9 的 `ps_c*` / `vs_c*` 是全局设备状态，
两个模块写同一个寄存器，后写的赢，结果是**整张关卡变白模**（不是因为贴图丢了，
是常量被覆盖后光照算成 0）。

各模块的私有区间：

| 模块 | 区间 |
|------|------|
| `ToonChar3D` | PS **c96–c109**，VS **c112–c116** |
| `BuildingLight3D` | PS **c64–c82** |
| `ToonShade3D` | 独立的 `default_amb_VS` / `default_tex_PS`，不抢槽 |
| `Clouds3D` | 自己的全屏 pass，常量自带 |

加新模块前先在这个表里登记一段空闲区间，并在 `docs` 里写清楚。

---

## §3 各层之间的耦合

- **天空 ↔ 水面**：`Water3D::RenderPlanarReflection` 的镜像通道复用天空 pass，
  水面才有云层倒影。天空 pass 的状态隔离（viewport / 裁剪面）必须完整还原，
  否则镜像通道会把后续所有绘制翻掉。
- **天空 ↔ 太阳**：太阳盘在 `CLOUD3D_PS` 里画，旧 `CCoronas` 太阳与旧水面太阳条带
  在 stylized 路径下已门控掉，避免出现两个太阳。
- **灯光 ↔ 雾**：相机 >120 m 时雾起点推到 1,100 m、远裁剪 3,400 m；
  远景灯光可见性依赖这个调整，改雾的参数会连带影响夜景。
- **特效 ↔ 远裁剪**：8 km 粒子靠绕开 far clip 绘制，任何新增的远景层
  （碎块、灯光）都要用同一套「拉近绘制深度 + 最小像素高度 + 关雾」三件套。

---

## §4 复现 / 自动测试

```bash
# 卡通材质画廊（8 球 / 15 draw / 8 张截图）
python build/run_toontest.py

# 卡通角色（22,819 三角形 / 32 draw）
python build/run_chartest.py

# 通用链路（天空/灯光/爆炸特效）
REVC_FXTEST=1 python build/run_watertest.py
```

判定：`RESULT OK` + 8 张截图；材质画廊另有 `GALLERY n=8`，角色有 `PLACE`。

---

## §5 已知边界

- 卡通角色**无骨骼动画**，是静态绑定姿势（A-pose 已归一为站姿）。
- 卡通材质只有 8 个球，没有场景级应用（世界建筑仍是原版材质）。
- 太阳阴影已终止：`REVC_SHADOWS=1` 可重新启用，约 256 MB 显存。
- 天空是 2D 分层云景 + 穹顶，**不是**体积云。
