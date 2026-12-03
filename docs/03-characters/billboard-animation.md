# 纸片人动画升级：从 4 fps 翻书到 60 fps

> **状态：已否决（2026-11-02）**。本方案的全部结论（VAT 混合、双帧溶解、DXT5、16 帧）都属于"如何让 2D billboard 更像 3D"的范畴，用户实测判定为一眼假。整条 T1 billboard 路线废弃，替代方案见《海滩万人60帧方案》§12（真 3D + VAT + 硬件实例化）。本文仅作历史记录与技术存档，**不要再按本文实施**。
>
> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC）
> 关联文档：《海滩万人60帧方案》v1.0（`docs/02-performance/beach-10000-60fps.md`）
> 基线：`build\hunter-flight-test-20261102-40`
> 实测资产：12 个沙滩 ped，平均 **909 顶点 / 690 三角 / 24 骨骼**
> 文档版本：v1.0（2026-11-02）

---

## §0 TLDR

| 问题 | 答案 |
|------|------|
| 能不能用顶点动画？ | **能，而且这是"看不出是纸片"的唯一正解**——但只该用在 35–120 m 这一段（约 1,100 人）。全 1 万人用 VAT 是 9.09 M 顶点/帧，和全高模一样撞顶点墙。 |
| 现在为什么明显？ | 不是分辨率问题：walk **4 帧 × 240 ms = 4.2 fps**，一条 960 ms 的步态周期只有 4 张画；60 fps 显示器上同一张图重复 14 帧。再叠加 8 方向（45° 一档）的角度跳变。 |
| 推荐什么？ | 三层：**T0 骨骼（0–35 m）/ T1 顶点动画网格（35–120 m）/ T2 翻书（120 m+，16 帧 + 双帧混合）**。三层共用同一个 `phase`，切换时姿势完全对齐。 |
| 代价 | T1 增加 **≈1.0 M 顶点/帧（1.3 ms GPU）**、显存 **8 MB**、CPU **0**；T2 图集从 24 MB RGBA8 换成 24 MB DXT5（4 倍帧数，显存不变）。 |
| 只想要最小改动？ | 先把 walk 从 4 帧加到 16 帧 + 双帧混合，1 天，能消掉 80% 的"跳帧感"（§5）。 |

---

## §1 为什么现在一眼就是纸片

拆成三个独立的量化维度，别混在一起谈：

| 维度 | 现状 | 人眼阈值 | 结论 |
|------|------|----------|------|
| **时间** | walk 4 帧 / 960 ms = **4.2 fps**；idle 2 帧 / 520 ms = 3.8 fps | 低于 24 fps 就明显跳；低于 12 fps 像定格动画 | **主因** |
| **角度** | 8 个方位，**45° 一档** | 35 m 处屏高 94 px，22.5° 的偏差在轮廓上约 5–8 px | 次要，但靠近时很扎眼 |
| **光照/接触** | 捕获时烘焙一次光照；无投影；脚底无接触暗部 | — | 与帧率无关，但决定"像不像" |

也就是说：**即使把帧率做到 60 fps，只要还是 8 向翻书，35 m 处的转身依然会"啪"一下换一张。**

现有帧率有多低：`aCrowdStripFrameMs = {260, 300, 240}`、`aCrowdStripFrames = {2, 2, 4}`（`BeachNightlife.cpp:242`），`WriteCrowdBillboard` 用 `t / frameMs % frames` 选帧（`:1206`）。一条真实步态周期约 1.0 s，正好被 4 张画覆盖。

---

## §2 五种做法与代价（都按 1,100 人算）

| 做法 | 时间分辨率 | 角度 | 顶点/帧 | 显存 | 与高模的差距 |
|------|-----------|------|--------:|-----:|--------------|
| 现状 4 帧翻书 | 4.2 fps | 8 向 | 4.4 k | 24 MB | 一眼假 |
| 16 帧 + 双帧混合 | 视觉 ~60 fps | 8 向 | 4.4 k | 24 MB | 中（角度仍跳） |
| **VAT 网格（推荐 T1）** | **真 60 fps（纹理插值）** | **连续** | **1.0 M** | **8 MB** | **小** |
| GPU 蒙皮 + 实例化 | 真 60 fps | 连续 | 1.0 M | 1.2 MB/帧常量 | 最小（可混合、可看向） |
| 减面网格 + VAT | 真 60 fps | 连续 | 0.17 M | 3 MB | 小（>40 m 不可辨） |

**为什么全 1 万人不用 VAT**：909 × 10,000 = **9.09 M 顶点/帧**，和全高模撞的是同一堵墙（§3.2 的 A 方案）。VAT 解决的是"动画精度"，不解决"顶点预算"。所以它只能覆盖**看得清的那一段**。

**为什么不用 GPU 蒙皮**：它需要每帧给每个实例上传 24 根骨骼（1,100 × 1.1 KB = 1.2 MB/帧），还要 CPU 端算 26,400 个矩阵（≈6.4 MB 写入）。对固定动画集的群众来说，VAT 是同样平滑、成本低一个数量级的做法。GPU 蒙皮留给 T0（真 CPed 已经在做）。

---

## §3 目标架构：三层共用一套相位

```
 0m            35m                          120m                    800m
  |--------------|----------------------------|----------------------|
  T0 骨骼动画     T1 顶点动画网格（VAT）        T2 翻书 16 帧 + 双帧混合
  ≤160 人         ~1,100 人                    ~8,700 人
  909 顶点/人     909 顶点/人                  4 顶点/人
  24 骨骼硬件蒙皮  纹理采样插值                 8 向 × 32 帧
  1 draw/人       12 draw（实例化）            12 draw（实例化）
```

**三层共用的 `SCrowdRecord` 字段**（新增/复用）：

```c
uint16 phase;    // 动画相位 0..65535，一条记录一生不变（升级/降级都不重置）
uint16 speed;    // 1.0–2.0×，与地面步速同步
uint8  strip;    // idle / chat / walk
```

- **T2 → T1/T0**：`frame = frac((time*speed + phase) * fps)`；VAT 和翻书用同一公式，只是 T2 取整帧，T1 取 f0/f1 插值。
- **T1 → T0（升级成 CPed）**：`CAnimBlendAssociation::SetCurrentTime(phase * cycleLen)`（`AnimBlendAssociation.h:78`，`BeachNightlife.cpp:1459` 已有同样用法）。
- **T0 → T1（降级）**：从 ped 当前动画时间反算 `phase`，写回记录。

这一步是"完全看不出来"的关键：**换表示方式时姿势必须连续**，否则再高的帧率也会在 35 m 处"换个人"。

---

## §4 T1：顶点动画（VAT）落地细节

### 4.1 烘焙

复用现成的姿势管线（`PoseCrowdCaptureClump`，`BeachNightlife.cpp:1456`）：`SetCurrentTime(t)` → `RpAnimBlendClumpUpdateAnimations` ×2 → `RpHAnimHierarchyUpdateMatrices`。差别只是**不渲染成像素，而是把蒙皮后的顶点写进纹理**：

```
for model in 12:
  for strip in {idle:16, chat:16, walk:32}:
    clump = CreateInstance(); RpAnimBlendClumpInit(clump); BlendAnimation(...)
    for f in frames:
      assoc->SetCurrentTime(f / fps)
      RpAnimBlendClumpUpdateAnimations(clump, 0, false); (..., true)
      RpHAnimHierarchyUpdateMatrices(hier)
      mat = RpHAnimHierarchyGetMatrixArray(hier)
      for v in 909 verts:
        p = Σ (w_i * (mat[bone_i] × bindVert[v]))     // RpSkin 权重，4 骨/顶点
        writeTex(v, f, p)
```

- 一次烘焙：12 模型 × 64 帧 × 909 顶点 = **70 万次混合**，纯 CPU 约 0.1–0.3 s；可以像现在捕获图集那样每 500 ms 烘一个模型，分散到启动期，不卡帧。
- 权重来源：librw 的 `rw::Skin`（`src/rwplugins.h:193`），`numBones / numWeights / indices / weights / inverseMatrices` **全是 public 字段**，可以直接读，不需要改渲染器。
- 注意包含路径：`src/rw.h` 写的是 `#include "src/rwbase.h"`，引号包含会先相对 `src/` 解析，**实际命中的是 `src/src/*.h`**（`src/src/` 是一份完全相同的副本，逐字节比对无差异）。以后改头文件要两处一起改。

### 4.2 纹理布局

| 纹理 | 格式 | 尺寸 | 每模型 | 12 模型 |
|------|------|------|-------:|--------:|
| 位置 | `A16B16G16R16F` | 909 × 64 | 455 KB | 5.5 MB |
| 法线 | `A8R8G8B8`（八面体编码） | 909 × 64 | 227 KB | 2.7 MB |
| **合计** | | | **682 KB** | **8.2 MB** |

宽 = 顶点索引，高 = 帧索引。16 位定点对 2 m 高的人体是 **0.03 mm** 精度，足够。

### 4.3 顶点着色器

**不要依赖顶点纹理过滤**（D3D9 对 float 纹理的 VTF 过滤支持参差），手工双帧插值：

```hlsl
float  t   = frac((Time * speed + phase) * fpsInv) * (FRAMES - 1);
float  f0  = floor(t), f1 = min(f0 + 1, FRAMES - 1), k = t - f0;
float3 p0  = tex2Dlod(vatPos, float4((vi+0.5)/VERTS, (f0+0.5)/FRAMES, 0, 0)).xyz;
float3 p1  = tex2Dlod(vatPos, float4((vi+0.5)/VERTS, (f1+0.5)/FRAMES, 0, 0)).xyz;
float3 pos = lerp(p0, p1, k);        // ← 这一段就是"和骨骼动画一样平滑"
```

- 实例属性（24 B）：`pos.xyz`、`heading`、`phase`、`speed`、`flags`、`scale`。
- 每模型一次 `DrawIndexedPrimitive`，1,100 个实例 → **12 次 draw**。
- 光照**必须复用 T0 的同一套常量**：`lightingCB_Shader(atomic)` + `uploadMatrices(atomic->getFrame()->getLTM())`（`custompipes_d3d9.cpp:97`、`:99`）。否则 35 m 交界处会出现光照断层，比跳帧更明显。

### 4.4 成本

| 项 | 数值 |
|----|------|
| 顶点/帧 | 1,100 × 909 ≈ **1.0 M** |
| 三角/帧 | 1,100 × 690 ≈ 0.76 M |
| GPU | ≈ **1.3 ms**（按 0.79 G 顶点/s） |
| CPU | **0**（记录层已有位置/相位，无需 CPed、无需骨骼） |
| draw | 12 |
| 显存 | 8.2 MB |
| 带宽 | 顶点纹理 2 次采样/顶点 = 2 M texel/帧，可忽略 |

> 如果日后做离线减面（909 → 150 顶点、690 → 250 三角），同样的 1,100 人只要 **0.17 M 顶点 / 0.2 ms**，而且 40 m 外视觉无差。这是性价比最高的后续优化，但需要减面工具，不在本期。

---

## §5 T2：翻书的时间超采样（1 天见效的最小改动）

不改架构，只改图集和采样：

1. **帧数**：walk 4 → **16**（960 ms 周期，60 ms/帧）；idle 2 → **8**；chat 2 → **8**。行数 8 → **32 行**。
2. **图集**：512×1024 → **512×4096**，同时转 DXT5（1 B/px）。
   - 现状 12 × 512×1024 RGBA8 = 24 MB
   - 之后 12 × 512×4096 DXT5 = **24 MB**（帧数 ×4，显存不变）
   - DXT5 的边缘劣化在 27 px 高的远景 sprite 上不可见——因为近处已经交给 T1 了。
3. **双帧混合**：采样 f 和 f+1，先 lerp RGBA 再 alpha test（**不用 alpha blend，不需要排序**）：

```hlsl
float4 a = tex2D(tex, uv0);
float4 b = tex2D(tex, uv1);
clip(lerp(a.a, b.a, k) - 0.03);
return lerp(a, b, k);
```

代价：多一次纹理采样，2 万次/帧，可忽略。收益：16 fps 内容在 60 fps 上看起来像 40–60 fps。

4. **可选**：捕获 8 帧，用光流离线插出 16 帧（省一半捕获时间，代价是遮挡区有轻微拖影）。属于锦上添花，不建议第一版做。

---

## §6 帧率之外，还有三件事决定"看不出来"

| 问题 | 现状 | 做法 | 成本 |
|------|------|------|------|
| **没有投影** | 高模有阴影，纸片人没有；35 m 外一眼能看出谁是真身 | 每个纸片人加一个 32×32 的 blob shadow 四边形，跟主实例同缓冲、同 draw，PS 直接采样径向渐变 | 10,000 × 2 三角 = 20 k 三角，≈0.02 ms |
| **光照被烘死** | 图集在启动时按当时的光照渲染，黄昏/夜晚整片人群还是白天的亮度 | ① 捕获 3 套（正午/黄昏/夜）图集并按 timecycle 选条带；或 ② PS 里乘一个 `当前环境光 / 捕获时环境光` 的全局 tint（1 行代码，先做这个） | ① 显存 ×3；② 0 |
| **俯视露馅** | 纸片人永远竖直朝向相机，从直升机往下看是"立着的卡片" | 俯角 >45° 时：把 T2 半径收到 60 m、其余交给 T1（VAT 是真 3D）；或补一条 top-down 条带 | 中 |

第 1 条（blob shadow）是投入产出比最高的：**人眼判断"这是不是真人"极度依赖接地阴影**，比帧率更敏感。

---

## §7 分阶段与验收

| 阶段 | 内容 | 工期 | 预期 | 状态 |
|------|------|------|------|------|
| **V1a** | walk 4 → **12 帧**（80 ms，周期仍 960 ms） | 0.5 天 | 行走 4.2 → 12.5 fps，显存 24 → 48 MB | **已完成**（2026-11-02） |
| **V1b** | 双帧交叉溶解（运行时编译的自定义 VS/PS） | 0.5 天 | 12.5 fps 的翻书在 60 fps 上连续，插帧感消失 | **已完成**（2026-11-02） |
| **V1c** | DXT5 图集 | 0.5 天 | 显存 48 → 12 MB，采样带宽降到 1/4 | 未开始（不阻塞观感） |
| **V2** | T1 顶点动画（12 模型 × 64 帧烘焙 + 实例化管线 + 相位贯通） | 3–4 天 | 35–120 m 变成真 3D，角度跳变消失，与 T0 无差别 | 未开始 |
| **V3** | blob shadow + 时段 tint + 俯视策略 | 1–2 天 | 盲测通过 | 未开始 |

> V1a 的实现细节：条带表改成 `{0,2,4} / {2,2,12} / {260,300,80}`，图集高度由条带表推导（16 行 = 2048 px），捕获相机 z 改为 `baseZ + 8 - 行数`——原来硬编码的 `baseZ` 只对 8 行成立，加到 16 行会被正交视窗裁掉最后几行。

> V1b 的实现细节：几何体从 `rpGEOMETRYTEXTURED` 改成 `rpGEOMETRYTEXTURED2`，第二套 UV 存**下一帧**，`prelit.a` 存**溶解权重** `frac(t / frameMs)`，这样每个纸片人的混合相位都是自己的，一次 draw call 仍然覆盖整个 625 人分块，不需要 per-instance 常量。像素着色器做**预乘**交叉溶解：
> ```hlsl
> wa = a.a*(1-t); wb = b.a*t;
> c.rgb = (a.rgb*wa + b.rgb*wb)/max(wa+wb, 0.0039);
> c.a   = max(a.a, b.a);
> ```
> 直接 `lerp(rgba)` 会在轮廓上黑边、在重叠处变暗；预乘之后再取并集当覆盖率，轮廓始终稳定通过 alpha test，颜色平滑过渡。着色器在启动时用 `d3dcompiler_47.dll` 的 `D3DCompile` 编译内嵌 HLSL（`vs_2_0` / `ps_2_0`），**编译失败就退回原管线**，不会影响启动。`build/check_crowd_shaders.py` 可以在命令行离线验证这两段 HLSL。

**验收（A/B 盲测，这是唯一可信的标准）**：
- 同机位、同时间、同天气，录 3 段 10 s 视频（步行穿过人群 / 车载横移 / 直升机俯冲），每段随机截 10 帧；
- 让 5 个人指认"哪几个是纸片人"；
- **通过线：≥90% 的纸片人没有被指认出来**。
- 硬指标：`full=` 高模数不变的前提下，P95 帧时间增幅 < 1.5 ms。

---

## §8 风险

| 风险 | 处置 |
|------|------|
| librw 是预编译 `rw.lib`，树内 `src/*.cpp` 副本不参与构建 | 本方案只用 `rw::Skin` 数据 + 自定义 pipe，不需要改 librw；若真要改渲染器内部，得重编 `rw.lib` 或把源文件加进 `reVC.vcxproj`（同时去掉 `rw.lib`，否则重复定义） |
| D3D9 顶点纹理采样（VTF）在部分驱动上受限 | 启动时查 `D3DCAPS2` / `MaxVertexShaderVersion >= 3.0`，失败则 T1 退回翻书 |
| VAT 无法做动画混合（走→跑） | 群众不需要；真需要的角色留在 T0 |
| 16 帧图集捕获时间 ×4 | 每模型 256 个 tile，按每帧 8 个 tile 分帧捕获，避免一次性卡顿 |
| 相位对齐做错，切换时"换人" | 升级/降级各写一个断言：切换前后姿势矩阵差 < 阈值，否则日志报错 |
| 运行时编译 HLSL 依赖 `d3dcompiler_47.dll` | 缺失时 `CompileCrowdShader` 返回 nil，管线保持空 → 退回单帧翻书，游戏照常启动；发布前用 `build/check_crowd_shaders.py` 离线验证两段 HLSL |
| 交叉溶解在快速摆动肢体上留下重影 | walk 12 帧间隔 80 ms，相邻帧姿态差很小；idle/chat 是 2 帧来回，溶解后是连续钟摆。若实测仍有感，说明该距离该走 V2 的 VAT |
| 图集 16 行（2048 px）显存 48 MB | V1c 的 DXT5 把它压回 12 MB；不阻塞观感验收 |

---

## §9 代码索引

| 功能 | 位置 |
|------|------|
| 动画条带定义（2/2/12 帧） | `src/control/BeachNightlife.cpp:270-271` |
| 选帧 + 双帧溶解权重 | `WriteCrowdBillboard` `BeachNightlife.cpp:1432` |
| 溶解 HLSL（VS / PS） | `CROWD_SPRITE_VS_HLSL` `:1275`、`CROWD_SPRITE_PS_HLSL` `:1301` |
| 运行时着色器编译 | `CompileCrowdShader` `:1327` |
| 自定义渲染回调 | `CrowdSpriteRenderCB` `:1374` |
| 管线创建 / 降级开关 | `EnsureCrowdSpritePipeline` `:1403`（`ms_bCrowdFrameBlend`） |
| 分块几何体（2 套 UV） | `BuildCrowdChunk` `:1583` |
| 每帧写 quad / UV / 权重 | `UpdateCrowdChunkBillboards` `:1514` |
| 图集布局 / 捕获相机 | `SetupCrowdSpriteCamera` |
| 姿势烘焙入口（可复用） | `PoseCrowdCaptureClump` `:1766` |
| 模型捕获主流程 | `CaptureCrowdModel` `:1860` |
| 记录结构（加 phase/speed） | `:77-91` |
| 动画时间设置 | `CAnimBlendAssociation::SetCurrentTime` `src/animation/AnimBlendAssociation.h:78` |
| 自定义 d3d9 管线先例 | `src/extras/custompipes_d3d9.cpp:79` |
| 光照常量复用 | `custompipes_d3d9.cpp:97`、`:99` |
| 着色器构建（引擎自带） | `src/extras/shaders/make_hlsl.cmd` |
| 离线验证本方案 HLSL | `build/check_crowd_shaders.py` |

---

## §10 修订记录

| 版本 | 日期 | 内容 |
|------|------|------|
| v1.0 | 2026-11-02 | 首版：量化"插帧明显"的三个维度、五种做法对比、三层架构、VAT 烘焙与着色器细节、T2 超采样、阴影/光照/俯视补强、V1–V3 与盲测验收 |
| v1.1 | 2026-11-02 | V1b 落地并编译通过：第二套 UV 存下一帧 + `prelit.a` 存权重 + 预乘交叉溶解 PS，启动时用 `D3DCompile` 编译内嵌 HLSL，失败自动降级；V1c（DXT5）从 V1b 拆出独立排期 |
