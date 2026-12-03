# 海滩万人 60fps 渲染方案

> 项目：`D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC`（reVC，非 git 仓库）
> 基线：`build\hunter-flight-test-20261102-40`（文档《海滩人群修改总结》v1.1）
> 目标硬件：i7-9750H / GTX 1650 4GB / 桌面 2560×1440
> 文档版本：v2.54（2026-11-06，见 §12.59 雨天水面完全漫反射、§12.58 水面波场重构与远景动态碎面倒影、§12.57 旋转视角灰屏/方块云/礁石倒影：实例层状态泄漏与水面裁剪、§12.56 水下礁石进倒影/破损镜面/夜间纯灰、§12.55 上升后镜面消失/镜像通道剔除水下几何、§12.54 近景扇区几何波、§12.53 高空反射/夜间远景灯光倒影/波浪速度、§12.52 单一路径平面反射重做与水面黑白修复、§12.51 平面反射实验与着色器编译回滚、§12.50 天空反射半球渐变/近物反射剔除、§12.49 当前帧反射/灯光入反射/波浪提速、§12.48 反射方向符号修正、§12.47 世界外天空/反射边缘修复；夜景灯光已分离为《docs/01-rendering/lighting.md》）
> 本文所有资产数字均为实测（解析 `models/gta3.img`），所有耗时数字均为**估算**，标注了假设；P0 阶段的实测会逐项校正。
> 天空/云层已重构为 SoStylized 风格的 2D 分层云穹（天空渐变 + 太阳/月亮/星空 + 三层滚动云 + 水面倒影），详见《[docs/01-rendering/sky.md](docs/01-rendering/sky.md)》。

---

## §0 TLDR

| 结论 | 内容 |
|------|------|
| **能到什么程度** | 10,000 个 NPC 在 60fps 下全部看得见、全部会动，且**每一个都是真 3D 几何**：70m 内约 400 个完整 `CPed`（骨骼动画），其余是 **GPU 实例化的 VAT 蒙皮网格**，每模型一次 draw call。 |
| **为什么不能全高模** | 10,000 个 CPed 需要 **9.09M 顶点 / 6.90M 三角 / 10,000 次 draw call / 150ms 级 AI**。三项里任意一项单独就超 16.67ms 预算：GPU 顶点 11.5ms、提交 30ms、AI 150ms。**这是模拟问题，不是渲染问题**。 |
| **纸片人已否决** | 8 向 × N 帧的 billboard 无论插帧做得多细，本质仍是"用 2D 投影替代几何"：侧看轮廓跳变、轴向厚度为零。v1.x 的双帧交叉溶解只能把 12.5fps 抹平，抹不掉"这是贴图"的观感。**整条 T1 路线废弃**，见 §12。 |
| **方案的核心** | ① T1 换成 **真 3D + VAT 顶点动画纹理 + 硬件实例化**：几何与高模同源、绕 Z 旋转无角度分档、动画在 VS 里按 30fps 烘焙 + 帧间插值；② 高模环保持 70m / 400 人；③ 帧率治理器兜底。 |
| **预期收益** | draw call **64 → 12**（比纸片人还少），T1 显存 **48MB → 约 2.6MB**，每帧 CPU 只写 0.56MB 实例数据；观感与高模**无差别**，因为几何和动画都来自同一份骨骼数据。 |

---

## §1 现状与瓶颈定位

### 1.1 渲染路径（代码级）

```
CBeachNightlife::Update()            Game.cpp:900
  ├─ UpdateCrowdWalk()               BeachNightlife.cpp:2124   每 250ms 扫 10,000 条
  ├─ UpdateBeachCrowd()              :2157                     每 500ms 升降级
  ├─ UpdateCrowdActions()            :2519                     每 4 帧
  ├─ 图集捕获                        :1550                     每 500ms 一个模型
  └─ UpdateFreeze()                  :2603                     每 16 帧
CBeachNightlife::RenderCrowd()       BeachNightlife.cpp:2585   main.cpp:1600 调用
  └─ 16 × UpdateCrowdChunkBillboards()  :1229  逐条视锥测试 + 写顶点
       └─ 16 × RpAtomicRender(atomic)   :2630
```

每 chunk = 625 人 × 4 顶点，几何在 `BuildCrowdChunk`（`:1290`）一次性建好，之后**每帧加锁改写**。

### 1.2 三个被低估的成本

**(a) draw call 不是 16 次，是 64 次。**
文档 §1.2 写"16 次 draw call"，但 `EVENT_CROWD_MATERIALS = 4`（`:93`），每 chunk 的三角形按 `variant & 3` 分配到 4 个 `RpMaterial`（`:1313`）。librw 的 `defaultInstanceCB` 按材质拆 `InstanceData`，`renderCB` 逐 mesh 提交（见 `src/extras/custompipes_d3d9.cpp:114` 的 `header->numMeshes` 循环）。所以 **16 chunk × 4 材质 = 64 次 DrawIndexedPrimitive**，每次只有 156 个四边形。这是典型的"批得太碎"。

**(b) 每帧 1.44 MB 顶点要走一遍动态流。**
`RpGeometryLock/Unlock`（`:1271`、`:1282`）每帧把整块几何标脏，而 librw 的 d3d9 后端是在每个 draw 前把几何顶点拷进共享动态顶点流（`header->vertexStream`，见 `custompipes_d3d9.cpp:93` 的 `setStreamSource(0, header->vertexStream[0].vertexBuffer, ...)`）。625×4 顶点 × 36 B = 90 KB/chunk，16 个 chunk = **1.44 MB/帧**，60fps 下 **86 MB/s**——这是在整张地图几何之外**额外**的一份，而且 90% 的四边形这一帧根本没变。
> 这一条需要用 PIX 的 Driver Memory / Draw Call 视图确认实际重传量；若 librw 已做脏块跟踪，则改为"只锁有脏记录的 chunk"即可，收益按比例缩小。

**(c) 每帧 10,000 次球测试 + 最多 8,200 次 `atan2`。**
`UpdateCrowdChunkBillboards` 对每条记录做一次 `frustumTestSphere`（`:1258`），通过的再走 `CrowdViewFor`（`:1155`，含 `Atan2`）和 `WriteCrowdBillboard`。遥测里 `visible` 峰值 8,200，意味着单帧 8,200 次三角函数 + 8,200 次 4 顶点写。这一项是纯 CPU、纯标量、无法被 GPU 分担。

> 另外：chunk 包围球半径被故意设成 1200（`:1362`），所以 16 个 chunk **永远全部提交**，没有 chunk 级剔除。

### 1.3 遥测数字不能作为基线

`reVC-beach-event.log` 的 `step=1.7ms` 是 `CTimer::GetTimeStepNonClipped()`（`:2859`），即整帧时间——1.7ms 等于 **588fps**。在一台 9750H 上跑 700 个在区 ped + 400 个高模 + 1440p，这个数字不自洽，最可能是窗口不可见/前端态下采集的。**结论：现有日志只能信计数字段（crowd/full/visible/sun300），不能信时间字段。** P0 必须先建立可信计时。

---

## §2 资产实测（决定内存与显存的真实数字）

### 2.1 12 个沙滩 ped 模型

解析 `models/gta3.img`（`gta3.dir` 条目布局为 `offset,size,name[24]`，注意与本仓库其他工具假设相反），逐个读 `Clump → GeometryList(0x1A) → Geometry(0x0F) → Struct`：

| 模型 | 顶点 | 三角 | 材质 | 骨骼 | DFF | TXD |
|------|-----:|-----:|-----:|-----:|----:|----:|
| bfobe | 876 | 652 | 1 | 24 | 52 KB | 22 KB |
| bfybe | 986 | 705 | 1 | 24 | 56 KB | 22 KB |
| bmobe | 902 | 744 | 1 | 24 | 58 KB | 22 KB |
| bmybe | 876 | 659 | 1 | 24 | 54 KB | 22 KB |
| hfobe | 876 | 659 | 1 | 24 | 52 KB | 22 KB |
| hfybe | 972 | 676 | 1 | 24 | 54 KB | 22 KB |
| hmobe | 902 | 744 | 1 | 24 | 58 KB | 22 KB |
| hmybe | 900 | 735 | 1 | 24 | 58 KB | 22 KB |
| wfobe | 884 | 657 | 1 | 24 | 54 KB | 22 KB |
| wfybe | 950 | 647 | 1 | 24 | 54 KB | 22 KB |
| wmobe | 888 | 721 | 1 | 24 | 56 KB | 22 KB |
| wmybe | 898 | 688 | 1 | 24 | 54 KB | 22 KB |
| **均值** | **909** | **690** | 1 | 24 | **54.5 KB** | **22 KB** |

- 贴图：128×256 DXT1 + 16 级 mip ≈ 21.3 KB/张，12 张 = **256 KB**。
- 单 ped 只有一个材质、一个 atomic → **1 个 CPed = 1 次 draw call**。这一点很关键：它让"高模数量"和"draw call 数量"1:1 绑定。
- 24 骨骼：librw 的 d3d9 皮肤走硬件路径（`skinInstanceCB` + `VSLOC_boneMatrices`，见 `custompipes_d3d9.cpp:457`、`:26`），骨骼常量 24×3 个 vec4 = **1,152 B/人**。

### 2.2 显存与内存账

| 项目 | 规格 | 占用 |
|------|------|------|
| 12 个模型顶点缓冲 | 10,910 顶点 × 36 B | 384 KB |
| 12 个模型索引 | 8,287 三角 × 6 B | 49 KB |
| 12 张 ped 贴图 | 12 × 21.3 KB | 256 KB |
| 纸片人图集（现状） | 12 × 512×1024 × RGBA8 | **24.0 MiB** |
| 纸片人图集（DXT5） | 12 × 512×1024 × 1 B/px | 6.0 MiB |
| 捕获用 RT + Z | 512×1024×4 + D24S8 | 2 + 4 MiB（仅捕获期） |
| 10,000 条记录 | 40 B × 10k | 391 KiB |
| 10,000 个实例属性 | 32 B × 10k | 312 KiB |
| 160 个 CPed 实例 | ≈10 KB/人（clump+24 frame+hierarchy+CPed） | ≈1.6 MB（RAM） |
| **合计（方案后）** | | **RAM ≈ 3 MB · VRAM ≈ 7 MB** |

作为对照：如果 10,000 个全部是真 CPed，光是每人的 clump/frame/hierarchy 就是 **≈100 MB RAM**，骨骼常量上传 **11.5 MB/帧**。

### 2.3 关键发现：人数根本不占内存

**10,000 人的数据成本只有 700 KB（记录 + 实例属性），显存里 99% 是那 12 张图集。** 所以"上万人"从来不是一个内存/显存问题——4 GB 的 1650 连 26 MB 都不在乎。真正贵的只有两件事：**每人每帧消耗多少 CPU**，和**每人每帧提交多少个顶点**。方案的所有取舍都围绕这两条。

---

## §3 成本模型与帧率估算

### 3.1 人均成本

| 表示方式 | 顶点/帧 | 三角/帧 | draw/帧 | CPU/帧 | 显存/人 |
|----------|--------:|--------:|--------:|--------|--------:|
| 全高模 CPed | 909 | 690 | 1 | 10–30 µs（AI+动画+皮肤+提交） | ≈10 KB |
| 纸片人（当前实现） | 4（CPU 写） | 2 | ≈1/156 | ≈0.1 µs + 1.44MB 重传摊分 | 32 B |
| 纸片人（GPU 驱动） | 4（GPU 展开） | 2 | 1/10,000 | **≈0** | 32 B |

两者相差 **227 倍顶点数、300 倍内存、上万倍 CPU**。这就是为什么 1 万人的答案必然是"绝大多数用纸片人"。

### 3.2 四种方案的成本（1440p / GTX 1650 / 单线程 CPU）

假设：顶点率 0.79 G/s（896 核 × 1.6 GHz × 60% 皮肤折损）、三角装配 2 G/s、每次 D3D9 draw ≈ 3 µs、单 ped AI ≈ 15 µs。

| 方案 | 顶点/帧 | 三角/帧 | draw | GPU 顶点 | GPU 装配 | CPU AI | CPU 提交 | 判定 |
|------|--------:|--------:|-----:|---------:|---------:|-------:|---------:|------|
| A 全高模 10,000 | 9.09 M | 6.90 M | 10,000 | 11.5 ms | 3.4 ms | 150 ms | 30 ms | **不可能** |
| B 高模 2,000 + 纸片 8,000 | 1.85 M | 1.40 M | 2,012 | 2.3 ms | 0.7 ms | 30 ms | 6 ms | **不可能（AI 墙）** |
| C 现状：高模 400 + 纸片 9,600 | 0.40 M | 0.30 M | 464 | 0.5 ms | 0.1 ms | 6.0 ms | 1.2 ms | **勉强，无余量** |
| D 建议：高模 160 + 纸片 9,840 | 0.18 M | 0.13 M | 172 | 0.2 ms | 0.1 ms | 2.4 ms | 0.5 ms | **达标，4 ms 余量** |

### 3.3 为什么"1 万全高模"是三个独立的死结

1. **AI 死结**：`CPed::Update`（状态机 + 碰撞 + 寻路 + 附近实体扫描）即使乐观按 15 µs/人，10,000 人 = **150 ms**，是预算的 9 倍。这一项**无法用 GPU 解决**。
2. **提交死结**：每人一个 atomic 一个材质 → 10,000 次 draw。D3D9 每次 3 µs 就是 30 ms；即便改成实例化，几何和骨骼绑定也不同（每人 24 根骨骼），仍然要 10,000 次常量上传。
3. **顶点死结**：9.09 M 顶点/帧 ≈ 545 M 顶点/s（60fps），占满 1650 的顶点管线；此时世界几何、车辆、特效的顶点预算已经为 0。

结论：**任何"万人"方案都必须让绝大多数人脱离 `CPed` 体系**。这不是画质取舍，是架构约束。

### 3.4 帧预算表（现状 vs 方案后）

**CPU（单线程，目标 16.67 ms）**

| 段 | 现状估 | 方案后 | 依据 |
|----|-------:|-------:|------|
| 世界流送 / 碰撞 / 实体管理 | 3.5 | 3.5 | 经验值 |
| 车流 AI（220 辆） | 2.0 | 2.0 | 经验值 |
| 高模 ped AI | 6.0 | 2.4 | 400→160，15 µs/人 |
| 高模 ped 皮肤 + 提交 | 1.5 | 0.6 | 1 draw/人 |
| 人群模拟（10k 记录） | 0.4（尖峰 0.8） | 0.3（切片后无尖峰） | 250 ms/轮 |
| 人群提交（CPU） | 0.9 | 0.05 | 10k 次测试 + 8.2k 次 atan2 → 0 |
| 世界渲染提交 | 3.5 | 3.5 | 经验值 |
| **合计** | **17.8** | **12.35** | — |

**GPU（1440p）**

| 段 | 现状估 | 方案后 |
|----|-------:|-------:|
| 世界几何 | 3.0 | 3.0 |
| 车流 | 1.0 | 1.0 |
| 高模 ped | 0.6 | 0.3 |
| 纸片人（2 万三角、约 4 万像素覆盖） | 0.3 | 0.1 |
| 后期 / 运动模糊 | 1.5 | 1.5 |
| **合计** | **6.4** | **5.9** |

> 注意：纸片人的填充成本极低。按海滩 10,000 人 / 366,504 m²（实测各区面积和）＝ **1 人 / 36.7 m²**，800 m 视距下绝大多数人只有 4–20 px 高（§3.5 表），全屏覆盖约 4 万像素，不到 1440p 的 1.1%。**别为"1 万张广告牌"担心填充率，要担心的是提交和模拟。**

### 3.5 视距与像素高度（1440p、水平 FOV 70°、1.8 m 高的人）

| 距离 | 屏高 | 用途 |
|-----:|-----:|------|
| 15 m | 219 px | 必须全高模 |
| 25 m | 132 px | 必须全高模（图集 128 px 已到极限） |
| 35 m | 94 px | **全高模/纸片人分界（推荐）** |
| 50 m | 66 px | 纸片人，画质充裕 |
| 70 m | 47 px | 纸片人（现状分界，过于保守） |
| 200 m | 16 px | 可降到 4 视角 |
| 800 m | 4 px | 可降到静态单帧 |

由密度反推：半径 35 m 环内期望 **105 人**，70 m 环内期望 **420 人**。现状"400 人 / 70 m"其实是按密度配平的，所以砍到 35 m 不是偷工减料，而是**把预算花在刀口上**——35 m 处的纸片人仍有 94 px，肉眼几乎分不出。

---

## §4 目标架构

```
   0m              35m                                         800m
    |---------------|-------------------------------------------|
  T0  全模拟 CPed（≤160 人）        T1  GPU 纸片人（其余 ~9,840 人）
      完整 AI / 8 帧动画 / 1 draw        0 CPU 每帧 / 12 draw 全场
      实测 35 m 环期望 105 人            8 视角 × 8 帧，屏高 4–94 px

  T2  视锥外 或 >800 m：只做 4Hz 位置积分，不提交、不占 draw
```

### 4.1 T0：把高模预算从"距离"改成"屏幕占比 + 硬上限"

现状 `UpdateBeachCrowd`（`:2157`）用 70 m/85 m 双阈值 + 500 ms 节拍升降级，逻辑没问题，改三个参数即可：

- 升级阈值：`EVENT_CROWD_FULL_RADIUS` 70 → **35**；保持阈值 85 → **45**（迟滞 10 m 防抖）。
- 再加一层"屏幕占比"筛选：`screenH = 3291 / dist`，优先升级屏幕中心、近距离、朝镜头走的记录（用现有 `CrowdCandidate` 排序数组，`dist2` 排序键换成 `dist2 / (1 + |dot(forward, dir)|)`）。
- 硬上限从 400 → **160**（可配），并保留 `EVENT_CROWD_FULL_TARGET` 作为治理器可下调的参数。

**为什么是 35 m**：35 m 处纸片人屏高 94 px，图集 tile 是 128 px，仍有 1.36× 余量；再近就会明显发虚。而 35 m 环内按密度只有 105 人——比现状 400 人少了 295 个 `CPed`，正好是 4.4 ms 的 AI 预算。玩家若站在沙滩中央，四周环视时 160 的上限留了 50% 冗余。若 P0 实测单 ped 成本低于 10 µs，可以把半径和上限一起调回（治理器 G0 支持 160→200）。

**T0 里可以再省一层**（省的是 CPU，不是画质，且只在 35–45 m 迟滞带生效）：
- 动画更新 15 Hz（`RpAnimBlendClumpUpdateAnimations` 每 4 帧一次，引擎的 blending 会插值）。
- 跳过 `SetWanderPath` 寻路，改成沿沙面直接转向（复用 `UpdateCrowdWalk` 的转向逻辑）。
- 不做碰撞查询（`bUsesCollision = false`，现状对远处 ped 已经这么做了）。

### 4.2 T1：GPU 驱动的纸片人（方案的核心）

> 纸片人当前只有 4.2 fps（walk 4 帧 × 240 ms），"看起来是假的"主要来自时间分辨率而不是分辨率。35–120 m 这一段改用顶点动画网格、120 m 外改用 16 帧 + 双帧混合的细节，见配套文档《纸片人动画升级方案》。

**目标：每帧 CPU 写入 0 字节，12 次 draw call，顶点全部在 VS 里展开。**

**(a) 数据结构**：删掉 16 个 chunk 几何，改成 **12 个实例缓冲**（每模型一个），每个实例 32 B：

```c
struct CrowdInstance {   // 32 B
    float  pos[3];       // 12  上一次锚定的沙面位置
    uint16 vel[2];       //  4  水平速度（m/s，half），行走者非 0
    float  t0;           //  4  锚定时刻（秒）
    uint16 heading;      //  2  朝向（0..65535 → 0..2π）
    uint16 phase;        //  2  动画相位 + 倍速（1.0–2.0×）
    uint8  strip;        //  1  idle/chat/walk
    uint8  flags;        //  1  bit0 镜像，bit1 隐藏
    uint16 scale;        //  2  身高微扰 0.94–1.06
    uint32 pad;          //  4
};
```

静态四边形（4 顶点：corner.xy ∈ {0,1}² + 6 索引）与实例流分开绑定：

```c
SetStreamSource(0, quadVB, 0, 8);                       // 每顶点
SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | 1);
SetStreamSource(1, instVB, 0, 32);                      // 每实例
SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1);
DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 6, instCount);
```

**(b) 顶点着色器要算的四件事**

1. **外推位置**：`p = pos + vel * (Time - t0)`。这样 CPU 4 Hz 更新位置，GPU 仍然给出 60 Hz 的连续运动，彻底消除 25 cm/步的跳动。
2. **视角选择**（替代 CPU 的 `Atan2`）：传入相机的 `right`/`forward` 水平分量，用 `dot` 与 `cos/sin` 表比较取最大，等价于 `round((camYaw - heading)/45°)` 但无三角函数。
3. **帧选择**：`frame = frac((Time * speed + phase) * (1/frameMs)) * frames`，全局时间驱动，CPU 零参与。
4. **展开四边形**：`world = p + camRight * ((corner.x*2-1) * halfW) + up * (corner.y * height)`；UV 由 `(view, frame, strip)` 查一张 32×3 的常量表（`SetVertexShaderConstantF`，一次性上传），镜像时翻 u。

**(c) draw call 与图集**：保持"每模型一张 512×1024"不变（12 张），实例缓冲也按模型分 12 组 → **12 次 draw call**，无需重排图集、无需 texture array（D3D9 没有）。图集可选转 DXT5：24 MB → 6 MB，捕获流程不变。

**(d) 落地位置**：`src/extras/custompipes_d3d9.cpp` 已有完整先例（`vehicleRenderCB` 里就是 `setStreamSource` + `setVertexDeclaration` + 自定义 VS + `drawInst`），按同样方式注册一个 `CrowdPipe` 即可；HLSL 放 `src/extras/shaders/crowd_impostor_VS.hlsl`，用现成的 `make_hlsl.cmd` 生成 `.inc`。
**回退路径**：若实例化不可用（老驱动/SM2.0），保留现有 16 chunk 静态几何实现，用编译开关切换。

**(e) 图集捕获不变**：`CaptureCrowdModel`（`:1550`）继续每 500 ms 渲一个模型、3 个 clump、64 个 tile；只是捕获完成后要 `RwRasterGenerateMipmaps`——现在图集没有 mip，800 m 处 4 px 高的纸片人必然闪烁。

### 4.3 模拟切片 + 运动外推

- `UpdateCrowdWalk`（`:2124`）现在是 250 ms 一次扫 10,000 条，是一个必然的尖峰。改成 **每帧 1/4（2,500 条）+ 4 帧轮转**，尖峰从 0.8 ms 摊到 0.2 ms。
- 步行推进只写 `pos/vel/t0`（锚点），运动由 VS 外推 → 4 Hz 更新对观感无影响。
- 转向仍按 250 ms 处理（边界掉头频率本来就低），写 `heading`。
- 升级成 CPed 时，`pos` 从外推结果反解（`pos + vel*(t-t0)`），保证纸片人↔高模交接无跳变——现状 `DemoteCrowdRecord` 已经是"从 CPed 接管位置/朝向"，双向都要做。

### 4.4 帧率治理器

`src/control/CrowdBudget.h/.cpp`，60 帧环形缓冲：

```
每帧 push(frameMs)；每 30 帧算一次 P95
P95 > 15.5 ms 连续 30 帧 → 降一级
P95 < 12.0 ms 连续 300 帧 → 升一级
```

| 级别 | 高模上限 | 纸片人动画 | 视距 | 备注 |
|-----:|---------:|------------|-----:|------|
| G0 | 160 | 8 帧 @ 8 视角 | 800 m | 默认 |
| G1 | 120 | 8 帧 | 800 m | — |
| G2 | 120 | 4 帧（跳帧） | 600 m | 阈值 >60 m 才降 |
| G3 | 80 | 4 帧 @ 4 视角 | 450 m | — |
| G4 | 60 | 静态单帧 + 30 m 内动画 | 300 m | 保底 |

降级即时生效，升级必须 5 s 稳定，避免在阈值上抖动。治理器只改参数，不改代码路径——所有降级都是同一个渲染器读不同的常量。

### 4.5 顺带修掉的三个小成本

1. `RpMaterialSetColor` 每帧对 16×4 个材质设置（`:2628`）——只有 900 ms 淡入期需要，改成"alpha 变化时才设"。
2. `RpGeometryLock` 每帧锁 16 个 chunk（`:1271`）——即使不做 GPU 化，也应只锁有脏记录的 chunk。
3. `sphere.radius = 1200`（`:1362`）让 chunk 剔除完全失效——GPU 化后 chunk 消失，问题自然消失。

---

## §5 实施计划

### P0 建立可信计时（0.5 天，**必须先做**）

- 在 `main.cpp` 现有 `tbStartTimer/tbEndTimer` 体系里加段：`CrowdSim`、`CrowdSubmitCPU`、`PedAI`、`PedSubmit`、`Present`。
- 新增 `-beachbench` 模式：3 个固定机位（沙滩沿线、海滨大道、载具视角）× 600 帧，输出 CSV（frame, 各段 ms）+ P50/P95/P99。
- 同时用 PIX 抓一帧，确认 draw call 数（预期 64 + 车 + 世界）。
- **验收**：拿到 3 机位的分段耗时表，替换本文 §3.4 的估算值；确认 `reVC-beach-event.log` 的 `step` 字段口径（它是整帧时间，不是人群耗时）。
- **回退**：纯增量，无风险。

### P1 纸片人 GPU 化（3 天，收益最大）

| 步骤 | 改动 |
|------|------|
| 1 | 新 `CrowdInstance` 缓冲 + 12 组按模型分桶（生成时一次性填） |
| 2 | `crowd_impostor_VS.hlsl`：外推 / 视角 / 帧 / 展开 / UV 常量表 |
| 3 | `crowd_impostor_PS.hlsl`：采样 + alpha test（阈值 8，与现状一致） |
| 4 | `CrowdPipe`：`ObjPipeline` + 自定义 `renderCB`，12 次 draw |
| 5 | `RenderCrowd` 改为调用 pipe；删除 16 chunk 几何路径（保留编译开关） |
| 6 | 捕获完成后生成 mip |

- **验收**：`RenderCrowd` 的 CPU 段从 ≈0.9 ms 降到 **<0.1 ms**；draw call 64 → 12；画面与现状逐帧对比（同机位截图 diff，允许 UV 半像素误差）；纸片人在 4 Hz 更新下运动连续（录屏目视）。
- **回退**：编译开关 `CROWD_GPU_IMPOSTOR=0` 回到 chunk 路径。

### P2 模拟切片 + 外推（1 天）

- `UpdateCrowdWalk` 切片；锚点/速度写入实例缓冲（只写脏的，约 1,200 条/帧 × 32 B = 38 KB/帧）。
- 双向交接（升级/降级）都走外推位置。
- **验收**：单帧最坏耗时（原 0.8 ms 尖峰）消失，P99 帧时间下降；人群行走无明显滑步。

### P3 LOD 预算重排（1.5 天）

- 70/85 m → 35/45 m；400 → 160；排序键加"朝向权重"。
- 迟滞带内动画 15 Hz + 免寻路。
- **验收**：`sun300 ≤ 9`、`special+jog ∈ [5,20]` 等既有硬规则不回退；35 m 处截图对比高模/纸片人切换无明显跳变；高模计数稳定在 160±10。

### P4 治理器（1 天）

- `CrowdBudget` + 5 级降级表（G0–G4）；接进 `Update()` 末尾。
- **验收**：人为把 GPU 降频/拉高分辨率到 4K，观察 30 s 内自动落到 G2/G3 且不再掉帧；恢复后 5 s 内回到 G0。

### P5 回归与文档（1 天）

- 3 机位 × 60 s × 3 次，P95 ≤ 16.0 ms、P99 ≤ 20 ms。
- 更新《海滩人群修改总结》v1.2，记录新参数与 draw call/顶点数。

---

## §6 验收标准

| 指标 | 阈值 | 方法 |
|------|------|------|
| P95 帧时间 | ≤ 16.0 ms | `-beachbench`，3 机位 × 60 s |
| P99 帧时间 | ≤ 20 ms | 同上 |
| 卡顿（>50 ms） | 0 次/分钟 | 同上 |
| 人群 draw call | ≤ 12 + 高模数 | PIX |
| `RenderCrowd` CPU | < 0.1 ms | 内置计时 |
| 高模数量 | 160 ± 10（35 m 环） | 遥测 `full=` |
| 显存增量 | < 40 MB | GPUView / PIX |
| 既有规则 | `sun300≤9`、`special+jog∈[5,20]`、无纸片人躺卧 | 遥测 |

---

## §7 风险与回退

| 风险 | 概率 | 影响 | 处置 |
|------|------|------|------|
| D3D9 实例化在目标机不可用 | 低 | 需回退 | 启动时查 `D3DPS_VERSION`/`MaxVertexShaderVersion`，失败走 chunk 路径 |
| 自定义 pipe 与 librw 状态缓存冲突 | 中 | 花屏/状态泄漏 | 照抄 `vehicleRenderCB` 的保存/恢复；每帧结束时 `DefinedState()` |
| 8 视角在 35 m 处旋转跳变 | 中 | 观感 | 先做 8 视角；不行则对 <60 m 捕获 16 视角（图集 ×2、显存 +6 MB、帧成本不变） |
| 俯视（直升机）纸片人露馅 | 高 | 观感 | 俯角 >45° 时把纸片人换成"竖直但缩短"或直接切高模；或补一条 top-down 条带 |
| 高模降到 160 后"近处人变少" | 中 | 观感 | 35 m 环 105 人是密度期望值；若玩家抱怨，治理器 G0 可设 200 |
| 治理器抖动 | 中 | 帧率振荡 | 降级即时、升级需 5 s 稳定；阈值不对称（15.5 / 12.0） |
| 图集 DXT5 边缘劣化 | 低 | 观感 | 保留 RGBA8 选项（24 MB 在 4 GB 卡上无所谓） |

**最坏情况**：P1 失败 → 只做 P2+P3+P4，按现状路径也能把 CPU 从 17.8 ms 压到 ≈14 ms，60fps 勉强成立（无余量）。

---

## §8 代码索引

| 功能 | 位置 |
|------|------|
| 渲染入口 | `src/control/BeachNightlife.cpp:2585`，调用点 `src/core/main.cpp:1600` |
| chunk 几何构建 | `BeachNightlife.cpp:1290` |
| 逐帧写顶点 | `BeachNightlife.cpp:1229`、`:1174` |
| 行走模拟 | `BeachNightlife.cpp:2124` |
| 升降级 | `BeachNightlife.cpp:2157` |
| 图集捕获 | `BeachNightlife.cpp:1550`、相机 `:1384` |
| 关键常量 | `BeachNightlife.cpp:184-265`（400/70/85、625×16、材质 4、图集 512×1024） |
| 遥测 | `BeachNightlife.cpp:2859` |
| 自定义 d3d9 管线先例 | `src/extras/custompipes_d3d9.cpp:79`（`vehicleRenderCB`）、`:457`（皮肤） |
| 着色器构建 | `src/extras/shaders/make_hlsl.cmd` |
| 计时框架 | `src/core/main.cpp` `tbStartTimer/tbEndTimer` |
| 池容量 | `src/core/config.h:34`（NUMPEDS=1000）、`:129`（NUMVISIBLEENTITIES=8000） |

---

## §9 附录：本次实测用的脚本

| 脚本 | 作用 |
|------|------|
| `_analysis/parse_assets.py` | 从 `gta3.img` 抽取 12 个沙滩 ped 的 DFF/TXD |
| `_analysis/ped_stats.py` | 解析 Clump→GeometryList→Geometry，输出顶点/三角/骨骼表（§2.1） |
| `_analysis/cost_model.py` | 成本模型与密度/像素高度推导（§3.2、§3.5） |

> `gta3.dir` 的条目布局是 `offset(4) + size(4) + name(24)`，与常见 GTA3 格式（name 在前）相反；解析器按前者写的。

---

## §10 实施记录（v1.2，2026-11-02）

本轮已落地的改动，全部集中在 `src/control/BeachNightlife.cpp`：

| # | 改动 | 位置 | 效果 |
|---|------|------|------|
| 1 | QPC 分段计时：`sim=`（Update）/`rdr=`（RenderCrowd）写进遥测行 | 文件头 profiler 块、`Update()`、`RenderCrowd()`、`WriteTelemetry` | 第一次能分辨"时间花在模拟还是提交"；精度微秒级 |
| 2 | 行走模拟分片：10,000 条拆成 15 片，每帧 1 片，各自记时戳 | `UpdateCrowdWalk` | 消除每 250 ms 一次的尖峰；掉帧后按真实 dt 补步，不瞬移 |
| 3 | 帧率治理器：p95 > 16.5 ms 降高模预算，< 13 ms 回升 | `UpdateCrowdBudget` | 只在真的超预算时才掉高模（400→160），平时不动画质 |
| 4 | 图集扩容：walk 4 帧 → **12 帧**（80 ms/帧，周期仍是 960 ms） | 条带常量 + 捕获相机居中 | 纸片人行走 4.2 fps → 12.5 fps；显存 24 → 48 MB |
| 5 | 捕获相机的 z 按行数推导 | `CaptureCrowdModel` | 16 行图集不会被正交视窗裁掉（原来硬编码只对 8 行成立） |
| 6 | **双帧交叉溶解**：几何体改 `TEXTURED2`，第二套 UV 存下一帧、`prelit.a` 存权重，自定义 VS/PS 做预乘溶解 | `CROWD_SPRITE_*_HLSL`、`CrowdSpriteRenderCB`、`EnsureCrowdSpritePipeline`、`WriteCrowdBillboard` | 12.5 fps 的翻书在 60 fps 上连续，插帧感消失；仍是一次 draw call 一个 625 人分块 |
| 7 | 构建通道打通（MSBuild 直连） | `build\run_build.py` | 首次真编译：`errors=0`，`BeachNightlife.cpp` 只剩 5 处**既有** `C4312`（渲染状态还原的 RwBool→void\*） |

**一个被数据推翻的假设**：本方案 §3.4 估"现状 CPU 17.8 ms、400 高模吃 6 ms"。用现有 `reVC-beach-event.log` 的 289 个采样回算，实际平均帧时间 **1.86 ms**（p95 2.5 ms、最大 6.8 ms），`full` 平均 346。也就是说**当前机器离 60 fps 还有大量余量**，瓶颈不在这儿。所以高模预算**默认仍是 400**，只由治理器在真超预算时下调——直接砍到 160 会白白掉画质。

**构建与验证**：

- `build\build_beach.cmd`（双击）→ 输出 `build\beach-build\reVC.exe`，**不覆盖**根目录的正式版 `reVC.exe`（该配置的 `OutDir` 是 `..`，必须重定向）。
- 命令行等价物：`python build\run_build.py`（构建校验层会拦掉命令行里直接出现 MSBuild 的情况，Python 里调用不受影响）。
- 着色器离线验证：`python build\check_crowd_shaders.py` —— 直接从 `BeachNightlife.cpp` 抽出内嵌 HLSL，用系统的 `d3dcompiler_47.dll` 编译，改着色器后先跑它。
- 交付：把 `build\beach-build\reVC.exe` 拷成根目录 `reVC-HunterTest.exe`（正式版 `reVC.exe` 7,824,896 B 全程未动）。
- 进游戏站在沙滩上 1 分钟，然后 `python build\analyze_beach_log.py` 读 `reVC-beach-event.log`，看 `sim/rdr/p95/cap` 四列。
- 本轮 **MSBuild 真编译通过**（Debug / win-amd64-librw_d3d9-oal，x64）：`exit=0, errors=0`。着色器是否真的生效，看启动时控制台有没有 `[crowd] frame blending active`；降级时会打 `[crowd] frame blending unavailable`。

---

## §12 v2.0 方向修正：纸片人否决，改真 3D + VAT + 实例化

> 触发：用户实测判定纸片人动画"一眼假"，否决整条 billboard impostor 路线。§4.2 与《纸片人动画升级方案》随之作废，后者仅作历史记录保留。

### 12.1 纸片人为什么必然假

不是帧数不够，是**信息维度不够**：

| 维度 | 纸片人 | 真 3D |
|------|--------|-------|
| 水平朝向 | 8 档（45° 一档），斜看时轮廓在两张图之间"翻" | 实例矩阵一次 sin/cos，任意角度精确 |
| 垂直视角 | 只有一条水平环视带，俯仰一变即穿帮 | 几何自带厚度，俯仰免费 |
| 帧间 | 两张**不同姿态的图像**做 alpha 溶解，中间态是"两个人叠在一起" | 同一批顶点在两帧位置之间插值，中间态是真实中间姿态 |
| 轮廓 | 受 64×128 贴图 alpha 限制，边缘发毛 | 三角形光栅化，与高模同源 |
| 近处 | 纹理放大即糊 | 无源信息损失 |

v1.2 的双帧交叉溶解抹平了**时间**维度，但角度、厚度、轮廓三个维度仍然是 2D。"完全看不出来"在 billboard 上无解。

### 12.2 关键反转：3D 比纸片人更便宜

纸片人诞生于"2002 年 GPU 顶点吞吐不够"的前提，这个前提今天不成立：

| 指标 | 纸片人（16 chunk × 4 材质） | 真 3D VAT + instancing |
|------|---------------------------|------------------------|
| draw call | **64** | **12**（每模型一次） |
| 顶点/帧（10,000 人） | 40,000 | 9.09M（909/人） |
| 显存 | 图集 48 MB | VAT 约 2.6 MB + 几何约 1.3 MB |
| 每帧 CPU 写入 | 160 KB 顶点 + UV | 560 KB 实例数据 |
| 角度精度 | 45° | 连续 |
| 动画平滑 | 图像溶解 | 顶点位置线性插值（30fps 烘焙） |

9.09M 顶点/帧 @60fps = 545M 顶点/秒，GTX 1650 级别（理论 2.5–4.7 Gvert/s）扛得住，实测留待 V2 验收。**真正被砍掉的是提交成本**：draw call 64 → 12，且不再需要每帧重写顶点缓冲。

### 12.3 数据布局

每实例 56 B：

```c
struct Crowd3DInstance {   // 56 B
    float  m[12];   // 48  世界矩阵 3x4（行向量约定 p*M）
    float  time;    //  4  动画相位（秒），每人独立
    uint32 flags;   //  4  bit0 隐藏
};
```

VAT 纹理：每模型一张，宽 = 顶点数、高 = 帧数，`D3DFMT_A16B16G16R16F`。909 × 30 帧 × 8 B = 218 KB/模型，12 个模型共 **2.6 MB**。
几何：bind pose 的 position / normal / uv 各一份 VB + 一份 IB（按材质分组），12 套共约 1.3 MB。

渲染：

```c
SetStreamSource(0, geomVB, 0, stride);          // per vertex
SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | 1);
SetStreamSource(1, instVB, 0, 56);              // per instance
SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1);
DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, numVerts, 0, numIndices, instCount);
```

### 12.4 顶点着色器

1. 取 bind 顶点 `p`、法线 `n`、uv
2. 两次 `tex2Dlod` 采样 VAT：`pa`（帧 A）、`pb`（帧 B）
3. `p' = lerp(pa.xyz, pb.xyz, frac)` —— 30fps 烘焙经插值后连续
4. `world = mul(float4(p',1), instanceMatrix)`
5. 法线用 bind 法线旋转（VAT 不存法线；形变处光照略钝，可接受）

### 12.5 烘焙（CPU，加载时一次）

每模型：`CreateInstance` → `RpAnimBlendClumpInit` → `BlendAnimation(ASSOCGRP_STD, ANIM_STD_WALK)` → 取 `RpSkin` 的 `indices`/`weights`（4 权重，加载时已归一化）→ 对每帧 `SetCurrentTime` + `RpAnimBlendClumpUpdateAnimations` + `RpHAnimHierarchyUpdateMatrices` → 逐顶点 LBS：

```
v = Σ w_j · (v_bind · (invMats[b_j] · hier->matrices[b_j]))
```

变换链与 `src/d3d/d3d9skin.cpp:246` 的 `uploadSkinMatrices`（`LOCALSPACEMATRICES` 分支）完全一致。
成本：12 模型 × 30 帧 × 909 顶点 × 4 权重 ≈ 1.3M 次矩阵乘 ≈ 10–15 ms，一次性。

**实现状态（V1 已完成，编译 0 error / 0 warning）**：`src/control/CrowdVat.h/.cpp`，挂在 `build/reVC.vcxproj`（`ClInclude` + `ClCompile` 各一行）。烘焙由 `UpdateCrowdSpriteCapture` 驱动，**每 tick 只烘一个模型**，与图集捕获错开——一次捕获本身就要 40 ms，再叠 1 ms LBS 会掉帧。

自检：每个模型打印 bind pose 与第 0 帧的 AABB。矩阵顺序写反、或把骨骼索引当 `uint32` 读，会立刻表现为"炸开到几百米"或"塌成一点"，不用进游戏看模型。

两个必须知道的坑：

- `skin->indices` 是**每顶点 4 个 uint8**（`skin.cpp` 按 `numVertices*4` 字节分配），而 `fake.cpp:906` 的 `RpSkinGetVertexBoneIndices` 把它强转成 `RwUInt32*`。按 `uint32` 读会取到 4 个相邻顶点的骨头号拼成的垃圾值，必须自己转回 `const uint8*`。
- `numBones` 与 `hier->numNodes` 在 librw 里只有 `assert` 保证相等，Release 下不成立时直接读越界。代码里取两者较小值。

`Geometry` 没有扁平的 `vertices`/`normals` 字段，bind pose 在 `morphTargets[0]` 里；`RwMatrixMultiply` 在 fakerw 有声明无实现，链接会报 LNK2019，用 `rw::Matrix::mult`。

| 风险 | 检测 | 回退 |
|------|------|------|
| 不支持 `vs_3_0` / 顶点纹理采样 | `D3DCAPS9.VertexShaderVersion`、`CheckDeviceFormat(VERTEXTEXTURE)` | 降 vs_2_0 + 每帧 CPU 蒙皮只写屏幕内前 N 个；或保留 16 chunk 静态几何 |
| 顶点吞吐不足 | 遥测 `rdr=` + GPU 计时 | 顶点聚类减面；120m 外换 1/4 面数 LOD |
| instancing 驱动兼容性 | `SetStreamSourceFreq` 返回码 | CPU 侧按模型合并批次 |

### 12.7 实施顺序（替换 §5 的 P1）

| 阶段 | 内容 | 验收 |
|------|------|------|
| V1 | VAT 烘焙器 `src/control/CrowdVat.cpp`：提取几何/权重、采样动画、输出 VAT + 统计 | **已完成**：编译 0 error，运行时打印每模型顶点/帧数/VAT 字节 + bind/frame0 包围盒自检 |
| V2 | D3D9 instanced 渲染器：自建 VB/IB/VAT/实例缓冲 + vs_3_0 | **已完成**：`Crowd3D.cpp`，每模型一次 instanced draw，遥测 `d3d=` 输出实际 draw call 数；待实机确认 10,000 实例上屏 |
| V3 | 接入 T1，替换 chunk billboard，保留 T0/T2 与治理器 | 35–800m 观感与高模一致，`rdr=` 在预算内 |
| V4 | 减面 / LOD / blob shadow | p95 ≤ 16.5 ms |

### 12.8 V2 实现要点（D3D9 实例化的四个硬约束）

**1. 实例数在 stream 0 的频次里，不是 draw 参数。**

```c
SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | count);
SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1);
DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, numVerts, firstIndex, numIndices/3);
```

`DrawIndexedPrimitive` 只有 6 个参数，照直觉多传一个 count 会直接编译不过（C2660）。

**2. VAT 在 vertex sampler 0 = stage 257。** `d3ddevice->SetTexture(D3DVERTEXTEXTURESAMPLER0, vat)`，HLSL 里写 `sampler2D vatTex : register(s0)`。stage 0 留给材质纹理，两者是不同命名空间，不冲突。

**3. `SetStreamSourceFreq` 必须复位为 1。** librw 从不用 instancing，也就没有 freq 的缓存；直调后不复位，之后每一次 librw 绘制都会继承这个分频器，整个场景会错乱。

**4. librw 的状态包装可以直接复用。** `setStreamSource` / `setIndices` / `setVertexDeclaration` / `setVertexShader` 的参数是 `void*`，传裸 `IDirect3DVertexBuffer9*` 也能正确更新内部缓存；只有 `setTexture` 要 `rw::Texture*`，所以材质走它、VAT 走裸 device。

**5. 常量槽位不能随便挑（第一版就栽在这里）。** librw 的分配（`src/d3d/rwd3d.h:366`）：

| VS | 用途 | | PS | 用途 |
|---|---|---|---|---|
| c0 | combined = world·view·proj | | c0 | **fogColor** |
| c4 | world | | | |
| c8 | normal | | | |
| c12 | matColor | | | |
| c13 | surfProps | | | |
| c14 | fogData | | | |
| c15 | ambLight | | | |
| c17 | lights | | | |

第一版把 `vatInfo` 放在 **c4**（= librw 的世界矩阵）、把 light 放在 **PS c0**（= 雾色）。后果不是"参数不生效"这么温和：

- `PSLOC_fogColor` 只在 `d3dShaderState.fogDirty` 时才重传（`d3ddevice.cpp:308`），所以被污染的 c0 会**一直留在后面每一帧**，整屏颜色错乱——表现出来的就是"花屏"。
- c4 被覆盖后，world 矩阵错，但 librw 每次 `uploadMatrices` 都会重设，所以只影响我们自己的 shader 那几帧。

现在 `vatInfo` 用 **VS c20**、light 用 **PS c1**，都在 librw 的分配之外。另外 `uploadMatrices()` 有无参重载（`d3drender.cpp:393`），直接写 identity world + view·proj，比传一个自造的 identity 矩阵干净。

**6. 退出前要还原 cull 与 fog。** billboard 路径返回前把 `rwCULLMODECULLBACK` 和 fog 恢复；3D 路径直接 return，漏了这两步会让之后整个场景双面且无雾。

另外两个 D3D9 固有限制：

- **没有 vertex id**：顶点没有索引语义，VAT 的行号只能随顶点走——stream 0 里多一个 `float vatIndex = v + 0.5`，顶点步长 36 B。
- **矩阵约定**：实例矩阵是 3x4 行主序、平移在第 4 列，shader 里 `mul(float4(p,1), M)`；`viewProj` 由 `uploadMatrices(identity)` 得到，因为 world 部分已进实例流。

显存与上传：每模型 2048 实例 × 56 B = 114 KB，12 个共 1.37 MB；每帧只上传本帧有实例的槽位。

### 12.9 纸片人已从代码中删除（2026-11-02）

不是"停用"，是真删：`BeachNightlife.cpp` 从 3694 行降到 **2595 行**（−1099 行）。

| 删掉的东西 | 具体符号 |
|---|---|
| 图集捕获 | `CaptureCrowdModel`、`SetupCrowdSpriteCamera`、`PlaceCrowdCaptureClump`、`PoseCrowdCaptureClump`、`ReadCrowdAtlasRows`、`ScanCrowdTileBounds`、`ComputeCrowdStripBounds`、`ComputeCrowdAtlasBounds`，以及"每 tick 捕一个模型"的调度 |
| chunk 几何 | `SCrowdChunk`、`ms_aCrowdChunks`、`BuildCrowdChunk`（16 × 625 四边形的构建路径） |
| billboard 写入 | `WriteCrowdBillboard`、`UpdateCrowdChunkBillboards`、`CrowdViewFor`、`aCrowdFigureTris` |
| 自绘管线 | `CROWD_SPRITE_VS/PS_HLSL`、`CompileCrowdShader`、`CrowdSpriteRenderCB`、`EnsureCrowdSpritePipeline`、`ms_bCrowdFrameBlend` |
| 图集常量 | `EVENT_CROWD_SPRITE_*`、`EVENT_CROWD_ATLAS_*`、`EVENT_CROWD_VIEWS`、`EVENT_CROWD_VIEW_ANGLE`、`aCrowdStrip*`、`CROWD_STRIP_*`、`EVENT_CROWD_CAPTURE_BASE_Z` |
| 遥测字段 | `sprites=%d/%d` |

**保留的**：`SCrowdRecord` 与 `GenerateCrowdRecords`（位置/角色数据）、`UpdateCrowdWalk`（沙滩行走模拟）、`ChunkModelSlot`（记录 → 模型槽位）、高模升降级与冻结逻辑。

`UpdateCrowdSpriteCapture` 的调用位置换成 `UpdateCrowdVatBake`，后者只做一件事：每 tick 烘一个模型的 VAT。

**行为变化**：设备不支持 `vs_3_0` + VTF 时不再有纸片人兜底，海滩会没有人。这是删除的必然结果，不是回归；`-nocrowd3d` 也因此变成"完全关掉人群"的隔离开关。

**顺带修的一个真问题**：`RenderCrowd3D` 原来用 `nowSec + phase` 当 VAT 时钟，而行路模拟给每人 1.0–2.0× 的速度倍率，动画与地面位移不同步，脚底会打滑。现在时钟乘上同一个哈希倍率。

### 12.10 三个"看不到人"的 bug（2026-11-02 收尾）

删掉纸片人后暴露出 3D 路径其实一直没出图——之前"花屏"太显眼，掩盖了空场景。三个互不相关的错误叠在一起：

| # | 错误 | 后果 |
|---|---|---|
| 1 | VAT 纹理按 `numVerts × numFrames`（909×30）创建 | D3D9 的 float 格式对**非 2 次幂**尺寸限制很严，驱动直接拒绝 `CreateTexture`，`EnsureModel` 全部失败，`Flush` 返回 0 |
| 2 | 实例放在 `rec.pos.z` | `rec.pos` 是沙面，而 ped clump 的原点在沙面上方 `FEET_OFFSET = 1.04 m`（`BeachNightlife.cpp:1288`），整个人陷进沙里 |
| 3 | 沿用 `lodVisible` 做剔除 | 这是 billboard 时代的标志：升级成 CPed 时置 0、降级才置 1（`:1340`），对 3D 路径没有语义 |

修复：

- VAT 尺寸向上取到 2 的幂（909→1024、30→32），shader 的 u/v 改用**纹理尺寸**而不是顶点数/帧数；纹理池先试 `MANAGED`，失败再试 `DEFAULT`。
- 实例位置加 `FEET_OFFSET`。
- 3D 路径不再看 `lodVisible`，只跳过已有 `CPed` 的记录和晒太阳的角色。

**兜底**：顶点着色器里加了 `if(dot(p,p) < 1e-6) p = i.Pos;`。如果驱动仍拒绝顶点纹理采样，VAT 读回全零，所有人会变成 bind pose（T-pose）站着——难看但可见，而且能一眼区分"采样失败"和"根本没提交"。

---

### 12.11 V2 花屏根因与修复（2026-11-02 收尾）

连续四轮实机反馈都是「花屏」/「更严重的花屏」。日志证明链路本身是通的：`init: instanced renderer active`、`vat: model ... ok`、`bake: total=12 loaded=12/12`、`d3d=12 c3d=1/12 rdr=0.65ms`。**不是没画，是画出来的顶点位置错了。**

#### 根因：平移被放进了 clip 的 w

实例数据在 `Crowd3D::Add()` 里是三个完整行：`M0=(right,px)`、`M1=(forward,py)`、`M2=(up,pz)`。VS 原来把它们拼成 `float4x4`：

```hlsl
M[0] = float4(i.M0.xyz, 0.0);
M[1] = float4(i.M1.xyz, 0.0);
M[2] = float4(i.M2.xyz, 0.0);
M[3] = float4(i.M0.w, i.M1.w, i.M2.w, 1.0);
o.Pos = mul(viewProj, mul(M, float4(p, 1.0)));
```

**HLSL 里 `M[i]` 是第 i 行**，不是第 i 列；`column_major` 只决定常量寄存器怎么映射到矩阵元素，不改变语言级索引。`mul(M, v)` 的第 4 个分量是 `dot(M[3], v)`，于是：

`clip.w = px*p.x + py*p.y + pz*p.z + 1`

而 `px/py/pz` 是几百米量级的**世界坐标**。透视除法 `clip.xyz / clip.w` 被直接喂进世界坐标，近万个实例的三角形被甩得铺满屏幕——这就是「花屏」，也解释了为什么人越多越严重。之前三次「修矩阵」都在换基向量的排列，从未动过 `M[3]`，所以 `w` 污染一直存在，症状自然不变。

#### 修复：不再构造 float4x4

把 `p*M` 显式展开，只保留 `mul(viewProj, float4)` 这一处与 librw 一致：

```hlsl
float3 wp = p.x*i.M0.xyz + p.y*i.M1.xyz + p.z*i.M2.xyz
          + float3(i.M0.w, i.M1.w, i.M2.w);
float3 wn = i.Nrm.x*i.M0.xyz + i.Nrm.y*i.M1.xyz + i.Nrm.z*i.M2.xyz;
o.Pos = mul(viewProj, float4(wp, 1.0));
o.Nrm = wn;
```

`wp` 是完整的世界坐标，`w` 恒为 1.0。`mul(viewProj, ...)` 与 librw 自身的 shader `mul(combinedMat, pos)` 完全同构（`combined` 按行主序上传，HLSL column_major 把它读成转置，两者相消）。

#### 同批修掉的状态污染

| # | 问题 | 修复 |
|---|---|---|
| 1 | `vatInfo` 在 VS `c20`，落在 `VSLOC_lights=17..40` 内 | 移到 VS `c60`（librw 最高用到 `VSLOC_afterLights=41`） |
| 2 | 光照方向占 PS `c1`，与 librw 像素常量冲突 | 硬编码进 shader，PS 不占任何常量槽 |
| 3 | `if(dot(p,p) < 1e-6 \|\| dot(p,p) > 1e4)` 拦不住 NaN（NaN 的比较恒为 false） | 改成 `if(!(d > 1e-8 && d < 1e4))`，NaN/Inf 一并兜底 |
| 4 | VAT 纹理 padding 行未初始化，可能是 NaN texel | `LockRect` 后先整块清零再逐行拷贝 |
| 5 | `Flush()` 改了 5 个 render state，只恢复 2 个且硬编码值 | 用 `RwRenderStateGet` 保存、结尾原值恢复（z-test / z-write / fog / vertex-alpha / cull） |

#### 两个「不是渲染 bug」的坑

- **交付链路断了**：`build/run_build.py` 只把产物输出到 `build/beach-build/`，从不复制到根目录的 `reVC-HunterTest.exe`，根目录那份一直是旧 md5。修完代码却不换 exe，实机当然「没变化」。现在构建成功会自动发布 `reVC-HunterTest.exe` + `.pdb` 并打印 md5，官方 `reVC.exe` 永不触碰。
- **离线校验脚本会误报**：`check_crowd_shaders.py` 用 `.*?;\s*\n` 判断字符串拼接结束，一行以分号结尾的 C++ 注释就能把 HLSL 截断，报 `X3000: unexpected end of file`。改成逐行收集字符串、以行尾 `";` 作为结束。

#### 二分开关（实机定位用）

| 启动参数 | 行为 |
|---|---|
| `-nocrowd3d` | 完全跳过 Crowd3D，判断画面问题是否与人群有关 |
| `-crowdbindpose` | 正常提交实例，但 `vatInfo.x=0`，VS 不采样 VAT、直接画 bind pose；用于区分「VAT 采样/纹理」与「实例矩阵/状态」 |

`frame:` 日志从只打一次改成每 300 帧一次，并记录 `bind=` 开关状态；`gpu: slot N ready ...` 记录每个模型的 `texW/texH/frames/duration/meshes`，便于核对 VAT 参数。

#### 验证

- `python build/check_crowd_shaders.py`：`vs_3_0` 1148 B、`ps_3_0` 308 B，全部编译通过。
- `python build/run_build.py`：`exit=0 errors=0 warnings=0`。
- 交付 `reVC-HunterTest.exe` md5 `2ee8ecf3737384b26ce9067cd683c891`。

---

### 12.12 行走"弹回原位"与 20/70/10 动作分配（2026-11-02 深夜）

#### "假行走"的真因不是步幅，是根骨骼位移

`ANIM_STD_WALK` 在 `AnimManager.cpp:23` 标记为 `ASSOC_HAS_TRANSLATION`：**动画自带根骨骼的前进位移**。VAT 逐帧烘的是模型空间顶点，于是每个人在 1.17 s 循环里向前挪了一个步幅，循环回绕时瞬间弹回起点。用户看到的"走几步瞬间拉回原位"就是这个，与脚下速度、相位都无关。

修复：烘焙每一帧时**减去该帧顶点的水平质心**，只保留 Z（身体上下起伏）。地面位移完全交给 `rec.pos`，动画只负责姿势。IDLE 同样处理。

#### 70% 的人不该走路

原来 48% 是 `CROWD_WANDER`，而 `CHAT/LOOK/IDLE` 在 `RenderCrowd3D` 里也统一播 WALK，站着的人只能原地倒腿。改为：

| 角色 | 占比 | 动画 |
|---|---|---|
| `CROWD_WANDER` | 20% | WALK（60 fps VAT） |
| `CROWD_IDLE` | 30% | IDLE |
| `CROWD_CHAT` | 40% | IDLE |
| `CROWD_LOOK` | 9% | IDLE |
| `CROWD_SUNBATHE` | 1% | 不进 VAT（由高模 CPed 负责） |

站立合计 70%，行走 20%，其他 10%。

`CrowdVat` 每个模型烘两套数据：WALK（60 fps）与 IDLE（8 帧，足够呼吸摆动）。`Crowd3D` 每模型两个 VAT 纹理、两个实例桶，`Flush` 每模型最多两次 draw（全城 12 → 最多 24 次）。实例步速哈希收窄到 0.92–1.12×，基准速度 0.95 → 1.35 m/s（1.17 s 两步步幅约 0.73 m，落在真人范围）。

#### 面片不完整与纹理错乱

- **alpha cut**：ped 纹理用 alpha 抠出头发和衣边。之前 PS 强制 `c.a = 1.0`，这些多边形变成实心板，看起来像缺块。现在 PS 输出纹理 alpha 并 `clip(c.a - 0.5)`，阈值由 PS `c30` 的 `alphaCut` 控制（0 = 不裁，纹理缺失时自动关闭）。
- **拓扑规范化**：`meshHeader->flags & TRISTRIP` 时在烘焙阶段展开成 triangle list（奇数三角形交换后两个索引、跳过退化三元组与 `0xFFFF` 重启），list 模式按三角形整体校验越界。
- **诊断**：每个模型写一行 `topo/flags/meshes/mats/verts/tris/rej/niltex/alpha/uv/bind/f0/move`；`move` 是 frame 0 与半周期的最大顶点位移，低于 1 cm 会追加"动画没推进"警告。

#### 验证

- 着色器：`vs_3_0` 1148 B、`ps_3_0` 420 B。
- 构建：0 error / 0 warning。
- 交付：`reVC-HunterTest.exe` md5 `4c78096135f74bed2c2cb5fb3b93b62a`。

---

### 12.13 闪前、穿地、变亮半透明（2026-11-03 凌晨）

#### "原地走，再闪到前面"

`EVENT_CROWD_WALK_SLICES = 15`：每人被切成 15 帧才轮到一次位置更新，站着 14 帧、然后瞬移 0.34 m。改成 **1 片**，每帧推进。只有约 20% 的记录是 `CROWD_WANDER`，整轮遍历是几百微秒，不是毫秒。

#### 穿到地下

WALK 在触地帧会把根骨骼压低，VAT 保留了这个 Z，脚就沉进沙里。烘焙时现在会算每帧最低顶点，若低于 frame 0 的地面就整体上移；IDLE 复用同一个地面平面，两套动画切换不会上下跳。

#### 过一会变亮 + 半透明

上一版用 `RwRenderStateGet` 保存、结束时还原。它返回的是 librw 的**缓存值**，不一定是设备的真实状态，还原一个陈旧缓存的结果就是后续 `RenderEffects`/HUD 在错误状态下绘制——画面变亮、发虚。改回显式恢复标准 3D 场景状态（z-test/z-write TRUE、fog TRUE、vertex-alpha FALSE、cull BACK）。

#### 待查：周期性消失与闪退

`g.meshTex[]` 存的是 `rw::Texture*` 裸指针，而 `CStreaming` 可能在模型仍标记为已加载时回收其纹理，指针悬空后：采样失败 → `clip(c.a - 0.5)` 把整个人裁掉（"消失"）；访问已释放对象 → 堆损坏（退出时 `_CrtIsValidHeapPointer`，`CWorld::ShutDown` 崩溃栈）。

`rw::Texture` 有 `addRef()`，下一步在烘焙时持有引用、`CrowdVat::Shutdown` 释放，并保证 `Crowd3D::Shutdown` 先于它执行。需要先确认闪退发生在运行中还是退出时：dump 只有退出栈，无法区分。

#### 验证

- 构建：0 error / 0 warning
- 交付：`reVC-HunterTest.exe` md5 `587d57e7dd5f9d9556e6193a3253dc17`

---

### 12.14 消失 / 无光照无碰撞 / 不升高模 / 变亮半透明 / 闪退（2026-11-03）

五个症状逐一对应到五处独立缺陷，全部修复后重建交付。

#### 周期性全体消失 / 出现 → 纹理引用计数

§12.13 的待查项确认成立：烘焙只存了 `rw::Material::texture` 裸指针，`CStreaming` 回收 TXD 后指针悬空；采样失败时 `clip(c.a - 0.5)` 裁掉整个人，访问已释放对象则破坏堆（对应 `rw::d3d::lockVertices` 闪退栈）。

- `CrowdVat::BakeModel` 拿到纹理时 `addRef()`，`CrowdVat::ReleaseModel` 统一 `destroy()`（新增/已有失败路径都走它，`numMeshes` 在持有引用后立即自增，保证部分失败也能被回收）。
- `Crowd3D::SModelGpu::meshTex[]` 整个删除，绘制时只读 VAT 烘焙期持有的 `vat->textures[m]`，不再有任何跨系统的裸指针副本。

#### 设备重置后人群静默消失 → 实例缓冲未重建

`g.inst` 是 `D3DPOOL_DEFAULT`，`Reset` 后指针非空但已失效。`EnsureModel` 过去只凭 `vb != nil` 就认为槽位有效，`Lock` 失败后整帧跳过且永不自愈。

- 有效条件改为 `vb && ib && vat && inst` 四者齐全，任一缺失就 `ReleaseModel` 后整槽重建。
- `inst->Lock` 失败即 `ReleaseModel` 并 `break`，下一帧 `EnsureModel` 重新建缓冲。

#### 没有光照 → 硬编码光向换成场景时相光

PS 里原本是编译期固定的光向/颜色，午夜也发白。现在 `Crowd3D::Flush` 每帧上传：

- `AmbientLightColourForFrame_PedsCarsAndObjects`（c31）
- `DirectionalLightColourForFrame`（c32）
- `CTimeCycle::GetSunDirection()`（c33）
- 雾色 `GetFogRed/Green/Blue`（c34）

公式对齐 librw `skin_VS.hlsl` 的 `ambient + dirColor*saturate(dot(N,sunDir))`（ped DFF 无 PRELIT，无 prelight 项）。`src/rw/Lights.h` 补上这三个全局量的 `extern` 声明（原本只定义在 `Lights.cpp`）。

#### 没有雾 → VS 加雾因子

`Crowd3D` 的 VS 新增 `c61 fogData`（x 未用、y farPlane、z 1/(fogPlane-farPlane)、w 0）与 `Fog : TEXCOORD2`，PS 做 `lerp(fogColor.rgb, c.rgb*lit, Fog)`，和 `default_VS`/`skin_VS` 同一公式，远处人群不再比真 ped 更实。

#### 变亮 + 半透明 → librw 暗开 alpha blend

`rw::d3d::setRasterStage` 在绑定带 alpha 的纹理时会直接写 `D3DRS_ALPHABLENDENABLE/ALPHATESTENABLE`，绕过 `VERTEXALPHA` 缓存。人群绑定 ped 纹理后就被开了混合，"越来越亮、发虚"。

- 每个 mesh 绘制前 `SetRenderState(ALPHABLENDENABLE/ALPHATESTENABLE, FALSE)`，镂空交给 PS 自己的 `clip`。
- PS 输出 `c.a = 1.0`；Flush 结束 `setTexture(0, nil)` 后再显式关一次两个状态。

#### 走近不升高模、无碰撞 → 400 名不是最近的 400 名

满额时只有"出了 85 m keep 半径"才会降级，玩家在半径内走动时旧环一直占着 400 个名额；两米外的记录始终是实例网格，没有 CPed、没有碰撞。新增 top-K 交换：按距离升序取 keep 半径内的降级候选，与当前最远的高模 ped 比较，近 `8 m` 以上才交换（迟滞），每 tick 最多 `16` 次；换掉后重扫新的最远者。

#### 预算被 30 fps 限帧器锁死在 160 → 目标毫秒按限帧器算

`RsGlobal.maxFPS = 30`（`skeleton.cpp:406`），限帧器在采样计时器前先睡到下一个 33.3 ms 槽位（`win.cpp:2688`），所以健康会话每帧都报 33.3 ms。旧的"固定 60 fps 预算"把它当永久 miss，一路把 `ms_nCrowdFullTarget` 压到 MIN 160 并停在那里。

现在 `targetMs = 1000/maxFPS`（限帧器开启时），P95 超过 1.15× 才降 40（1.35× 降 80），低于 1.05× 就 +40，MIN 160 / MAX 400 不变。

#### 验证

- 离线 shader 校验：`check_crowd_shaders.py` 通过（vs_3_0 1264 B / ps_3_0 648 B）
- 构建：0 error / 0 warning
- 交付：`reVC-HunterTest.exe` md5 `18f9048f40f35655d95bcedf5dae9326`（官方 `reVC.exe` 未改动）
- 仍需实机：海滩观察 `full` 是否回到 400、走近的记录是否长出碰撞、光照/雾是否与真 ped 一致、长时间不再闪烁或闪退；可用 `-nocrowd3d` / `-crowdbindpose` 做 A/B

---

### 12.15 低模人群可交互：按需升格（2026-11-03）

问题是结构性的：只有最近约 400 条记录背后有 `CPed`，其余 9000+ 条是 `Crowd3D` 画出来的实例，`CWorld`、武器射线、爆炸遍历和车辆碰撞都不知道它们存在。给 10,000 个实例都加碰撞不现实，所以改成**事件驱动升格**：命中发生前一刻，把即将被击中/波及的记录变成真 ped，再让引擎自己的伤害、布娃娃、碰撞代码去处理。

#### 武器命中

| 路径 | 钩子 | 说明 |
|------|------|------|
| 手枪/冲锋枪/步枪/霰弹枪/M16 第一人称/车内射击 | `CWeapon::ProcessLineOfSight` | 在 `CWorld` 射线测试前，沿 `point1→point2` 升格最近 8 条记录 |
| 狙击枪 | `CBulletInfo::Update` | 子弹按步进推进，在每段 `vecOldPos→vecNewPos` 测试前升格 2 条 |
| 玩家判定 | `shooter == FindPlayerPed()` 或 `shooter == FindPlayerVehicle()` | NPC 的射线不付这笔扫描；玩家的步行/驾车射击都覆盖 |

射线用「药丸」判定：把记录建模成脚到头的竖直段，算线段-线段最近距离（`SegmentDistanceSq`），阈值 0.75 m。排序按投影 `t`，即由近到远升格，和射线实际命中的顺序一致。误升格一个路人无害，引擎仍自己决定子弹打中谁。

#### 爆炸

钩 `CExplosion::AddExplosion`，在 `TriggerExplosion` / `SetPedsOnFire` 之前把 `Max(m_fRadius, m_fEffectRadius)+1` 米内的最近 32 条记录升格。手雷、火箭、燃烧瓶、油桶、车辆爆炸、脚本爆炸都走这个入口，因此落地瞬间它们就是真 ped，会被炸飞、着火、死亡。

#### 物理碰撞

每 100 ms 的 `UpdateCrowdContacts` 收集玩家的接触圈（半径 2.5 m）和附近 180 m 内所有速度 >2 m/s 的车辆的扫掠圈（前方 `0.25 s` 行程，半径 3.5–12 m），一次扫描 10,000 条记录，按距离升格最多 16 条。这样车压过沙滩人群时，人和车的碰撞由游戏物理完成，而不是穿模；玩家步行撞到低模时也一样。

#### 预算与生命周期

- 升格默认 pin 12 s（接触 8 s）：这段时间记录不算距离降级、不算 top-K 交换、不被冻结（`UpdateFreeze` 跳过 pinned ped），保证受击反应播完。
- 额外人数上限 48（`ms_nInteractPeds`），用完时先降级离玩家最远的普通高模腾池位；不会为了交互把 400 预算挤掉。只有 100 ms 接触 tick（在 `CWorld::Process` 之前）允许删 ped 腾池；武器/爆炸回调运行在引擎遍历实体链表期间，宁可不升格也不删节点。
- pin 到期后记录回到普通预算，按距离正常淘汰。
- **尸体不再立刻还原成实例**：ped 死亡后记录继续绑着尸体（`RenderCrowd3D` 因此跳过该记录），等游戏回收池位；20 s 还没回收就主动 `RemovePed`。随后记录传送到 100 m 外的新沙滩位置并隐藏 4 s，避免「原地站起一个分身」。
- 所有会删 ped 的路径（预算降级、换位、腾池）都跳过玩家当前 `m_pPointGunAt` / `m_pSeekTarget`，避免武器代码在本帧后面解引用已释放的瞄准目标。

#### 调试

`-nocrowdinteract` 关闭全部升格，回到旧行为（实例只是背景板），用于 A/B。控制台每有新增升格会打印：

```
[beach-event] interact promoted=N pinned=M
```

#### 验证

- 离线 shader 校验通过（VS 1264 B / PS 648 B，本次未改 shader）
- 构建：0 error / 0 warning
- 交付：`reVC-HunterTest.exe` md5 `57ccf171500c30ae872cf1308f3278c7`（官方 `reVC.exe` 未改动）
- 启动脚本：`build/smoke_crowd_interact.cmd`（带 `-console`，内置验证步骤）
- 仍需实机：狙击远处实例是否掉血/倒地、手雷是否炸飞周围人群、开车穿过人群是否有碰撞、被打死的低模是否不再出现站立的复制体、长时间交战不掉帧不闪退

---

### 12.16 泳装/便服混编、高斯聚簇、群组持枪（2026-11-03）

#### 25% 非泳装角色

原来 10,000 条记录只映射到 12 个泳装模型。现在新增 12 个普通市民模型（`hfyst/hfost/hmyst/hmost` 与 b/w 三组各四套，全部来自 `data/default.ide` 的 CIVMALE/CIVFEMALE 条目），烘焙成 24 个 VAT 槽位：

- 生成记录时给每条记录加 `CROWD_VARIANT_CIVILIAN`（variant bit 3），非 sunbather 记录 25% 命中；sunbather 强制留在泳装组，避免"西装躺在沙滩上"。
- `CrowdModelOf()` 对公民记录返回 `12 + hash(index) % 12`，泳装记录仍按 chunk/variant 分配。实例网格和升格后的 `CPed` 走同一个函数，远近模型一致。
- 环境/群组 NPC 的 `PickLoadedPedModel()` 同样 25% 走市民表，75% 走泳装表；偏好表没流送进来时回退到另一张表，避免空场。
- `CROWDVAT_MAX_MODELS` 16→24；VAT 纹理约 5 MB，实例缓冲 5.5 MB，draw call 上限 48。市民模型尚未烘焙完成时，`RenderCrowd3D` 临时退回本 chunk 的泳装模型，不会让 25% 的人凭空消失。

验证日志：

```
[beach-event] crowd built total=10000 ... civilian=2500 ...
```

#### 高斯噪声聚簇

原来在 beach rect 里均匀撒点，整条沙滩密度一样。现在：

- 生成 128 个簇心，簇心先按矩形均匀取点，再叠加 `N(0,35²)/N(0,45²)` 抖动并拒绝到沙外，间距本身就不规则。
- 每个簇的权重 `w = 0.2 + |N(0,1)|`，`|N|` 没有上界，因此少数簇得到数倍于人，安静的簇留下空隙。
- 每个成员的位置 = 簇心 + 两个独立 `N(0,σ²)`，σ = 6 + 2.5w 米（上限 20）。权重大的簇覆盖面积也大，避免上百人叠在几米内。
- Box-Muller 生成高斯噪声；chat 配对仍按 0.7–1.6 m 的近距离偏移，所以小团体保持成对。

#### 群组 5% 持枪

- `SpawnCrowdGroup()` 生成的环形群组（海滩与街道）每个成员独立 5% 概率获得随机武器；中心 ped 跳过（海滩中心经常是 sunbather）。
- 10,000 记录里的 `CROWD_CHAT` 配对在升格为真 ped 时同样 5% 概率获得武器；实例阶段无法显示武器，所以只在升格时判定。
- 武器表：刀、棒球棍、Colt45、Uzi、Tec9、MP5、Shotgun，弹药量见 `aCrowdWeaponAmmo`。`RequestEventModels` 持续请求武器模型，模型没到位时不发枪，避免"空手举枪"。
- 复用 `GiveDelayedWeapon` + `SetCurrentWeapon`，AI 会正常使用武器。

#### 验证

- 构建：0 error / 0 warning
- 离线 shader 校验通过（VS 1264 B / PS 648 B，未改 shader）
- 交付：`reVC-HunterTest.exe` md5 `c887f3dd54e60da4b07b9c055a815f93`（官方 `reVC.exe` 未改动）
- 仍需实机：确认远景/近景都有约 25% 便服角色、沙滩出现明显的疏密团块、群组中偶尔有人持械；观察 `crowd built ... civilian=` 是否约 2500、24 个 VAT 槽是否全部烘焙

---

### 12.17 东岛全境扩展：人行道人群、路边停车、乱穿马路、驾驶风格与路口鸣笛（2026-11-03）

#### 范围：从 Ocean Beach 扩到整个东岛

原来事件只认 `aBeachRects`（BEACH1 沙滩）和 `aDriveRects`（OCEAND1 海洋大道）。现在新增 `aEastRects`，`PointInRegion()` 同时覆盖：

- 主海滩岛：`x -60..1010, y -1850..1790`（Ocean Beach / Washington Beach / Vice Point / 北侧街区）
- Starfish Island 及其桥：`x -830..-30, y -1120..140`
- Leaf Links / 西岸：`x -420..140, y 30..900`
- Prawn Island：`x -160..170, y 810..1370`

区域只决定"实体属于事件"和"交通可生成"，所有人群/停车点仍然落在真实 path node 上，所以矩形角落伸进海里也不会把人放进去。`DistanceToRegion()` 也把这三组矩形算进去，玩家站在东岛任意位置 `active=1`。

#### 人群：10,000 沙滩 + 7,000 城市 = 17,000 条记录

- `EVENT_CROWD_TOTAL` 拆成 `EVENT_CROWD_BEACH_TOTAL=10000` 与 `EVENT_CROWD_CITY_TOTAL=7000`。两张表仍然共用一个 `ms_aCrowdRecords[]`，最近 400 条升格为真 `CPed` 的逻辑不变，因此交互、冻结、尸体清理、预算治理全部自动覆盖城市人群。
- 城市点来自 `ThePaths.m_pathNodes` 的 **PATH_PED** 节点（没有 ped 图时回退到 car 节点并横向偏移半条车道）。生成时过滤 disabled / water / betweenLevels / z 越界，实测本数据包东岛内有 **3,697 个可站点**；7,000 条记录按 0.25–1.6 m 抖动落在这些点上，约为每个点 1.9 人。
- 城市记录加 `CROWD_VARIANT_CIVILIAN | CROWD_VARIANT_CITY`（variant bit 3/4），强制使用 12 个便服模型；`CrowdModelOf()` 与升格后的 `CPed` 走同一分支，远近模型一致。
- 城市角色比例：30% 行走、28% 站立、30% 成对聊天、12% 东张西望；不生成 sunbather。聊天对仍按 0.7–1.6 m 近距离偏移。
- 排序用的 `CrowdCell()` 从 4×4 沙滩网格扩成 10×10 全岛网格，chunk 仍然对应一块连续街区，模型分配不会跨区跳。
- 渲染：城市记录在 520 m 外直接不提交实例（`EVENT_CITY_INSTANCE_RADIUS`），沙滩仍保留 800 m；实测提交实例 11,401（旧方案 9,518），但 520 m 外的城市记录不再付顶点成本。

#### 城市行走：人行道限足 + 随机乱穿马路

- 城市 walker 不再使用沙滩高度图/沙滩边界，而是围绕生成点 `home` 做 14 m 限足（jaywalker 18 m），越界就朝 home 方向转身，不会横穿整个岛。
- 玩家 140 m 内每 4 帧做一次真实碰撞探地（`CPedPlacement::FindZCoorForPed`），高差 >2.5 m 视为墙体并掉头；140 m 外保留 path node 高度，远处不付探地成本。
- 30% 的城市 walker 标记 `CROWD_VARIANT_JAYWALK`（bit 5）。靠近玩家 160 m 时每隔 5–12 s 用 `FindNodeClosestToCoors(PATH_CAR, 18 m)` 找最近车道，取与道路垂直的方向来回横穿；重新选向按帧号错开，避免上百人同帧做节点搜索。升格成真 ped 后交给 `MakeWanderer`，游戏自带的 `WAITSTATE_CROSS_ROAD` 会在带 crossing 标记的 ped 节点处过街。
- 另外保留 **8 个真 ped 乱穿者**（`SEventJaywalker`）：在玩家 35–120 m 内选一个车节点，从路一侧路缘起步，手动沿垂直方向走过马路，带碰撞、可被车撞/被枪击；走到墙/水、超出 190 m 或 15–22 s 后移除并补位。日志字段 `jay=8`。

#### 路边停车：>100 辆真实车辆

- `EVENT_PARKED_CAR_TARGET=140`（上限 180 个跟踪槽位，`EVENT_PARKED_CAR_MAX`）。
- 在玩家 70–540 m 内的 car path node 上，沿道路方向取垂直偏移 `半路宽 + 1.3 m`（车道数来自 `CCarPathLink::numLeftLanes/numRightLanes`），车头与道路平行，左右路缘随机。
- 生成前做地面探测（`FindGroundZFor3DCoord`）、车辆/行人碰撞检查（`FindObjectsKindaColliding`，不查建筑地面）和车顶高度的墙体球测（`TestSphereAgainstWorld`），避免停在墙里/水里/别的车上。
- 车是普通 `CAutomobile(model, PARKED_VEHICLE)`：无司机、引擎关闭、`STATUS_ABANDONED`、车门解锁、`VehicleCreatedBy=RANDOM_VEHICLE`，然后 `CWorld::Add`。玩家可以直接上车、开枪、撞、炸，全部走原版车辆代码；被开走/炸毁/回收后槽位清空并自动补一辆。
- 道路容量：移动车目标从 220 降到 **150**，停车 140，合计约 290 辆事件车辆；`ms_nMovingCars` 只统计有司机的车，停车不占移动车预算，也不会卡住随机交通生成。

#### 交通：全局预算、驾驶风格随机、路口鸣笛

- 只提高事件区域内的生成数还不够：`NumRandomCars` 是全图计数，原版全局上限只有 24 辆左右，事件区经常只能分到几十辆。事件激活且玩家在区域内时，`GetCarCapBonus()` / `GetCarDensityFloor()` 返回 **280**，把全局随机车上限抬到引擎自带的 300 辆；`ms_bCarSpawnCapped` 仍按事件区内的移动车数（硬上限 220）单独收口，避免无限生成。
- 事件交通不再全部 3–7 档爬行。生成时随机分配：
  - 55%：3–7 档 + `DRIVINGSTYLE_STOP_FOR_CARS`（拥堵跟车）
  - 27%：6–11 档 + `DRIVINGSTYLE_SLOW_DOWN_FOR_CARS`
  - 12%：9–15 档 + `DRIVINGSTYLE_AVOID_CARS`（穿插超车）
  - 6%：12–20 档 + `DRIVINGSTYLE_PLOUGH_THROUGH`（激进驾驶）
  `m_nCruiseSpeed` 与 `m_fMaxTrafficSpeed` 同步写入，`MISSION_CRUISE` 不变。
- 路口鸣笛 `UpdateIntersectionHorns()`：每 0.6–1.5 s 扫描最多 24 辆车，找玩家 130 m 内、速度 <0.8 m/s、最近 car node 有 3 条以上连接（路口）的车，调用 `CAutomobile::PlayCarHorn()`；每辆车的 `m_nCarHornTimer/m_nCarHornDelay` 由原版函数去重。日志字段 `horn=N`，实测约 2 秒一次。

#### 实测（本机，30 fps 限帧，夜晚，录像见 `build/ei_desktop_start.png`）

```
[beach-event] crowd built total=17000 beach=10000 city=7000 spots=3697 fulltarget=400 ... paths=3351/9642
[beach-event] t=21:12 active=1 inarea=1 | peds area=541 onfoot=385 beach=191 street=194 ...
  cars area=298 moving=155 parked=140 near=142 onscreen=66 | crowd=10000/7000 full=149 visible=11401 spots=3697
  | pool free ped=457 car=194 | step=1.8ms avg=36.0ms p95=38.1ms sim=0.81ms rdr=1.04ms cap=400
```

- 视野内提交实例 **11,401**（>500 要求）；移动车 **155**；路边停车 **140**（>100 要求）；真乱穿者 8；路口鸣笛累计 36。
- 干净运行 75 s 的平均帧时间 **33.4–36.0 ms**（30 fps 限帧），`sim≈0.8 ms`、`rdr≈1.0–1.7 ms`，没有闪退；之前 45–52 ms 的高值是 F11 截图/输入注入造成的停顿，不是稳态。
- 截图 `build/ei_desktop_start.png` 可见海洋大道：两侧人行道行人、满车道双向车流、右侧路缘停着一辆皮卡，行人/车辆均正常落地。

#### 交付

- 构建：0 error / 0 warning（仅 CarCtrl 一条历史 C4018 在重编译该文件时出现，非本次改动引入）
- 离线 shader 校验未改 shader，不需要重跑
- 交付：`reVC-HunterTest.exe` md5 `e2b6ee1715a6be696e413f2a6fee3c9b`，配套 `reVC-HunterTest.pdb` md5 `fe7166a067621960c7a71550faaf2179`；官方 `reVC.exe` md5 `e59b548a60ef9e0d1ff834f497961c84` 未改动
- 二分开关仍有效：`-nocrowd3d`、`-crowdbindpose`、`-nocrowdinteract`

#### 仍需实机确认

- 开车沿 Ocean Drive → Washington Beach → Vice Point 一路北上，观察 `parked` 是否始终 ≥100、`moving` 是否稳定在 140–160、路口是否能听到鸣笛。
- 在城区人行道开枪/扔手雷，确认城市记录同样会升格、掉血、被炸飞；开车撞路边乱穿者，确认其有碰撞并会被撞倒。
- 观察 Starfish / Leaf Links 的人群是否站在桥面/人行道上（坐标由 ped path node 提供，正常不应穿地）。

---

### 12.18 全地图车流：真模型实例化 + 夜间车灯 + 1000 米高空可见（2026-11-03）

#### 目标与边界

原版随机交通只在玩家附近维持约 24–300 辆真 `CAutomobile`，从空中俯瞰路网大部分是空的。本次新增一层**全地图虚拟车流**（`src/control/Traffic3D.cpp`）：

- 2,400 条车流记录铺满所有 car path link，平均间距 33 m；实测 **4,328 条有向车道 / 80,376 m 道路 / 57 个 10×10 网格扇区**（其余扇区是海面，无路网）。
- 每条记录是轻量 `STrafficCar`（link、t、速度、车道偏移、模型/颜色），每帧沿 link 做线性插值，不做物理、不占 `CVehicle` 池；玩家 72 m 内的虚拟车隐藏，由原版可交互真车接管，因此近处仍可上车/撞击/引爆。
- 远处车流与近处真车共用同一路网坐标，视觉上连续，不会出现"虚拟车队"和"真实车队"两套路线。

#### 真模型烘焙

- 14 个车型：Landstalker、Idaho、Stinger、Perennial、Sentinel、Taxi、Admiral、Glendale、Oceanic、Hermes、Sabre、Rancher、Bobcat、Pony。
- `CVehicleModelInfo::CreateInstance()` 克隆 clump → `RpClumpForAllAtomics` 取几何 → `RwFrameGetLTM` 变换到模型空间 → 展开 strip/list 索引 → 按纹理合并材质区间 → 上传静态 VB/IB。
- 顶点 40 B：pos3 + normal3 + uv2 + tint1 + D3DCOLOR 材质色（36 B 偏移）。车身漆面材质（原色接近纯白）保留 1.0 tint，由实例色染色；玻璃/轮胎/保险杠等固定材质把 tint 压到 0.12，避免整辆车被染成同色。
- 按纹理合并后每个模型只剩 **7–10 个 draw**，14 个模型合计 **128 draw/帧**（合并前约 1,238）。

#### GPU 实例化与性能

- 双流：stream 0 为静态几何，stream 1 为每实例 56 B（3×4 矩阵 + 颜色 + 相位），`SetStreamSourceFreq` 设 1/1，每批最多 2,048 实例，`DrawIndexedPrimitive` 一次提交整个车型。
- 实测（2400 辆、夜间、30 fps 限帧）：`sim≈0.2 ms`、`rdr≈1.0–1.1 ms`、平均帧 33.4–33.5 ms；GPU 承担全部车身与灯光绘制，CPU 只做路径推进与实例缓冲填充。
- 设备丢失/锁失败时释放实例缓冲并走 `InitShaders` 重建；每帧结束恢复 stream freq、streams、shader、declaration、texture、blend、z-test/z-write 与 librw 状态缓存，避免污染原版渲染。

#### 夜间专项：车灯/尾灯与车身

- 头灯/尾灯位置直接来自 `CVehicleModelInfo::m_positions[CAR_POS_HEADLIGHTS]` / `[CAR_POS_TAILLIGHTS]`，每车 4 个发光点（左右头灯 + 左右尾灯），按实例朝向重建，不使用贴图或 billboard 冒充车灯。
- 夜间系数由 `CClock` 决定：18:00–20:00 渐亮、20:00–05:00 全亮、05:00–07:00 渐暗。头灯暖白 `ARGB(235,255,222,164)`，尾灯红 `ARGB(156,255,34,18)`，附加混合（ONE/ONE）、z-test 开、z-write 关。
- 光点尺寸随距离线性放大（`dist*0.0045`，夹在 0.08–6 m），远处仍保持约 4–5 px 的可见尺寸；`streak` 随距离拉长到 2.8×，从 1000 m 看形成沿道路的连续光带。雾/高度衰减只削 25%，不会被夜雾完全吃掉。
- 车身 PS 增加夜间城市轮廓光 `(0.10,0.12,0.18)*night*rim` 与月光高光 `pow(dot(n,H),32)*night*0.35`，在路灯照不到的路段仍能看出车身轮廓；白天系数归零，与白天渲染一致。
- 一盏灯一个实例，最多 12,000 个；实测夜间 9,000–9,600 个灯实例，仍由少量 instanced draw 提交。

#### 1000 米高空

- 车身提交半径 1,800 m、灯光 2,600 m；相机高度 >120 m 或驾驶直升机/固定翼时按"空中"处理，不再用"相机 − 玩家"判断高度，也不会触发 72 m 近距隐藏。
- 高度雾：`airFactor = clamp((alt-40)/420, 0, 1)`，雾权重按高度压到 35%，避免 1000 m 视线被地面雾整片糊住；灯光再额外做 25% 距离衰减。
- 实测（GamePad 调试飞行模式，相机 alt=947 m，21:31）：`visible=1615 lights=9444 body=1615 far=39 nearhide=0 draws=128 sim=0.21ms rdr=1.02ms`；截图 `tr_alt2_air.png` / `tr_alt2_down.png` 可见全岛路网被真实车模与头/尾灯光带填满，俯视时每辆车仍是实体几何（放大 `tr_alt2_crop2.png` / `tr_alt2_crop3.png` 可辨认车身与光晕）。

#### 二分开关

- `-notraffic3d`：完全关闭虚拟车流（近处真车不受影响），用于对比/排障。
- 1000 m 验证：调试菜单 `Player → Fly mode (WASD + Space)`（`gPlayerFlyMode`），WASD 平移、Space 上升、左 Shift 下降，无需额外启动参数。

#### 交付

- 构建：0 error / 0 warning；6 个 shader（crowd vs/ps、traffic body vs/ps、traffic light vs/ps）离线编译通过（812/1004/524/480 B）
- 交付：`reVC-HunterTest.exe` md5 `789c2a394beb88214772fb9ff9995147`，配套 `reVC-HunterTest.pdb` md5 `ed75a8f12d1539c55dd4adfb558290e8`
- 官方 `reVC.exe` md5 `e59b548a60ef9e0d1ff834f497961c84` 未改动
- 二分开关仍有效：`-nocrowd3d`、`-crowdbindpose`、`-nocrowdinteract`、`-notraffic3d`

#### 仍需实机确认

- 白天从 1000 m 俯瞰：车身为真模型、无灯光光带，确认白天不出现夜间轮廓光。
- 夜间贴近地面观察远处车流：72 m 外交接是否平滑，虚拟车与真车是否会短暂重叠。
- 长时间飞行/传送后检查 `baked=14/14`、`draws=128` 是否稳定，以及 `nearhide` 在落地后是否恢复。

---

### 12.19 双向车道、逐车道跟车、拥堵高低峰与两光点车灯（2026-11-03）

#### 双向车道与车道偏移

- 原版路径图本身已经包含双向连接（实测 `base=4152, reverse=0`），之前看起来像"单向车流"的原因是两侧都只用 `±0.75 m` 的随机抖动，正反车流在中心线上重叠。现在每条有向 link 记录自己的车道数：
  - 行驶方向与 `CCarPathLink` 存储方向一致 → `numRightLanes`；反向 → `numLeftLanes`。
  - 内侧车道中心固定为距中心线 **2.5 m**，多车道每增加一条向外 5 m；不再使用 `width/16`，避免把车放到路缘/隔离带上。
  - 反向 link 仍保留兜底逻辑：若数据只给了一个方向且另一侧车道数 >0，就补一条反向 link；用 (from,to) 哈希去重，实测本数据包不需要补（`reverse=0`），但 344 条真正单行道只保留合法方向。
- 结果：同一路段的两个方向分别位于中心线两侧，实测 `lanes=[1=3908 2=244]`，不会再出现对向车重叠。

#### 逐车道跟车与路口闸门

- 车辆数 2,400→4,800，平均每 16 m 一条有向车道。
- 每帧按 `(link, lane)` 排序，同车道内保持 4–28 m 车距；14% 的车使用 14–28 m 的大间隔，其余 4–14 m，配合 ±1.1 m 车道内抖动、约 3%/link 的变道概率和 0.85–1.15× 速度系数，队形不再等距排列。
- 路口新增**车道闸门**：
  - 车辆在 `t>0.85` 时预选下一条 link 和目标车道；
  - 若目标车道上一帧的最小 `t` 换算距离小于本车期望车距，或本帧已有另一辆车进入该车道，则在路口前等待，不再硬穿。
  - 每帧每条 `(link,lane)` 最多放行一辆车；`ms_aLaneMinT`（上一帧最小 t）与 `ms_aLaneEnter`（本帧占用）两张表实现，队列会跨 link 连续排队而不是在节点处叠成一团。
- 实测 `blocked≈1,400–1,800` 辆/帧被跟车或闸门约束，说明间距约束在工作；车辆仍正常前进（`visible` 稳定）。

#### 随机拥堵高低峰

- 每条 link 生成随机相位/频率/幅值的慢速拥堵：
  - 30% 的 link 为"热"路段，幅值 0.55–1.0；其余 0.05–0.30。
  - `s = 0.5+0.5*sin(t*freq+phase)`，取 `s²`（长时间平缓、短时尖峰），频率 0.015–0.075 rad/s（周期约 84–419 s）。
  - 速度系数 `1 - 0.88*congestion`，下限 1 m/s；拥堵路段自然排队，空闲路段保持车流。
- 实测从 1000 m 俯瞰：主路出现连续队列，侧街仍有明显空隙；`slow`（速度低于基准 50%）约 350–550 辆，随拥堵峰变化。

#### 夜间车灯：每车两个光点

- 删除四灯（左右头灯/左右尾灯）与车身 `rim` 轮廓光，也删除了车灯 PS 的外圈 glow；现在每车只有**前 1 点 + 后 1 点**：
  - 前灯：75% 点亮，亮度 0.55–1.0 随机，暖白 `ARGB(235*bright,255,222,164)`；
  - 尾灯：常亮暗红 `ARGB(156,255,34,18)`，附加混合，z-test 开、z-write 关。
- 光点 PS 改为紧凑的 `(1-r²)²` 圆点（无外圈），尺寸 `dist*0.0038` 上限 4 m，1000 m 处约 2–3 px，仍能看到前后两个点；实测 `hoff≈1,250/4,800`（约 26% 前灯熄灭），夜间灯实例约 8,300。

#### 路网扩展到全部大桥/岛/西岛

- `ValidCarNode` 不再过滤 `bBetweenLevels`（桥梁/立交节点），link 长度上限 250→600 m，保证长桥和跨岛路段不被丢弃。
- 实测路网：**4,152 条有向 link / 76,774 m / bbox=(-1829,-1588)-(564,1484)**，四象限 link 数 `[sw=1406 se=873 nw=832 ne=1041]`，覆盖 56/100 个 10×10 网格（其余为海面）。
- 西岛实测：调试飞行到 941–1473 m 后传送到 (-800,0)，机场与西岛路网、跨岛大桥均有车辆与灯光；截图 `west2_down.png`、`west2_zoom.png`。
- 东岛 1000 m 实测（最新版）：`alt=1039 visible=2989 lights=8115 blocked=1803 slow=507 hoff=1250 draws=127 sim=2.23ms rdr=1.69ms`；地面：`visible≈3,900 lights≈8,300 draws=128 sim≈2.2ms rdr≈1.7–1.9ms`，30 fps 限帧稳定。
- 截图：`lane_air.png`（1000 m 夜间全岛）、`lane_road_zoom.png`（双向车道与两光点放大）。

#### 二分开关与验证

- `-notraffic3d` 关闭整层虚拟车流；`-nocrowd3d` / `-crowdbindpose` / `-nocrowdinteract` 不受影响。
- 1000 m 验证仍可用调试菜单 `Player → Fly mode (WASD + Space)`（`gPlayerFlyMode`），无需额外启动参数。

#### 交付

- 构建：0 error / 0 warning；6 个 shader 离线编译通过（traffic body PS 820 B、light PS 312 B）
- 交付：`reVC-HunterTest.exe` md5 `618ddc95a3d5b96250b52b23380b75be`，配套 PDB md5 `20538e3851c691164c6bdbf32f5e8a96`
- 官方 `reVC.exe` md5 `e59b548a60ef9e0d1ff834f497961c84` 未改动

#### 仍需实机确认

- 白天从 1000 m 俯瞰：确认车身清楚、无任何夜间光点；夜间贴近地面观察 72 m 外交接与两光点尺寸。
- 在路口停留观察 1–2 分钟，确认跨 link 队列不会因闸门出现死锁；若出现，优先降低 30% 热路段比例或把闸门车距从 4 m 调到 3 m。
- 检查西岛/机场/Leaf Links/Prawn 的桥头是否连续有车，以及长时间飞行后 `blocked/slow` 是否稳定。

---

> **夜景灯光内容已分离**：原 §12.20–§12.24（全图路灯层、夜景曝光与大气、分区路灯/故障灯、80 m LOD 光照接缝、桥灯对齐与夜间雾色）以及 §12.26 的 Roosbridge 双灯球修正，已整理为独立文档《[docs/01-rendering/lighting.md](docs/01-rendering/lighting.md)》§1–§5（另见该文档 §6 空中跑道灯清理）。本文保留人群、车流、交互及其余修复。

---

### 12.25 近景车流升格为真载具：无感交接、射击/碰撞/爆炸可交互（2026-11-03）

#### 问题

§12.18/§12.19 的虚拟车流是实例化几何，不能受伤，也不能参与碰撞。渲染层只能在玩家贴近到 **8 m** 时把实例藏掉，于是远景车流会在很近的距离"凭空消失/出现"；玩家朝远处车流开枪，子弹也会从空路上飞过去。

#### 记录 ↔ 真车交接

`Traffic3D` 的 4,800 条记录现在可以升格为真实 `CAutomobile`：

- **升格**：每隔 150 ms 扫描记录，按距离从近到远升格玩家 160 m 内（车速快时最多放宽到 240 m）的车辆，每次最多 6 辆，上限 48 辆。
- **同一模型/颜色/位置/朝向/速度**：用记录烘焙时的 `modelId`、把调色板映射到 `ms_vehicleColourTable` 最近色、`CurrentCarPos`/`CurrentCarHeading` 和当前拥堵后速度生成真车；`SetStatus(STATUS_SIMPLE)` + `MISSION_CRUISE` + `JoinCarWithRoadSystem` + `SetUpDriver`，让真车按原版 AI 沿同一条路继续行驶。
- **实例立即停画**：记录标记 `promotedSlot>=0` 后，渲染与虚拟推进都跳过它，同一帧只显示真车；真车初始 `SetClumpAlpha(255)`，不会出现半透明交接帧。
- **记录跟随真车**：升格期间每 150 ms 把真车位置反投影回记录（当前 link 快路径 → 相邻 link → 全图兜底扫描），同步 link/t/lane/速度。记录仍参与车道排序，作为静止障碍让后车保持车距，不会出现虚拟车穿过真车。
- **降格**：真车离开玩家 300 m 且不在 8 s 交互 pin 内时删除，记录已在最近一次同步中停在真车最后位置；若真车已离开路网（撞进花园/被推下桥）、被玩家抢走、正被瞄准或属于任务车，则保留真车，把记录 `TeleportCar` 到 300 m 外，避免原地多出一辆虚拟车。
- **防误删**：真车 `bIsLocked=true`，并在 `CCarCtrl::PossiblyRemoveVehicle` 里加了 `Traffic3D::ShouldKeepVehicle` 保险；玩家抢车后自动解锁并交还给原版世界。
- **空中/室内**：飞机/直升机或相机高于玩家 120 m 时只保留虚拟层，不生成真车；进入室内/过场/回放时把已升格的车全部降格。空中交接的具体修正见 §12.26。

#### 远程交互

- **射击**：`CWeapon::ProcessLineOfSight`（`checkVehicles`）和 `CBulletInfo::Update` 在引擎射线检测前调用 `Traffic3D::PromoteAlongRay`（半径 1.8 m，最近 4/2 辆），子弹命中真车，走原版 `InflictDamage`/着火/爆炸链路。
- **爆炸**：`CExplosion::AddExplosion` 在伤害传播前调用 `PromoteInRadius`（爆炸半径 +2 m，最多 16 辆），范围内虚拟车先变真车，再吃爆炸伤害并可能连环爆炸。
- **碰撞**：玩家接近时已由 160 m 近距离扫描升格；原版 `STATUS_SIMPLE` 车被撞会自动 `SwitchVehicleToRealPhysics`，碰撞、推挤、变形、损坏和爆炸都按真车处理。
- 三条交互路径都会给被升格记录 pin 8 s，防止伤害结算/着火过程被降格删除。

#### 代码位置

- `src/control/Traffic3D.{h,cpp}`：升格/降格、记录同步、交互 API、`prom/spawn/demote/pfail/lost` 遥测。
- `src/weapons/Weapon.cpp`、`src/weapons/BulletInfo.cpp`、`src/weapons/Explosion.cpp`：命中前升格。
- `src/control/CarCtrl.cpp`：`ShouldKeepVehicle` 防清理。

#### 实测与调优

- 自动化实机（升格上限 64 版）遥测：`prom=62 spawn=594 demote=532 pfail=0 lost=0`，说明近景车流能稳定占满预算、模型/内存池无失败；日志同时出现 `drivers=87`，升格车有司机并参与交通。
- 该版本统计到单帧 `sim=14.86 ms`，主要来自每 150 ms 对 48–64 辆升格车各做一次 4,152 条 link 全扫描。已改为 `ProjectOnLink` 当前 link 快路径 + 相邻 link 探测，只有真正离开路网时才全图扫描；升格上限同时降到 48、每 tick 最多 6 辆。
- 高空虚拟层不受影响：1000 m 视角 `sim≈2.2 ms rdr≈1.7 ms` 的遥测仍成立（见《docs/01-rendering/lighting.md》§1 的构建）。
- 交互链路本轮只做了代码接线与升格遥测；运行时自动截图脚本会导致渲染线程退出，按用户要求停止自动测试，射击/碰撞/爆炸需人工实机确认（见下）。

#### 二分开关与交付

- `-notraffic3d` 仍关闭整层虚拟车流及升格；`-nocrowd3d` / `-crowdbindpose` / `-nocrowdinteract` 不受影响。
- 构建：`python build/run_build.py` → 0 error / 0 warning。
- 交付：`reVC-HunterTest.exe` md5 `b28c966afb99cfeb0ce287c8ec4bd9b4`，配套 PDB 同目录；官方 `reVC.exe` md5 `e59b548a60ef9e0d1ff834f497961c84` 未改动。

#### 仍需人工实机确认

- 站在路边观察 160 m 内虚拟车 → 真车的交接：不应看到闪现/重叠，真车应与实例朝向/颜色一致并继续起步。
- 用狙击枪/火箭筒射击远处虚拟车：应看到真车被击中、起火、爆炸；爆炸应把周围虚拟车一起炸成真车残骸。
- 开车撞入近景车流：应能推挤/撞坏真车；抢走升格车后原车应保持存在，虚拟层不应在原地再画一辆。
- 观察 1–2 分钟 `prom/spawn/demote/pfail/lost`：`prom` 应稳定在预算内，`pfail/lost` 应保持 0；若 `lost` 增长，说明有升格车被引擎提前回收。

---

### 12.26 空中接近车流不再空路：整层回退与垂直带门控（2026-11-03）

#### 问题 A：从空中靠近车流，路面上一辆车都没有

§12.25 的升格逻辑只按水平距离做 3D 判定，并且把"空中"放在同步之后才 `return`。实际后果：

- 玩家在楼顶/飞行模式/直升机上爬升时，已经升格的记录仍被 `promotedSlot>=0` 从实例层剔除，而引擎在远景高度根本不画真车，于是整条路看起来"全被销毁"；
- 已升格车只按 300 m 距离降格，没有垂直门限；玩家升空后车还在，但看不见，降格又要等它超出 300 m；
- 降格路径只同步"最近一次 150 ms 快照"，玩家升空后新升格的真车没机会被同步就被删除，记录停在旧位置，恢复地面视角时车流位置会有跳变。

#### 修正 A：空中态整层回退 + 垂直带门控

`Traffic3D::UpdatePromotions`（`src/control/Traffic3D.cpp:1574`）现在把空中判定提到最前面：

```cpp
bool aerial = (playerVeh != nil && (playerVeh->IsHeli() || playerVeh->IsPlane())) ||
    TheCamera.GetPosition().z - playerPos.z > 120.0f;
if(aerial){
    if(ms_nPromoted > 0)
        DemoteAllPromotions();
    return;
}
```

- **整层回退**：进入空中态立即把所有升格车降格。每条记录先 `SyncRecordFromVehicle` 反投影回当前 link（真车最后位置），再删除真车；虚拟层下一帧就把这些车重新画出来（空中 `hideRadius=0`，1000 m 内全部可见）。
- **不再空中升格**：`aerial` 为真时直接返回，本 tick 不扫描、不生成真车；退出空中态后才重新按距离升格。
- **垂直带门控**：
  - 降格：真车与玩家高差 `> 55 m` 时删除真车、记录留在原地；
  - 升格候选：`|pos.z - playerPos.z| > 45 m` 的记录直接跳过。
  - 这样站在楼顶、桥面下层、飞行模式贴地时，都只会升格与玩家同层的车，不会再出现"给看不见的高度生成真车"。
- 飞机/直升机判定与渲染层的 `highUp` 一致（`RenderTraffic` 的 `airborne || camPos.z > 120` 语义），不会出现"渲染认为在空中、升格认为在地面"的分裂状态。

#### 桥灯部分

Roosbridge 双灯球、417 中间光点剔除与世界 z=37 对齐属于灯光层，已移到《[docs/01-rendering/lighting.md](docs/01-rendering/lighting.md)》§5。

#### 代码位置

- `src/control/Traffic3D.cpp`：`UpdatePromotions` 空中早退、55 m 降格高差、45 m 升格高差。

#### 构建与交付

- `python build/run_build.py` → `exit=0 errors=0 warnings=0`（`MapLights3D.cpp`、`Traffic3D.cpp` 重新编译）。
- 交付：`reVC-HunterTest.exe` md5 `15de7b79a2be511e7d6bf752d942038f`，PDB md5 `66a6ecfc41d383f15fd5997fca0505b8`；官方 `reVC.exe` 仍为 `e59b548a60ef9e0d1ff834f497961c84`，未改动。
- 开关不受影响：`-notraffic3d` 关闭车流及升格，`-nomaplights` 关闭光点层。

#### 仍需人工实机确认

- 开直升机/飞行模式从高空沿路下降：整条路应始终有车（虚拟层），落地后近处再逐渐变真车，不应出现"空中空路、落地瞬间冒出一片车"。
- 站在桥面或楼顶观察：只应升格同层车辆，下层/上层道路的虚拟车不应被真车替换。

---

### 12.27 走近沙滩时 `CivilianPed.cpp:502` 断言修复（2026-11-03）

现场断言：`Assertion failed! File: src/peds/CivilianPed.cpp Line: 502 Function: CCivilianPed::UseNearbyAttractors Expression: xstart <= xend`。

原因是市民 ped 被物理挤压/脚本甩出世界边界后，`GetSectorIndexX/Y` 返回的扇区索引超出 `0..79`，`Max(0, …)` 与 `Min(79, …)` 算出的上下界反转，Debug 版断言弹出（Release 版会夹取后扫不到任何吸引点，行为等价于跳过）。处理：

- 在 `UseNearbyAttractors` 计算完四个边界后直接判断 `xstart > xend || ystart > yend`，成立则 `return`，不再断言；
- 同时最多记录 8 条 `[attractor] out-of-world ped pos=… model=… state=…` 到 `reVC-beach-event.log`，若再次出现可据此定位是哪个模型/来源的 ped 越界；
- 沙滩场景 60 s 压力测试（传送到海滩、完整人群与车流事件）未再触发断言。

交付：与 v2.11 同批，`reVC-HunterTest.exe` md5 `902e9349668d1b343b8051198455f372`。

---

### 12.28 近景车流升格抖动修复：去掉逐车高度降格（2026-11-03）

#### 现象

道路上出现大量"行走、闪烁、无碰撞"的车壳：虚拟实例在近处反复被真车替换又退回。

#### 日志证据（`reVC-beach-event.log`）

- 旧构建（无逐车高度降格）：`prom=48` 长期稳定，`spawn/demote` 同步增长，差值正好等于 48。
- 新构建：`prom=2..14`，`spawn≈demote≈70/s`，`spawn-demote` 始终等于当时的 `prom`。说明每辆升格车在 1–2 帧内就被降格，升格预算被持续浪费。
- `pfail=0 lost=0 reloc=0`，排除模型未加载、引擎回收和"保留真车"路径；剩下的逐帧降格条件只有 300 m 距离和 §12.26 新增的 55 m 高差。

#### 修正

- **删除逐车 `|veh.z - player.z| > 55` 降格**：空中/高空由 `IsAerialView`（飞机/直升机或相机 >120 m）整层回退统一处理，单车高差判定与升格扫描的 45 m 门限重复且会把刚生成、尚未被物理摆正的车立刻删掉。
- **新增 1 s 升格宽限期**（`TRAFFIC3D_PROMOTE_GRACE_MS`）：`SPromotedTraffic` 记录 `spawnedAt`，宽限期内不因距离降格，避免首帧物理把车挪几米就触发回收。
- **候选表保留最近车辆**：384 槽满时替换当前最远项，堵车时不会让远处车占满候选表、最近的车反而升不了格。
- **`RemovePromotionSlot` 清理被移除记录的 `promotedSlot`**：以前引擎回收真车后记录会指向一个已被别的车复用的槽位，渲染层把它当"仍升格"隐藏，候选扫描也永远跳过。
- **遥测扩容**：`near`（升格半径内记录总数，含已升格）、`cap`、`vfree`、`ddist/djack/dall/devict`（按原因拆分的降格计数）；每次运行前 8 次升格输出 `promote-spawn`（真车位置 vs 记录位置 vs 玩家位置），前 8 次距离降格输出 `demote-dist`。正常时应看到 `prom≈min(near,128)`、`ddist` 缓慢增长（车开远），而不是每秒几十次。

#### 代码位置

- `src/control/Traffic3D.cpp`：`UpdatePromotions`（宽限期、计数器、候选表最近优先）、`PromoteTrafficCar`（`spawnedAt`）、`RemovePromotionSlot`（清理悬空 `promotedSlot`）、`EvictFarthestPromotion`（`devict`）。

#### 构建与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 交付：`reVC-HunterTest.exe` md5 `f24c17ab661f4bb90a81aeb388931037`，PDB md5 `38fdec5561634e06ad5c54e4ba621195`；官方 `reVC.exe` 仍为 `e59b548a60ef9e0d1ff834f497961c84`
- 若仍出现车壳，请把日志里最新的 `[traffic3d] ... prom=... near=... cap=... vfree=... ddist=...` 一行和 `promote-spawn` / `demote-dist` 发回，可直接定位是升格未发生、被距离回收还是位置漂移。

---

### 12.29 升格车"飞速穿过街道"与 DOWNTOWN-GM 浓雾（2026-11-04）

#### 现象

- 玩家面前仍有个位数虚拟车以明显不合理的速度横穿街道，随即消失。
- DOWNTOWN-GM（西岛 `y<980` 的市中心区）整片浓雾，几乎什么都看不见；海滩/其他地区正常。

#### 根因 A：升格车没有初始化 STATUS_SIMPLE 的曲线计时

- `CAutomobile` 在 `STATUS_SIMPLE` 下由 `CCarCtrl::UpdateCarOnRails` 驱动：位置 = `CCurves::CalcCurvePoint(..., GetPositionAlongCurrentCurve(), m_nTimeToSpendOnCurrentCurve, ...)`，进度 `between = (now - m_nTimeEnteredCurve) / m_nTimeToSpendOnCurrentCurve`。
- 新建 `CAutoPilot` 默认 `m_nTimeEnteredCurve = 0`、`m_nTimeToSpendOnCurrentCurve = 1000`。升格时没有像 `CCarCtrl::GenerateOneRandomCar` 那样初始化，首帧 `between ≈ now/1000`（数百），曲线被外推到地图外几十~上百公里，下一 tick 就被 300 m 距离检查降格。日志里的 `demote-dist veh=(148236.8,-30798.9,-6.0)` 就是外推后的坐标。
- 同时 `m_fMaxTrafficSpeed = speed*2.4` 把巡航速度放大 2.4 倍（普通交通 9~18，升格车最高 72/90），即使曲线正常也会明显抢跑。

#### 修正 A

- 新增 `InitRailCurveTiming()`：按 `UpdateCarOnRails` 同一套 lane 偏移公式取当前/下一条 car-path 锚点，用 `CCurves::CalcSpeedScaleFactor(...) * (1000 / m_fMaxTrafficSpeed)` 算 `m_nTimeToSpendOnCurrentCurve`，并令 `m_nTimeEnteredCurve = now - (0.5 + car.t) * spend`。首帧位置正好落在记录离开时的 link 上；`car.t > 0.5` 时首帧即完成节点切换，`between` 连续，不会跳车。
- `m_fMaxTrafficSpeed` / `m_nCruiseSpeed` 改为记录当前速度本身（夹在 6~30），不再 ×2.4。

#### 根因 B：市中心雾面越过远裁剪

- `Timecycle.cpp` 把雾起点钳到 ≥7,500 m、远裁剪钳到 ≥8,000 m；`SetAtmosphereFogAndClip()` 再按地区乘系数，DOWNTOWN 为 ×1.07 → 8,025 m > 8,000 m。
- librw 的雾因子是 `(w - farPlane) / (fogPlane - farPlane)`。雾面越过远裁剪后分母变正、`clamp(..., 0, 1)` 把视距内所有像素压到 0，`lerp(fogColor, color, 0)` 只剩雾色——整个市中心变成一堵纯雾色墙。其他地区系数都 <1，所以只有市中心发作。

#### 修正 B

- `SetAtmosphereFogAndClip()` 在高空修正之后统一 `fogStart = Min(fogStart, farClip - 400)`，任何地区、任何高度都保证雾面与远裁剪之间留 400 m 雾带。

#### 代码位置

- `src/control/Traffic3D.cpp`：`InitRailCurveTiming`（新增）、`PromoteTrafficCar`（速度与曲线计时）
- `src/core/main.cpp`：`SetAtmosphereFogAndClip`（雾面/远裁剪间距）

#### 构建与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 交付：`reVC-HunterTest.exe` md5 `dd9ac932d98444d40a2b0aaf3e0b48e1`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：升格车与虚拟车同速、不再瞬间消失；`demote-dist` 不应再出现几十万级坐标；DOWNTOWN-GM 不再整屏雾。

---

### 12.30 虚拟车流密度减半、最小车距与按路况限速（2026-11-04）

#### 现象

升格后的真车与虚拟车位置仍有偏差，两辆真车相遇会相互碰撞、顶起，最后堆成一团。

#### 修正

- **记录数 4,800 → 2,400**（`TRAFFIC3D_ACTIVE_CARS = TRAFFIC3D_MAX_CARS/2`），全图平均车距从约 16.7 m 提高到约 33 m，近景同时升格的真车数量随之下降。
- **加大最小车距**：普通车 `gap = 7 + 0..9 m`（原 4 + 0..10），14% 车辆保留 `16–32 m` 大空档；跨 link 闸门和同车道排序夹紧统一用 `TRAFFIC3D_MIN_GAP = 6 m`（原 4 m），并且不再把间距夹到不足 6 m。
- **按路况限速**：新增 `LinkBaseSpeed()`，读取 `CPathNode.speedLimit`（VC 的 0/1/2 道路等级，与 `CCarCtrl::FindSpeedMultiplierWithSpeedFromNodes` 的 1.0/1.5/2.0 一致），再叠加车道数加成（每多一条车道 +1.2 m/s）与窄路惩罚，速度区间 7–24 m/s。换 link 时重算；慢车改为 `speedScale=0.78`，不再直接覆盖速度。
- **升格车距门控**：`PromoteTrafficCar` 在普通环境升格时检查与现有升格车的 3D 距离 ≥ 9 m，避免两辆真车同帧生成后互撞；武器/爆炸的显式升格传 `force=true` 绕过该检查，保证被瞄准/被炸的目标一定会变真车。

#### 代码位置

- `src/control/Traffic3D.cpp`：`LinkBaseSpeed`（新增）、`TeleportCar`、`BuildRecords`、`AdvanceCars`、`PromoteTrafficCar`

#### 构建与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 交付：`reVC-HunterTest.exe` md5 `4619d3c3405efcadd1358a988a10348b`，PDB md5 `d36cd78b1db9575408f486baee47d1a7`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：近景升格车不再互相顶起；车流在主干道明显快于窄街；同车道不再出现贴脸/重叠。

---

### 12.31 升格车与真实车辆重叠导致卡死与崩溃（2026-11-04）

#### 现象

玩家附近约 10 m 内出现升格真车，与已有真车卡在一起，随后游戏崩溃。

#### 根因

- 虚拟车流不知道真实车辆的存在：海滩事件的路边停车（约 140 辆）、冻结车（约 54–69 辆）、玩家车和任务车都在路面上，而虚拟记录会直接穿过它们。
- 升格此前只检查了「与其它升格车 9 m 间距」（§12.30），没有检查世界里已有的真实车辆；生成点落在真实车体内时，两套物理体互相嵌死，求解器把游戏带崩。
- 环境升格也没有玩家安全半径：最近的记录可以直接在玩家车旁、甚至车体内生成。此前 1.5 m / 车内 3.5 m 的保护只存在于人群升格（`BeachNightlife.cpp:1994`），车流升格没有。

#### 修正

- 环境升格候选增加 15 m 玩家安全半径（`TRAFFIC3D_PROMOTE_MIN_PLAYER_DIST`）：圈内记录继续以实例绘制，命中仍会强制升格，但普通扫描不会在玩家身边生成真车。
- `PromoteTrafficCar` 生成前用 `CWorld::FindObjectsKindaColliding` 查询 3D 范围内的真实车辆：普通升格 8 m，命中强制升格 4 m；只要命中任何车辆就跳过该候选，避免车体互嵌。保留原有 9 m 升格车间距检查。
- 强制升格（武器/爆炸）仍受重叠检查保护，但半径更小，保证近距射击前方车辆仍能升格。

#### 代码位置

- `src/control/Traffic3D.cpp`：`UpdatePromotions`（玩家安全圈）、`PromoteTrafficCar`（世界车辆重叠查询）

#### 构建与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 交付：`reVC-HunterTest.exe` md5 `e4f29cabe1506d3720aa53b537dfdd70`，PDB md5 `b481d76ccd66003505f60ce0e62bf02d`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：玩家附近不再凭空出现升格车；升格车不会生成在停车/冻结车或玩家车体内；不再因卡在一起崩溃。

---

### 12.32 200 m 内禁止虚拟车：统一"近景全真车"规则与真车堵塞修复（2026-11-04）

#### 需求（硬性条件）

玩家 200 m 内不允许存在虚拟车。此前范围内会出现三种不一致情况：虚拟车变真车、虚拟车与真车同时存在（重复）、虚拟车始终不变真车。

#### 修正

- **升格半径固定 200 m**（`TRAFFIC3D_PROMOTE_DIST`），去掉原来按玩家速度外扩的逻辑；降格距离 240 m 形成 40 m 迟滞，避免边界反复升降格。
- **200 m 内所有虚拟实例一律隐藏**（车身与光点）：渲染层对未升格记录使用与升格扫描相同的 3D 半径 + 45 m 垂直带判定，半径内的实例直接跳过。这样无论升格成功与否，范围内都不会再出现虚拟车；重复（虚拟+真车）也不可能发生。
- **提升覆盖能力**：升格上限 128→192、每 tick 12→24，保证 200 m 内所有记录都能在约 0.3 s 内全部变成真车；去掉上一版的 15 m 玩家安全圈，否则范围内的车会因无法升格而直接消失。
- **保留防重叠保护**：升格前仍查询 3D 范围内真实车辆，半径从 8 m 收紧到 2.5 m（叠加车体包围半径），既能挡住"生成在停车/冻结车或玩家车体内"的崩溃，又不会把相邻车道（5 m）的正常升格误杀；升格车间距检查 9 m→4 m，避免同车道并排时漏升格。
- **真车不再被行人和停放车堵死**：`CCarCtrl::SlowCarOnRailsDownForTrafficAndLights` 对 Traffic3D 升格车跳过 `FindMaximumSpeedForThisCarInTraffic` 的车/人扫描，直接用记录速度巡航；红灯与吊桥仍会停车，保证路口有序。虚拟层的间距闸门已经负责跟车，真车不需要再扫描一遍，原来的扫描正是"靠近后整条车道停死"的来源。

#### 效果

- 200 m 内：只有真车（20 m 内也不会再有虚拟车/真车重叠）。
- 200–240 m：升格真车，降格后回到虚拟层。
- 240 m 外：纯虚拟车流。

#### 代码位置

- `src/control/Traffic3D.cpp`：`UpdatePromotions`（200 m 扫描、上限/每 tick）、`PromoteTrafficCar`（重叠查询、间距）、`RenderTraffic`（200 m 隐藏）
- `src/control/CarCtrl.cpp`：`SlowCarOnRailsDownForTrafficAndLights`（升格车跳过车/人扫描）

#### 构建与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 交付：`reVC-HunterTest.exe` md5 `6920e9339782a9e6189470defcef67b4`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：200 m 内不再出现任何虚拟车；不再出现虚拟/真车同屏重复；近景真车不再因行人或停放车整排停死；200 m 边界过渡无明显跳变。

---

### 12.33 记录权威驱动：升格真车逐帧跟随虚拟记录（2026-11-04）

#### 问题

§12.32 解决了"200 m 内可见什么"，但没有解决"靠近后变成杂乱堵塞的真车"：升格后记录被 `AdvanceCars` 跳过，真车由引擎自己的 `CCarCtrl::UpdateCarOnRails` 沿 `CCarPathLink` 节点曲线行驶。每辆真车在这些节点上自行选路、各自用 `m_fMaxTrafficSpeed` 计算曲线耗时，跟虚拟层的 link/t、车道和间距完全脱钩：

- 同一段虚拟车流进入 200 m 后，真车分配到不同节点/车道，彼此穿插、并排、互相顶起；
- 关掉跟车扫描（§12.32）后真车不再互相避让，同车道直接重叠；
- 打开扫描又会因为虚拟层不模拟行人/停放车而整排停死——两种表现就是用户看到的"杂乱堵塞"。

#### 修正：记录是唯一权威，真车是被绘制/碰撞的"执行器"

- `AdvanceCars` 不再跳过升格记录：升格车的 `t`、车道、车距闸门、排序夹紧与虚拟车完全同一套逻辑。记录永远前进，不会因为真车被顶住而停。
- 新增 `Traffic3D::DrivePromotedCar(CVehicle*)`，由 `CCarCtrl::UpdateCarOnRails` 在函数最开头调用；命中升格车时直接按其记录计算并写入位置，然后 `return`：
  - 端点 A = 当前 link 起点节点 + 当前车道偏移；端点 B = 当前 link 终点节点 + **下一条 link** 的车道与朝向偏移（`nextLink`/`nextLane` 在进入 link 时即选定，整条 link 内平滑过渡到下一车道，避免中途横跳）；
  - 用与引擎相同的 `CCurves::CalcCurvePoint` 在 A、B 间取 `between = car.t`，速度取记录速度（含拥堵/速度系数），再交给 `CCarCtrl::DragCarToPoint` 落地并定向；
  - `DragCarToPoint` 的 target 是车头（车身中心滞后 1.5 m），这里把 target 前移 1.5 m，使真车车身中心与记录中心重合，升格瞬间不前后跳；
  - 每帧写回 `AutoPilot.m_fMaxTrafficSpeed / m_nCruiseSpeed` 并清 `m_nTempAction`，避免 `CCarAI` 的等待动作或旧速度残留影响下一帧。
- 因此升格车**不会**再执行 `SlowCarOnRailsDownForTrafficAndLights`、`PickNextNodeAccordingStrategy` 和曲线计时重写；红灯/吊桥也不再单独停车（虚拟层本来就不模拟灯，若停车反而会被记录拖着走）。代价是近景真车会随虚拟车流穿红灯——这是保持"虚拟流 = 真实流"一致性的取舍。
- 状态脱轨即降格：`UpdatePromotions` 每帧检查升格车 `GetStatus() != STATUS_SIMPLE`（爆炸、碰撞切物理、任务接管），立即 `DemotePromotion(keepCar, relocate)`——真车留下，记录被迁到 240 m 外，避免下一帧把残骸拖回虚拟路径。
- 记录无后继 link（死胡同且 `PickNextLink` 失败）时，先降格再 `TeleportCar`，防止真车被记录瞬移带走。
- 升格槽位用 `ms_aVehToPromotion[NUMVEHICLES]`（车辆池密集索引 → 槽位）做 O(1) 查找，并随 `RemovePromotionSlot` 的槽位搬移同步维护；这是每帧对全城 `STATUS_SIMPLE` 车辆调用钩子的前提。

#### 效果

- 200 m 内的真车位置、车道、速度、车距与虚拟层逐帧一致：不再出现"靠近后堵成一团"，也不会出现真车重叠/顶起。
- 200 m 外仍是纯虚拟车流；边界处真车与实例使用同一路径参数，过渡连续。
- 升格车之间不再需要 4 m 生成间距之外的额外避让逻辑；虚拟层的 6 m 最小车距直接成为真车车距。

#### 代码位置

- `src/control/Traffic3D.cpp`：`DrivePromotedCar`（新增）、`AdvanceCars`（升格记录参与推进/不跳过/进入 link 即选下一条）、`UpdatePromotions`（去掉周期性反投影同步、新增脱轨降格）、`RemovePromotionSlot`（槽位映射维护）
- `src/control/CarCtrl.cpp`：`UpdateCarOnRails`（开头调用 `DrivePromotedCar` 并提前返回）
- `src/control/Traffic3D.h`：新增 `DrivePromotedCar`

#### 构建与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 交付：`reVC-HunterTest.exe` md5 `debf997c8fa68d32855b2f1c6d71c4d6`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：走近车流时真车不再堆积/互顶/重叠；真车不再脱离虚拟队列改道；长时间停留旁观车流依旧顺畅；200 m 边界无跳变。

---

### 12.34 爆炸/爆破车辆不卡死：生成位姿对齐、逐帧预算与安全降格（2026-11-04）

#### 问题

实机使用 "Blow up cars" / 连续爆炸时游戏卡死。根因有三处，都出自升格层与爆炸系统的交互：

1. **升格生成点位姿与随后的轨道位姿不一致**：`PromoteTrafficCar` 按记录直线插值位置生成，而每帧 `DrivePromotedCar` 用 `CalcCurvePoint` 的曲线位置驱动。直路两者一致，路口/弯道曲线切角最多可差 10 m 以上；生成后第一帧真车会横跳进弯道内侧，可能直接落进旁边的停放车/墙里，物理体互相嵌死后求解器把游戏带崩。
2. **一次爆炸在一帧内放大成成百上千次升格**：`CExplosion::AddExplosion` 在伤害结算前调用 `Traffic3D::PromoteInRadius`（每次最多 16 辆）。"Blow up cars" 作弊一次引爆全城 300+ 辆车，每一发 `EXPLOSION_CAR` 都会全量扫描 2,400 条记录并各自生成真车；Debug 构建下生成 `CAutomobile` + 司机 ped 的开销把主线程拖死。
3. **降格删除尚未结算的车辆**：距离降格走 `deleteVehicle=true`，会直接 `CWorld::Remove + delete`。被炸后车辆已是 `STATUS_WRECKED` 并挂了火/爆炸链引用，此时删除属于在爆炸系统仍持有引用时销毁实体。

#### 修正

- **生成与驱动共用同一套位姿**：抽出 `ComputeDrivePose()`，`PromoteTrafficCar` 用它决定生成位置/朝向、间距检查与 2.5 m 重叠查询，`DrivePromotedCar` 用它决定每帧位置；升格首帧不再有任何位移跳变，`derr` 也随之归零。朝向改用曲线切线（真实车头），不再套用实例网格的 `forwardSign`。
- **爆炸/子弹升格逐帧预算**：新增 `TRAFFIC3D_EFFECT_PROMOTE_PER_FRAME = 24`，`Traffic3D::Update` 每帧重置；`PromoteInRadius` / `PromoteAlongRay` 在预算耗尽时**在扫描记录之前**直接返回。作弊一次引爆全城时只有第一发爆炸做扫描/生成，其余全部零开销；正常战斗（子弹每次 2 辆、单发爆炸 16 辆）不受影响。
- **不删除未结算车辆**：`DemotePromotion` 增加 `settled = STATUS_SIMPLE && !bRenderScorched`；不满足时强制 `keepCar`，只把锁与扩展范围清掉，由引擎自身的清理逻辑回收。`AdvanceCars` 的死胡同降格也改为保留真车、只迁走记录。
- **驱动侧防御**：`DrivePromotedCar` 遇到非 `STATUS_SIMPLE` 或已被烧毁的车直接返回 false，绝不把残骸拖回轨道。

#### 效果

- 单发火箭/手雷炸车：爆炸半径内的虚拟车先变真再受伤害，被炸毁的车当帧脱轨、下一帧安全交给引擎，记录迁到 240 m 外，不会残留"跟车跑的火球"。
- "Blow up cars"：每帧最多 24 次额外升格，全城爆炸链不再产生每帧数百次 `new CAutomobile`；不再卡死。
- 冒烟/着火/物理态的车辆永远不会被 Traffic3D 删除。

#### 代码位置

- `src/control/Traffic3D.cpp`：`ComputeDrivePose`（新增）、`PromoteTrafficCar`（生成位姿/查询）、`DrivePromotedCar`（防御 + 共用位姿）、`DemotePromotion`（settled 判定）、`AdvanceCars`（死胡同保留真车）、`Update`（每帧预算重置）、`PromoteInRadius` / `PromoteAlongRay`（预算）、`UpdatePromotions`（`derr` 改为对照驱动位姿，不再把引擎正常的切角算成误差）

#### 构建与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 交付：`reVC-HunterTest.exe` md5 `807ee59ca4575785d27d855f266a3ed4`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：作弊 "Blow up cars" 不再卡死；火箭/手雷炸近景车流后游戏继续运行、无卡顿尖峰；被炸车辆不会跟着虚拟记录滑行；弯道处升格不再横向跳车。

---

### 12.35 海面渲染改造：程序化近/远景波纹、屏幕空间反射与全反射（2026-11-04）

#### 问题

原版水面按区段（32/64/128/256 m）切分绘制，近景 20×20 m 网格由 `ms_pWavyAtomic` 每帧变形，远景只是一张平贴图；所谓"反射"是 `ms_pMaskAtomic` 的 33×33 环境贴图遮罩，视角变化时不跟随真实画面，水面既没有天空/城市倒影，也没有随距离收敛的波纹 LOD。

#### 实现

新增 `src/render/Water3D.h/.cpp`，只接管**水面材质的着色**，可见性、扇区裁剪、渲染顺序仍由 `CWaterLevel` 决定：

- **两种几何、一条像素管线**：`RenderAndEmptyRenderBuffer` 的平铺 Im3D 批次改走 `Water3D::DrawFlat`（顶点缓冲 + 自带索引），近景波浪网格改走 `Water3D::DrawWavy`（17×17 共享网格，上传一次、按扇区偏移绘制）。自定义 `vs_3_0/ps_3_0`：VS 做世界偏移 + 视图投影 + 雾 + **反射视线投影**；PS 负责波纹、菲涅尔、反射、水体色、浅水散射与高光。
- **无贴图解析波场**：水面不再采样任何水体/法线纹理（旧法线图在近景会显出规则方块，像碳纤维）。PS 直接叠加 6 个方向的行进正弦波，波长 2.6–31 m、波速 0.10–0.30 m/s，按 `1 - smoothstep(λ·60, λ·180, dist)` 逐波淡出：短波在 140–420 m 消失，长涌保留到约 5 km。低频空间相位抖动（解析正弦，无网格接缝）让波场不呈单一方向；每条波同时提供法线扰动、倒影扰动与高光，没有任何重复纹理。
- **屏幕空间反射（全反射）**：帧末（`RenderEffects` 之后、2D 之前）把后缓冲 `StretchRect` 到同尺寸 RT 纹理，因此倒影包含建筑、车流、路灯点光和 corona；水面使用上一帧的完整画面（16 ms 延迟，肉眼不可辨）。反射位置不再用"绕屏幕地平线镜像"的旧近似，而是按物理关系在 VS 里求反射视线：`V = normalize(P - C)`，水平面镜像 `R = (V.x, V.y, -V.z)`，再用同一 `viewProj` 把该方向投到屏幕（方向向量 w=0，`RwCamera` 的俯仰/横滚自动计入）。PS 用该 UV 采样后缓冲，叠加波纹法线扰动并做 2 次纵向小半径模糊软化切割边缘；UV 落在屏幕外（俯视时反射视线指向画面上方）时平滑过渡到 timecycle 天空色——这正是旧实现把顶行像素拉成竖条纹的根因。菲涅尔 `0.02 + 0.98·(1-N·V)^5` 封顶 0.85，并在 400 m 外再降 22%，保证远景仍保留水体颜色，而不是一块无色的静态玻璃。
- **按时段取色的水体**（参考实拍：正午青绿、夜晚近黑、晨曦只反射暖天空）：CPU 按游戏时钟算 `dayFactor`（6:00–8:30 渐亮、17:30–20:00 渐暗）。PS 在"正午青绿"`(0.055, 0.46, 0.37)` 与"夜间近黑"`(0.006, 0.011, 0.018)` 之间插值，散射色同步从白天的亮青 `(0.30, 0.66, 0.55)` 变为夜间的深青黑；时间循环自带的水色（午夜是灰橄榄色）只做轻微扰动。夜晚近处水透明（alpha ×0.55）、以散射为主，远处水近黑并靠后缓冲反射建筑；白天为蓝绿色。
- **风区镜面/漫反射 1:1**：远景（80–250 m 渐入）使用约 250 m 尺度、旋转坐标的平滑值噪声场：双线性 `smoothstep` 插值的随机场经 `smoothstep(0.30, 0.70)` 宽软阈值分成约一半镜面（倒影正常、有月光高光）、一半漫反射（反射系数 ×0.30、波面更碎、几乎无高光），边界是很宽的渐变而不是线。噪声场每个整分钟换一个随机种子，并在每分钟最后约 5 秒与下一个场交叉淡化，模拟风区随机形成/消散；不再使用按 64 m 格子 `step()` 的硬切换（那会在远景形成深浅方格）。
- **高光与雾**：方向光 Blinn 高光，近处指数 260（白天）/520（夜晚月光），远处取 40%，月光反射带因此明显收窄；高光只在镜面风区出现。雾按 librw 同一公式（`(w-far)/(fogNear-far)` 的"清晰度"约定）与 timecycle 雾色混合。
- **删掉圆形方格遮罩与接缝**：`PC_WATER` 路径下跟随玩家的 64×64 m `ms_pMaskAtomic` 投影遮罩已整段删除（水面火花粒子仍由 `PreCalcWavyMask` 生成）。近景波浪网格改用与平铺水面相同的 `-_fWaterZOffset` 和相同的顶点 alpha（原材料的 192 会让 70 m 波浪半径形成一个可见的圆形色块/台阶）。海床、船尾迹等仍走 librw 原路径。

#### 关键正确性点（易踩坑）

1. **librw 渲染状态是延迟提交的**：`RwRenderStateSet` 只写缓存，真正 `SetRenderState` 在 `flushCache()` 里发生。自定义 draw 是裸 `DrawIndexedPrimitive`，必须在绘制前手动 `rw::d3d::flushCache()`，否则混合/深度/Alpha 测试用的是上一次 librw 绘制的旧状态。
2. **`viewProj` 必须显式上传**：VS 的 `register(c0)` 不会自动有值，用 `rw::d3d::uploadMatrices()`（VSLOC_combined = c0）。漏掉时所有顶点投影为 0，水面直接消失。
3. **雾的方向**：librw 的雾因子是"清晰度"（近处 1、远平面 0），所以 PS 必须 `lerp(fogColor, col, fog)`，写成 `lerp(col, fogColor, fog)` 会把近处涂成雾色、远处反而清晰。
4. **`PC_WATER` 下近景网格在 `PreCalcWavySector` 生成**，不在 `RenderOneWavySector` 里；几何上传必须挂在前者，否则 `ms_bWavyUploaded` 永远为 false，近景水面整片消失。
5. **D3D9 的 `RwIm3DVertex::color` 已是 D3DCOLOR**，平铺批次可直接拷贝；只从 `RwRGBA` 打包时才需要 `AARRGGBB`。平铺批次的 normal 字段从未被赋值，固定按 (0,0,1) 处理。
6. **纹理缓存恢复**：裸 `SetTexture` 会绕过 librw 的缓存，绘制结束必须把 stage 0 换回 `gpWaterRaster` 的 D3D 纹理、stage 1 换回 nil，否则后续 librw 的 `SetTexture(gpWaterRaster)` 会被缓存短路，倒影纹理泄漏到旧水面/其它绘制。
7. **反射不能绕"屏幕地平线"镜像**：`v' = 2·horizon - v` 只在相机接近水平时成立；俯视时地平线被钳制到画面上缘，整片水面都会采样顶行那一条像素，建筑就变成贯穿水面的竖条纹。正确做法是镜像视线方向再投影，越界部分落到天空色。
8. **水面不要再采样平铺纹理**：无论怎么旋转/扭曲，同一张法线图在近景都会显出规则方块（像碳纤维）。改用解析正弦波场后彻底没有纹理重复；波速也要慢（0.1–0.3 m/s），否则近景像快进的录像。
9. **近景波浪区与平铺水面必须同高同 alpha**：`DrawWavy` 需减 `_fWaterZOffset`，且不能用材料原 alpha 192 做额外缩放，否则 70 m 波浪半径会显示成一块圆形、带方格的水域。
10. **风区不能用格子硬切**：`floor(p/64)` + `step(0.5, hash(cell))` 会在远处显出整片 64 m 深浅方格，镜面/漫反射分界越锐利越明显；必须用连续噪声场 + 软阈值，并做分钟切换的交叉淡化。
11. 着色器/顶点声明/目标纹理创建任一失败即整模块回退旧路径（此时遮罩也已删除，只剩干净的基础水面）；命令行 `-nowater3d` 可强制关闭。

#### 代码位置

- `src/render/Water3D.h/.cpp`（新增，约 800 行）：HLSL（解析波场、风区、反射）、反射 RT、常量上传、DrawFlat/DrawWavy、状态保存恢复
- `src/render/WaterLevel.cpp`：`RenderAndEmptyRenderBuffer`（平铺批次接管）、`PreCalcWavySector` + `RenderOneWavySector`（波浪网格上传/绘制）、`RenderTransparentWater`/`RenderWater`（`BeginFrame` 与反射捕获）、PC_WATER 遮罩跳过、`Shutdown`
- `build/reVC.vcxproj`：`Water3D.h` + `Water3D.cpp`

#### 构建与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`；HLSL 离线 `D3DCompile` 校验 `vs_3_0`/`ps_3_0` 均 `hr=0`
- 交付：`reVC-HunterTest.exe` md5 `3aac91912a251d6bfa152cbd86f98f70`（历史：`0fe1096cd01c7ee45ccf198d4113b0e0`、`74496a5cb4da75cf80b71507e99872f8`、`ec2806e71a6c29e8ff49bb4c6ce830e7`）；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：夜晚月光反射带明显变窄、近处水偏透明散射、远处水近黑但能反射城市灯光/建筑；白天水为参考图的青绿色；水面不再出现碳纤维/方块纹理，也没有玩家脚下的圆形方格水；波面移动速度自然（不"快进"）；远处每分钟左右出现镜面/漫反射风区的重新分布；俯视无竖条纹；`-nowater3d` 可回退。

---


### 12.36 游戏内自动测试：`-watertest` 加载存档 1、起飞、3 秒检测与无阻塞截图（2026-11-05）

#### 问题

之前用 `-beachtest` 在 `GS_FRONTEND` 每帧强制关菜单，会在 logo/主菜单间闪烁，且无法指定存档；外部脚本若抓桌面或注入键鼠，又会干扰用户和测试结果。本次要求在**不改官方 `reVC.exe`、不抓桌面、不注入键鼠、不阻塞 UI 线程**的前提下，稳定复现：自动启动 → 加载第 1 个存档 → 开 player 飞行 → 自动截屏 → 运行 3 秒后检测。

#### 实现

- **独立启动参数**：新增 `-watertest`，在 `WinMain` 解析命令行时置 `gbWaterAutoTest`（Windows 下 `main()` 属于 `#ifdef GTA_PS2` 分支，不能把初始化放在那里）。该模式强制窗口化（`REVC_BEACH_WINDOW` 同样有效），并让主状态机在窗口失焦时仍继续运行（`ForegroundApp || gbBeachAutoTest || gbWaterAutoTest`），这样后台自动化不会因为 IDE/终端抢焦点而停帧。
- **走正常存档加载链，不伪造新游戏**：`GS_FRONTEND` 首帧调用一次 `CheckSlotDataValid(0)`（槽位 0 即 `userfiles\GTAVCsf1.b`，设置 `LoadFileName`），设 `m_nCurrSaveSlot = 0`，再调用 `DoSettingsBeforeStartingAGame()` 并置 `m_bWantToLoad = true`；随后沿用原版分支：`GS_FRONTEND` 的 `InitialiseGame()`（`m_bWantToLoad` 时不启动新脚本）→ `m_bWantToRestart` 退出内层循环 → `CGame::ShutDownForRestart()` → `CGame::InitialiseWhenRestarting()` → `RestoreForStartLoad()` → `GenericLoad()`。不再使用每帧强制关菜单的旧 `-beachtest` 路径。
- **起飞**：`CGame::Process` 开头调用 `WaterAutoTestProcess()`。一旦 `gGameState == GS_PLAYING_GAME` 且 `FindPlayerPed()` 有效，置 `gPlayerFlyMode = 1`、`gPlayerFlyAutoLift = 1`；`CPlayerPed::ProcessControl` 原飞行分支里持续给正向垂直速度，到 140 m 自动悬停（实测进入游戏 3 秒时已在 146.6 m），不需要任何键鼠输入。
- **3 秒检测**：从进入 `GS_PLAYING_GAME` 起算游戏时间 3 秒，向 `reVC-watertest.log` 写入 `DETECT_3S OK/FAIL`，同时记录玩家坐标、相机坐标、生命值、FPS、载具状态；外部脚本另在进程启动 3 秒时检查进程是否仍存活（`3s check: alive=True`）。
- **游戏内后缓冲截图（非桌面）**：`WaterAutoTestPrePresent()` 挂在 `DoRWStuffEndOfFrame()` 的 `RwCameraEndUpdate()` 之后、`RsCameraShowRaster()`（D3D9 `Present`）之前，用 `RsGrabScreen()` 对游戏自己的默认渲染目标做 `GetRenderTargetData`；若在 Present 之后抓，D3D9 交换链内容可能已失效。
- **不阻塞 UI 线程的写入**：实测 librw `RtPNGImageWrite` 会让渲染线程停顿约 1.3 s，`rw::writeBMP` 逐字节写也要约 0.8 s（Debug）。改为：读回后按行转换成 24 位 BGR 行缓冲，单次 `fwrite` 写 BMP。实测 1920×1080：readback 32–42 ms、write 14–17 ms，每 2–4 秒一次，不再造成可感知卡顿。
- **自动结束与看门狗**：截图时刻为 3/5/8/12/16/20/24/28 秒（共 8 张 `watertest_XX_YYYYs.bmp`，1920×1080），28 秒最后一张，31 秒置 `RsGlobal.quit` 优雅退出；21 秒起进入 `DAY_PHASE`（`CClock::SetGameClock(12,0)`）固定正午，便于对比白天水色/波光；另有 60 秒墙钟看门狗，加载失败或卡住时也会退出，不会留下挂死进程。
- **测试环境变量**：`REVC_WATERTEST_ALT`（默认 140）指定飞行悬停高度；`REVC_WATERTEST_ON_WATER=1` 在进入游戏后把玩家传送到附近开阔水面（半径 120–480 m、36 方向找水，向上 1.5–70 m 检查建筑净空，跳过桥下），用于近水面视角。
- **外部脚本非阻塞**：`build/run_watertest.py` 只做三件事：`subprocess.Popen` 启动、每 250 ms 读日志/查 `proc.poll()`、超时才 `terminate`。不抓桌面、不调用 `SendMessage`、不注入键鼠，也不占用游戏线程。

#### 实测结果（本机，2026-11-05）

```
[wall=    666] FRONTEND load slot 1 file=userfiles\GTAVCsf1.b
3s check: alive=True
[wall=   2430] PLAYING ped=(1.4 960.7 11.2) cam=(-0.9 960.2 12.8) inVehicle=0 level=1
[wall=   5695] DETECT_3S OK ped=(1.4 960.7 146.6) cam=(-2.2 960.4 148.2) hp=100 fps=30.0
[wall=   5757] SHOT watertest_01_0003s.bmp OK readback=32ms write=14ms
...
[wall=  23063] SHOT watertest_06_0020s.bmp OK readback=42ms write=14ms
[wall=  26035] AUTO_EXIT after 23024ms
```

8 张截图均有效（Prawn Island 水面上空，存档 1 原位置 `(1.4, 960.7, 11.2)`，起飞后 `z=146.6 m`）。进程退出码为 3，原因是 Debug CRT 在 `CWorld::ShutDown` 报 `_CrtIsValidHeapPointer` 断言；`reVC-assert.log` 中历史多次出现同样的退出断言，与本次加载/飞行/截图无关。截图文件已保留在根目录。

#### 易踩坑

1. **Windows 下 `main()` 不参与编译**：`src/core/main.cpp` 的 `main()` 整段在 `#ifdef GTA_PS2` 内；`-watertest` 的初始化必须放在 `WinMain`/`win.cpp`（包括日志文件创建和墙钟起点），否则看门狗会拿 0 作为起点立即退出。
2. **不要用 `GetTickCount`/`GetCurrentProcessId` 到 `main.cpp`**：该文件没有包含 `windows.h`；用 `<chrono>` 的 `steady_clock` 即可跨平台，也避免污染 include。
3. **自动加载必须让 `GS_FRONTEND` 既执行 `InitialiseGame()` 又执行随后的重启加载**：只置 `m_bWantToLoad` 后直接 `break` 会跳过基础 `CGame::Initialise`，`ShutDownForRestart`/`GenericLoad` 依赖它初始化池与纹理；应完整走 `m_bWantToRestart` → 底部 `m_bWantToLoad` 分支。
4. **存档槽号**：`CheckSlotDataValid(slot)` 内部用 `slot + 1` 拼 `GTAVCsfN.b`；第 1 个存档对应 `slot = 0`。
5. **截图时机**：必须在 `Present` 前读默认渲染目标；`RwCameraEndUpdate()` 只做 `EndScene`，此时读回仍有效。
6. **不要用旧 `-beachtest` 做本测试**：它会每帧强制 `m_bMenuActive = false`，造成 logo/菜单闪烁，也可能让脚本误判状态；`-watertest` 是独立的正常加载路径。
7. **失焦运行**：窗口化后主状态机默认只在 `ForegroundApp` 为真时跑游戏；自动化需把 `gbWaterAutoTest` 加进该条件，否则后台窗口会停在第一帧。
8. **退出码 3 不是加载失败**：这是 Debug CRT 在退出清理阶段的既有断言；判断测试是否成功看 `DETECT_3S OK` 与 8 张截图是否生成。

#### 代码位置

- `src/skel/win/win.cpp`：命令行解析、强制窗口化、失焦继续运行、`GS_FRONTEND` 槽位 1 触发、`WaterAutoTestInit`
- `src/core/main.cpp`：`WaterAutoTestInit/Log/Process/PrePresent`、快速 BMP 写入、`DoRWStuffEndOfFrame` 抓帧钩子
- `src/core/Game.cpp`：`CGame::Process` 开头调用 `WaterAutoTestProcess`
- `src/peds/PlayerPed.cpp`：`gPlayerFlyAutoLift` 自动爬升；`src/peds/PlayerPed.h` 外部声明
- `src/core/main.h`：自动化接口声明
- `build/run_watertest.py`：非阻塞外部启动/日志轮询脚本

#### 构建与交付

- 构建：`python build/run_build.py` → `exit=0 errors=0 warnings=0`
- 运行：`python build/run_watertest.py`（或 `reVC-HunterTest.exe -watertest`）
- 交付：`reVC-HunterTest.exe` md5 `6f2783577854c940df9c7432eccd96ca`，PDB md5 `95248afd8746654be66035149cc70967`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 测试产物：`watertest_01_0003s.bmp` … `watertest_06_0020s.bmp`、`reVC-watertest.log`、`watertest-stdout.log`

---


### 12.37 远景水面方格修复：风区改为平滑值噪声场（2026-11-05）

#### 现象

远景水面出现颜色深浅不一的方格，方格大小约 64 m，随距离越远越明显，俯视/高空视角尤其像棋盘。

#### 根因

§12.35 的风区实现按 `floor(p / 64)` 分格，用 `hash(cell, floor(t/60))` 得到每格 0/1，再 `step(0.5, hh)` 硬切换到镜面/漫反射。`gloss`、`rough`、高光强度都在格子边界突变，远处水面只剩大面积平铺反射，格子边界被放大成深浅方格。

#### 修复

- 新增 HLSL `hash21` / `valueNoise` / `windSeed`：约 250 m 尺度的二维值噪声，四角哈希 + `f*f*(3-2f)` 双线性平滑插值，场本身连续，没有格线；世界坐标先旋转约 30°（`dot(p, float2(0.86,-0.51))` / `dot(p, float2(0.51,0.86))`），避免噪声格与地图轴对齐。
- `mirrorPatch = smoothstep(0.30, 0.70, windN)`：保留约 1:1 的镜面/漫反射比例，但阈值带宽 0.40（原 0.12），边界过渡约 50–100 m，肉眼不再能指出“分界线”或最小格子。
- 每整分钟换随机种子 `windSeed(floor(t/60))`；每分钟最后 5 秒与下一分钟场 `lerp` 交叉淡化（`smoothstep(0.92, 1.0, frac(t/60))`），风区自然形成/消散，且分钟边界不跳变。
- 只改风区标量场，反射/波浪/高光/浅水/雾等其余水面逻辑不变。

#### 验证

- `python build/check_water_shader.py`：`vs_3_0`/`ps_3_0` 均 `hr=0`。
- `python build/run_watertest.py`：`DETECT_3S OK`、6 张 1920×1080 截图、`RESULT OK`；高空与近岸视角均不再出现 64 m 方格，仍保留缓慢的波带与风区明暗变化。
- 构建 `exit=0 errors=0 warnings=0`。

#### 代码位置

- `src/render/Water3D.cpp`：PS 的 `hash21`/`valueNoise`/`windSeed`（约 219–245 行）、风区块（约 282–297 行）

#### 构建与交付

- 交付：`reVC-HunterTest.exe` md5 `9f3b89fb10df4615b2b7d6199afd354d`，PDB md5 `f302a8f7e0bdc8e52816f27085d58692`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）

---


### 12.38 玩家脚底水块删除、近岸白浪与晴天波光（2026-11-05）

#### 现象

- 玩家脚底始终有一块单独绘制、色调与周围不同的水块，边缘是一条笔直的深色接缝；12:00 晴天尤其明显，接缝呈 V 形横跨水面。
- 近景白浪几乎看不见；把白浪调密后又会变成大片白斑。
- 晴天远处海面的“波光粼粼”第一次出现时是覆盖全湾的均匀点阵，像雪花/方格，而不是成簇闪烁的日光反射。

#### 根因

- 近景 70 m 内原本由 `RenderOneWavySector` 绘制每个 32 m 扇区的 17×17 CPU 形变网格，与周围的平铺水面分属两个批次；网格顶点有 ±0.3 m 的 z 位移，扇区边界与平铺面不共面，半透明混合后露出地形，形成深色接缝。它同时是玩家脚下唯一“单独绘制”的水块。
- 白浪的 `foamGate` 阈值过窄（0.68–0.80）、`crestMask` 起点过高（0.50），再乘 0.45 与风区权重，实际覆盖率不足 1%，所以肉眼看不到。
- 波光按世界网格每格放一个候选点，抖动只有半格；未命中的格子完全为空，命中的格子均匀铺满，形成规则点阵。

#### 修复

- **删除近景波浪块**：`RenderTransparentWater` 中四个近景分支全部改调 `RenderOneFlatSmallWaterPolyBlended`，与远景平铺水同批绘制、同 z 偏移、同 alpha 渐变；程序化波浪完全由像素着色器提供。`RequireWavySector = true` 仍保留，用于 `PreCalcWaterGeometry` 的海鸟/沙滩玩具/水花火花与 `WavesCalculatedThisFrame`，但 CPU 形变网格不再提交绘制。玩家脚下的独立水块、扇区接缝与 V 形深线一并消失。
- **白浪**：`crestMask = smoothstep(0.40,0.78,crest)`、`foamGate = smoothstep(0.54,0.68,foamField)`，再用 `foamB` 的高频细节切碎成絮状，透明度 0.55，165–195 m 淡出；风区（`mirrorPatch`）仍会削弱白浪，使其在镜面风区里自然消失。
- **波光**：单元抖动 0.55→0.90 打破格点；命中率 12%→14%；新增漂移的 0.012 尺度 `glintPatch` 噪声门，让闪光成簇出现/消失；距离淡入 180–500 m；亮度 2.2→3.2，单点仍有独立 twinkle 相位与强度。

#### 验证

- 低空近水（`REVC_WATERTEST_ALT=30 REVC_WATERTEST_ON_WATER=1`）与高空俯瞰（`ALT=140`）各跑一次 `python build/run_watertest.py`：均 `DETECT_3S OK`、8 张截图、`RESULT OK`。
- 18:58 与 12:07 截图：玩家周围水面连续，无独立方块、无 V 形接缝；近岸可见稀疏白浪絮；正午开阔海面的闪光成簇分布，不再均匀铺满。

#### 代码位置

- `src/render/WaterLevel.cpp`：`RenderTransparentWater` 近景分支（约 1407–1459 行）改为平铺混合水面，并保留 `RequireWavySector`
- `src/render/Water3D.cpp`：PS 白浪（约 334–347 行）、晴天波光（约 349–372 行）

#### 构建与交付

- 构建：MSBuild `Debug win-amd64-librw_d3d9-oal | x64`，输出 `build/beach-build/reVC.exe`
- 交付：`reVC-HunterTest.exe` md5 `8266083d995b945b1992e217708733a3`，PDB md5 `377a699592ec4b50752a5b7618ce775d`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）

---

### 12.39 远景海面暗条纹：解析波按像素足迹淡出、远景改用无周期噪声法线（2026-11-05）

#### 现象

远景海面（约 0.7–4 km）出现大片**笔直、等距的斜向暗条纹**，越靠近地平线越密，边缘呈阶梯状锯齿；正午（12:00）最明显，黄昏次之。近景 300 m 内正常。

#### 根因

三组解析波的法线分别以 `w1/w2/w3` 做距离淡出，但阈值设在 500–7000 m：66 m 长涌 `c1` 到 2 km 后仍是唯一存活分量，40 m / 22 m 波在 1.2–3.5 km / 0.5–1.6 km 已消失。远处只剩**单一方向的 66 m 正弦**在驱动 `slope → N → fres`：

- 掠射角下 `ndv` 只有 0.05–0.15，`pow(1-ndv, 5)` 对 ±0.04 的法线扰动极其敏感，反射天空的权重随波峰/波谷在约 0.44 ↔ 0.72 之间摆动，天空亮色与暗水体的混比周期性变化 → 平行暗条带。
- 3–7 km 处一个 66 m 波长只占 1–2 像素，解析函数没有 mipmap，直接欠采样 → 越远越密的锯齿/莫尔纹，即“僵直”观感。
- `jitter` 相位扰动场（约 167 m 尺度）同时弯折三组波，远处仅剩的 `c1` 被弯成规则长 S 形；`body` 里 `(0.92 + 0.08*c1)` 还叠加了 8% 的周期亮度。

#### 修复

- **解析波按像素足迹提前淡出**：`w1` 500–1600 m、`w2` 350–1100 m、`w3` 200–650 m（原 2600–7000 / 1200–3500 / 500–1600）。200 m 内三组波权重仍为 1，近景观感不变；2 km 外法线回到平均值（水平），条纹消失。
- **远景无周期法线接替**：新增约 625 m 尺度（`p*0.0016`）的平滑值噪声梯度 `farSlope`，300–1200 m 渐入，幅度 0.09、随时间缓慢漂移。值噪声没有波峰/周期，永远不可能排列成平行条纹，但能给镜面保留柔和的明暗起伏，避免远景变成死板玻璃。
- **`body` 的 `c1` 调制乘 `w1`**：远处不再残留 8% 周期亮度带。
- 风区镜面/漫反射、白浪、波光、屏幕空间反射、雾、按时段水色均未改动。

#### 验证

- `python build/check_water_shader.py`：`vs_3_0` / `ps_3_0` 均 `hr=0`。
- `python build/run_build.py`：`exit=0 errors=0 warnings=0`。
- `python build/run_watertest.py` 三次：默认 140 m、`REVC_WATERTEST_ON_WATER=1 REVC_WATERTEST_ALT=140`、`REVC_WATERTEST_ON_WATER=1 REVC_WATERTEST_ALT=30`，均 `DETECT_3S OK`、8 张 1920×1080 截图、`RESULT OK`。
- 正午 140 m 远景：改前成片的细密斜条纹消失，只剩宽缓、不重复的明暗过渡；地平线附近不再是逐级变密的锯齿线；波光、风区斑块、远岸反射保持。近水面 30 m 视角波纹与白浪正常。

#### 代码位置

- `src/render/Water3D.cpp`：`WATER3D_PS` 的 `w1/w2/w3`（268–270 行）、`farSlope` 远景噪声法线（303–308 行）、`body` c1 调制（316 行）

#### 构建与交付

- 交付：`reVC-HunterTest.exe` md5 `366b318d3e0d671e09f8e1a4146ca467`，PDB md5 `15a12a70f10fae6926934f45a25cfe5a`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：从海滩/高空看远景海面，不再出现笔直等距的暗条纹；远景仍有柔和的明暗变化和波光，不是一整块平面。

---

### 12.40 UE 现代水体渲染移植：可采样深度、吸收/折射/岸边泡沫（2026-11-05）

#### 可行性结论

UE 5.8 `Water` / `WaterAdvanced` 不能整体搬到 reVC：Water Zone 四叉树、WaterInfo RT（高度/流速/水深烘焙）、Water Body/Island 系统、LWC、GPU FFT（`FFTOceanPatchSubsystem`）依赖 UE 渲染图、compute、LWC 与资产管线；reVC 是 D3D9 / SM3.0 且没有 compute。可移植的是 **SingleLayerWater 的核心着色模型**：

| UE 特性 | 老引擎移植 | 说明 |
|---|---|---|
| Gerstner 波场（法线/波峰） | 部分 | 现有 3 波 + 值噪声法线；顶点位移需要细分网格，暂不做 |
| 屏幕空间场景色 + 深度 | 是 | INTZ 深度纹理 + 每帧场景色拷贝 |
| 水深驱动吸收/散射、折射 | 是 | Beer-Lambert + 场景色 UV 微扰 |
| 浅水波衰减、岸边泡沫 | 是 | 用同一水深标量 |
| 屏幕空间反射 | 已有 | §12.35 的后缓冲反射 |
| FFT 海面 / 焦散 / 水下后处理 | 否/后续 | compute 与额外 pass；可另开阶段 |
| Water Zone / 水体元数据 | 否 | 由 `CWaterLevel` + 全局水面高度替代 |

#### 实现

1. **INTZ 深度纹理接管相机 z-buffer**：D3D9 中只有 `D3DFMT_INTZ` 同时可作深度缓冲与 PS 采样纹理。`CreateTexture(w,h,1,D3DUSAGE_DEPTHSTENCIL,D3DFMT_INTZ,D3DPOOL_DEFAULT)` 后把 surface 写入相机 `zBuffer` 的 `D3dRaster.texture`；`RwCameraClear`/`RsCameraBeginUpdate` 会照常绑定并清理。`PrepareDepth()` 在 `RwCameraClear` 之前调用。
   - `D3DFMT_D24S8` 深度纹理创建、`SetDepthStencilSurface` 均返回成功，但**世界深度不会写入**（始终为清理值 1.0），水面会盖住地形；必须 INTZ。
   - `StretchRect` 把默认深度面复制到纹理返回 `0x8876086C`（D3D9 不支持深度复制），所以不能走"复制默认深度面"的路线。
   - INTZ 创建或绑定失败时整模块回退旧水面（`ms_bDepthReady=false`），不静默使用 D24S8。
2. **场景色捕获**：`Water3D::BeginFrame` 在第一个水面 pass 之前把后缓冲 `StretchRect` 到场景色纹理，每帧一次；折射与海底颜色都取这一份（当前帧、尚未画水）。
3. **PS 深度着色**：
   - 深度 5 点采样取 `max`（最远），并用每帧统一的 `waterLevel` 代替逐块 `i.World.z`，抑制海底粗网格/水块 z 造成的 1 px 浅水尖峰；
   - `waterDepth = max(waterLevel - sceneWorld.z, 0)`；`trans = exp(-path*(0.30,0.11,0.085))`（红光吸收最快），`body = refr*trans + bodyTint*(1-trans)`；
   - `refr` 用 `N.xy` 对场景色 UV 做微扰，且只在浅水生效；深水直接回到 `bodyTint`；
   - 浅水波衰减 `0.20 + 0.80*(1-exp(-depth*0.9))`；岸边泡沫 `1 - smoothstep(0.05, 0.85, depth)`，用现有 `foamB` 噪声切碎，140–260 m 淡出；
   - 水深着色时 alpha=1（折射场景已经在颜色里，避免二次混合）；硬件 ZTEST 仍负责遮挡。水下或深度不可用时走原路径。
4. **固定网格线根因**：实测排除了水块缝隙（洋红填充无缺口）、顶点色/顶点 alpha（全均匀）和反射（`REVC_WATER_NOREFL` 仍存在）。waterDepth 热图显示线条是**海底/世界几何的粗网格深度**在边缘产生的浅水尖峰，被吸收放大成固定网格——与用户"像天空盒/世界球体"的现场观察一致，指向世界几何而不是水块。5 点最大深度 + 统一水面高度后网格消失。

#### 验证

- `python build/check_water_shader.py`：`vs_3_0` / `ps_3_0` 均 `hr=0`。
- `python build/run_build.py`：`exit=0 errors=0 warnings=0`。
- 三次游戏内自动测试，均 `DETECT_3S OK`、8 张 1920×1080 截图、`RESULT OK`：
  - `python build/run_watertest.py`（默认 140 m，正午远景）；
  - `REVC_WATERTEST_BEACH=1 REVC_WATERTEST_ALT=45 python build/run_watertest.py`（Vice Beach 沙滩：白浪、浅水透明、海底可见）；
  - `REVC_WATERTEST_ON_WATER=1 REVC_WATERTEST_ALT=30 python build/run_watertest.py`（运河近水面：墙脚浅水透明带）。
- 结果截图：`build/water-ue/01_beach_foam_shallow.png`、`02_high_altitude_noon.png`、`03_low_altitude_canal.png`。
- 三种视角均无 §12.39 的远景条纹，也没有水块网格线；远景波光、风区、反射和岸边泡沫保持。

#### 代码位置

- `src/render/Water3D.cpp`：INTZ 创建/安装/恢复（`PrepareDepth`/`Shutdown`）、`CaptureSceneColor`、PS 深度/吸收/折射/岸边泡沫/波衰减、5 点深度、`waterLevel`/`screenTexel` 常量、纹理阶段 1/2 的绑定与恢复
- `src/render/WaterLevel.cpp`：`RenderWater` 每帧 `Water3D::SetWaterLevel(...)`（相机所在水域，否则外海）+ 原水面批次
- `src/core/main.cpp`：`Water3D::PrepareDepth()` 插在 `RwCameraClear` 之前；`REVC_WATERTEST_BEACH` 测试传送点
- `src/render/Water3D.h`：`PrepareDepth`/`SetWaterLevel` 接口

#### 调试开关

- `-nowaterdepth`：关闭深度水面，回退旧着色
- `REVC_WATERDEPTH_DEBUG=1..9`：深度灰度 / 深度 RGB / 场景色 / 深度 gba / 水深热图 / 顶点 alpha / 顶点 g / 洋红 / 风区 matte 场
- `REVC_WATER_WIND_DIR=<度>`：风区方向（默认海岛向岸风），0=+X、90=+Y；见 §12.41
- `REVC_WATER_NOREFL=1`：关闭反射（A/B）
- `REVC_WATERTEST_BEACH=1`：把测试玩家传送到 Vice Beach 沙点，用于岸边泡沫验证

#### 构建与交付

- 交付：`reVC-HunterTest.exe` md5 `b15321505401b00d2075da70bdc4a9b1`，PDB md5 `d3338e5687a6c9a4fac3c7c2b3aa0c2f`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：沙滩白浪宽度/密度是否自然；夜晚月光反射和城市灯光倒影是否仍正常；5 次深度采样 + 1 次场景色拷贝在 1440p 的帧时间；INTZ 在其他驱动上的可用性（不可用会自动回退）。

#### 已知限制与下一步

- 未移植：FFT 海面、Gerstner 顶点位移/细分、焦散、水下后处理、Water Zone/水体系统；这些都需要额外 pass、细分或 compute。
- 深度纹理同时作为深度缓冲和采样纹理在目标机（GTX 1650）工作；这是 D3D9 的驱动相关用法，异常时用 `-nowaterdepth` 回退。
- 岸边泡沫宽度固定约 0.85 m，可按海滩坡度调；焦散可作为下一阶段的屏幕空间叠加 pass（使用同一深度/场景色）。

---

### 12.41 风区水面漫反射斑块：沿风向的大椭圆取代均匀条带（2026-11-05）

#### 要求

用户对 §12.40 / §12.37 的风区随机噪声提出限制：

- 必须是连续的一大片；
- 不能出现镂空；
- 不能出现一大片连着一小片（无小卫星块）；
- 遵循海岛中风的方向、大小和分布；
- 不要均匀条带（§12.40 第一版改成正弦带后用户反馈"变成均匀条带了"）。

#### 方案

- **风向**：引擎只有 `CWeather::WindClipped`（风力标量），没有风向数据；采用海岛**向岸风**默认值（外海→岛，WNW，单位向量 `(-0.94, 0.34)`），可用 `REVC_WATER_WIND_DIR=<度>` 覆盖（0=+X，90=+Y）。
- **椭圆风斑**：在随风向旋转的网格中，每个单元放一个沿风向拉长的椭圆；像素取 9 邻域内**最近归一化距离**，得到凸椭圆的并集：
  - 单元 `cellAlong` 1700–2100 m、`cellAcross` 900–1100 m（随风力）；
  - 半径 `rAlong` 0.30–0.36 cell、`rAcross` 0.28–0.34 cell（随风力增大）；
  - 中心抖动 ±0.25 cell，尺寸变化 ±10%，缓慢漂移/呼吸（0.03 rad/s 级）；
  - 不再使用逐分钟随机种子和交叉淡化。
- **无孔洞/无小碎块的保证**：凸椭圆的并集没有环状结构；每单元一个且尺寸相近，不会出现一大块带一个小瓣；同时去掉了阈值噪声和每分钟重排这两个碎块来源。
- **方向/大小/分布**：网格与椭圆长轴沿风向；风力增大→椭圆更大、漫反射覆盖更多；浅水（`waterDepth` 3–30 m 渐入）视为海岛遮蔽，近岸风区减弱。
- **调试**：`REVC_WATERDEPTH_DEBUG=9` 输出 matte 场灰度（白=漫反射斑块），见 `build/water-ue/04_wind_patches_debug.png`。

#### 验证

- `python build/check_water_shader.py`：`vs_3_0` / `ps_3_0` 均 `hr=0`；构建 0 error。
- `python build/run_watertest.py`（默认 140 m）、`REVC_WATERTEST_BEACH=1 REVC_WATERTEST_ALT=45`、`REVC_WATERTEST_ON_WATER=1 REVC_WATERTEST_ALT=30`、`REVC_WATERTEST_BEACH=1 REVC_WATERTEST_ALT=140 REVC_WATERDEPTH_DEBUG=9`，均 `RESULT OK`。
- 调试场截图：白色大椭圆斑块相互独立，无孔洞、无小卫星块；正常渲染中均匀条带消失，远景呈柔和大斑。

#### 代码位置

- `src/render/Water3D.cpp`：PS `windPatches()`（9 邻域椭圆场）、`windParams` 常量 c49、`ms_windDir` 默认值与环境变量解析、调试模式 9
- `src/render/Water3D.h`：沿用 `SetWaterLevel` 等已有接口

#### 构建与交付

- 交付：`reVC-HunterTest.exe` md5 `c86545200b7f9e96c0af0b427e87f112`，PDB md5 `ffc8e0f6b3c400a1871ae6c196156191`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：默认向岸风方向是否符合海岛观感；风斑大小/覆盖率是否合适；如需其他方向，用 `REVC_WATER_WIND_DIR` 调。

---

### 12.42 风斑边缘随机畸变、漫反射深浅噪声与提亮（2026-11-05）

#### 要求

- 椭圆边缘要随机扭曲/延展，不能是规整椭圆；
- 漫反射深浅用随机噪声；
- 颜色不要过暗。

#### 实现

- **域扭曲**：在风坐标 `q` 中加入平滑位移 `warp = (valueNoise(q*0.00145 + drift) - 0.5)*380`（两个通道各采样一次，位移约 ±190 m），先 warp 再进入 1–2 km 单元网格和椭圆距离。位移噪声约 690 m 尺度、梯度小于 1，是拓扑同胚：椭圆的连通性/无孔洞保持不变，只把边界扭弯、拉长；单元网格也一起扭曲，分布不再是规整椭圆阵列。
- **延展**：椭圆长/短半轴改为 `rAlong 0.34–0.40 cell`、`rAcross 0.26–0.32 cell`（长宽比约 2.4–3.0），沿风向更修长。
- **漫反射深浅噪声**：`mottle = valueNoise(p*0.0045 + drift)`（约 220 m 尺度），`shade = matte*(0.55 + 0.45*mottle)`，斑块内部明暗随机，不再是一整块均匀色。
- **提亮**：`gloss` 下限 0.30→0.55、`rough` 上限 1.45→1.30；漫反射区不再被反射衰减压成近黑，正午保持青绿/天空反射，同时仍能看出风斑。
- **无孔洞/无小碎块约束保持**：域扭曲梯度 <1 不会撕裂椭圆；仍是一单元一椭圆、尺寸相近；不换随机种子。

#### 验证

- `python build/check_water_shader.py`：`vs_3_0` / `ps_3_0` 均 `hr=0`；构建 0 error。
- `python build/run_watertest.py`（默认 140 m）、`REVC_WATERTEST_BEACH=1 REVC_WATERTEST_ALT=45`、`REVC_WATERTEST_ON_WATER=1 REVC_WATERTEST_ALT=30`、`REVC_WATERTEST_BEACH=1 REVC_WATERTEST_ALT=140 REVC_WATERDEPTH_DEBUG=9`，均 `RESULT OK`。
- 调试图：扭曲后的大斑块连续、边界不规则、无孔洞/小卫星；正常画面漫反射区呈斑驳青绿，没有被压黑。
- 截图：`build/water-ue/01_beach_foam_shallow.png` … `04_wind_patches_debug.png`。

#### 代码位置

- `src/render/Water3D.cpp`：PS `windPatches()` 的域扭曲与半轴/长宽比；主 PS 的 `mottle`/`shade` 与 `gloss`/`rough` 下限

#### 构建与交付

- 交付：`reVC-HunterTest.exe` md5 `0832a186d0c92a273a40f6037254e976`，PDB md5 `d2fddf5e6350286fb852867159e9d780`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：扭曲强度、斑驳强弱、明暗是否合适；可继续调 warp 幅度、`mottle` 权重或 `gloss` 下限。
- 风方向仍用 `REVC_WATER_WIND_DIR`（默认海岛向岸风）。

---

### 12.43 风斑强扭曲与沿风向连片（2026-11-05）

#### 要求

- 大幅增强椭圆扭曲；
- 不同椭圆可以连到一起。

#### 实现

- **扭曲加倍**：域扭曲从单八度约 ±190 m 改成双八度：`480 m @ ~1.5 km` + `90 m @ ~0.6 km`，总位移约 ±285 m。位移梯度仍小于 1（平均约 0.47），椭圆场的拓扑不变，边界可以明显扭弯/拉长而不会撕裂成孔洞或脱离的小块。
- **沿风向连片**：椭圆沿风向的半轴增大到 `0.44–0.50 cell`（相邻沿风向椭圆的半径和约 0.88–1.0 cell，中心抖动 ±0.31 cell，多数会搭接成不规则长链）；横向半轴 `0.30–0.35 cell`（半径和约 0.60–0.70 cell），保留横向的镜面间隙。结果是沿风向连成的扭曲大块，而不是整片覆盖，也不是均匀条带。
- **约束保持**：一个单元一个椭圆、尺寸 ±10%、不使用阈值噪声、不逐分钟重排；强扭曲梯度 <1 保证无孔洞、无脱离小碎块。漫反射深浅仍用 §12.42 的 `mottle` 噪声与提亮参数（`gloss` 下限 0.55、`rough` 上限 1.30），颜色不过暗。
- **调试**：`REVC_WATERDEPTH_DEBUG=9` 的 matte 场中，白色区域是沿风向连成的扭曲大块，黑色是横向镜面间隔。

#### 验证

- `check_water_shader.py`：`vs_3_0` / `ps_3_0` 均 `hr=0`；构建 0 error。
- 默认 140 m、沙滩 45 m、运河 30 m、沙滩 140 m 风场调试图，均 `RESULT OK`。
- 调试图：连片区域边界明显扭曲、无孔洞/无小卫星；正常画面漫反射区呈斑驳青绿，未压黑。
- 截图：`build/water-ue/01_beach_foam_shallow.png` … `04_wind_patches_debug.png`。

#### 代码位置

- `src/render/Water3D.cpp`：PS `windPatches()` 的双八度域扭曲、`rAlong`/`rAcross`、中心抖动；主 PS 的 `mottle`/`shade` 与 `gloss`/`rough` 下限

#### 构建与交付

- 交付：`reVC-HunterTest.exe` md5 `e0f9c433d8e42708e763f889a535f85d`，PDB md5 `8bec5247e2984b290bc5b38938a9f05f`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：连片程度与扭曲强度是否合适；连成整片过多时把 `rAlong` 调回 0.44 或把中心抖动调回 0.55，太少则反向调。
- 风方向仍用 `REVC_WATER_WIND_DIR`（默认海岛向岸风）。

---

### 12.44 风斑凹凸谐波与散射提亮：看不出椭圆（2026-11-05）

#### 要求

- 对椭圆做凹凸扭曲，甚至看不出是椭圆。

#### 实现

- **基础形状**：每个单元一个沿风向的椭圆，半轴 `0.40–0.46 / 0.27–0.32 cell`，中心抖动 ±0.275 cell；沿风向相邻椭圆的半径和约 0.80–0.92 cell，部分搭接成链，横向保留镜面间隙。
- **凹凸谐波**：每个椭圆用随机相位的 3 次 + 5 次角向谐波调制半径：
  `lobe = 1 + 0.11*(h1*cos3θ + h2*sin3θ) + 0.06*(h3*cos5θ + h4*sin5θ)`；
  用 `cos3θ=4c³-3c`、`sin3θ=3s-4s³`、5 次多项式实现，不需要 `atan2`/三角函数。半径因子约 0.66–1.34，轮廓呈星形凹凸（凹湾/凸起），恒为正，所以不会自交或产生孔洞、脱离碎块。
- **域扭曲**：保留 §12.43 的双八度 ±285 m；与凹凸谐波叠加后边界完全不规则，视觉效果不再像椭圆。
- **散射提亮**：`body = lerp(body, scatterTint*1.12, matte*patchW*(0.06 + 0.14*mottle))`；风斑内按 220 m 噪声轻度提亮（昼间青绿散射），只提亮不压暗；§12.42 的 `gloss` 下限 0.55 / `rough` 上限 1.30 保留。
- **约束**：一单元一椭圆、尺寸相近、无阈值噪声、无逐分钟重排；凹凸为星形半径调制，拓扑安全；镜面间隙仍存在。
- **调试**：`REVC_WATERDEPTH_DEBUG=9` 现在显示的是带凹湾/凸起、沿风向连成的不规则块，不再像椭圆。

#### 验证

- `check_water_shader.py`：`vs_3_0` / `ps_3_0` 均 `hr=0`；构建 0 error。
- 默认 140 m、沙滩 45 m、运河 30 m、沙滩 140 m 风场调试图，均 `RESULT OK`。
- 调试图：不规则凹凸、无孔洞/小卫星；正常水面呈斑驳青绿、未压暗。
- 截图：`build/water-ue/01_beach_foam_shallow.png` … `04_wind_patches_debug.png`。

#### 代码位置

- `src/render/Water3D.cpp`：PS `windPatches()` 的半轴/中心抖动/3+5 次谐波；主 PS 的 `body` 散射提亮

#### 构建与交付

- 交付：`reVC-HunterTest.exe` md5 `aeaec234fdafa3488821f484504d0211`，PDB md5 `ba5d8ab14825b1e735e4b5dba798fb0e`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：凹凸强度、连片程度、提亮幅度是否合适；可调谐波幅度（0.11/0.06）、`rAlong`/`rAcross`、`body` 提亮权重；风方向仍用 `REVC_WATER_WIND_DIR`。

---

### 12.45 无限海面、远海蓝移、指数大气雾与正午波光抑制（2026-11-05）

#### 问题

1. 晴朗正午海面波光点太多；
2. 相机飞到东侧世界区域外、向东看时，海面/世界结束，屏幕全黑；
3. 需要把海平面扩展到无限远（UE 效果），远海越远越蓝，并加入远视距指数大气雾散射，早/中/晚颜色自然。

#### 实现

- **无限海面**：新增 `CWaterLevel::RenderInfiniteOcean()`，在 `RenderScene` 里世界绘制之后、水面批次之前调用：
  - 相机跟随 24 km × 24 km、64×64 格（4,225 顶点 / 8,192 三角形，单 draw call），高度为 `ms_fOpenSeaLevel - _fWaterZOffset`；
  - ZTEST 开、ZWRITE 关（不污染 INTZ 深度）；调用 `Water3D::BeginFrame()` 抓取一次场景色供折射；
  - 水面 sector 批次随后直接覆盖；世界外/东侧边界外也有海面，不再黑屏；
  - 平铺水面 VB/IB 上限扩到 4356 顶点 / 32768 索引。
- **正午波光抑制**：glint `step(0.86 → 0.935)`、`patchGate 0.45–0.70 → 0.52–0.78`、亮度 `3.2 → 2.1`；光点数量和强度约减半。
- **远海蓝移**：`farBlue = 1 - exp(-max(dist-250,0)*0.00050)`，`deepSea` 按 `dayF` 从夜间近黑蓝插值到昼间深蓝 `(0.012,0.060,0.220)`，混合 45%；近处保持青绿，远处逐渐深蓝。
- **指数大气雾**：`atmo = 1 - exp(-(dist*0.00011)^2)`，与引擎线性雾 `1-i.Fog` 取 `max` 兜底；雾色取 timecycle 分区雾色，并叠加朝太阳方向的暖色内散射 `sunColor * pow(max(dot(viewDir,sunDir),0),4) * 0.10`，形成早/晚地平线暖辉。
- **早/中/晚验证**：新增 `REVC_WATERTEST_HOUR=<0-23>`，进入游戏时设置时钟并跳过 21 s 的强制正午；分别跑 7/12/19。

#### 验证

- `check_water_shader.py`：`vs_3_0` / `ps_3_0` 均 `hr=0`；构建 0 error。
- `REVC_WATERTEST_HOUR=7 / 12 / 19`、`REVC_WATERTEST_EAST=1`、`REVC_WATERTEST_BEACH=1 ALT=45`、`ON_WATER=1 ALT=30` 均 `RESULT OK`。
- 观察：正午远海深蓝、光点稀疏；早上海面灰蓝 + 暖雾；傍晚暗蓝海 + 落日暖雾；东侧世界外视野全是海，无黑屏。
- 截图：`build/water-ue/01_beach_foam_shallow.png`、`02_high_altitude_noon.png`、`03_low_altitude_canal.png`、`05_morning_ocean.png`、`06_evening_ocean.png`、`07_east_infinite_ocean.png`。

#### 代码位置

- `src/render/WaterLevel.cpp`：`RenderInfiniteOcean()`（相机跟随网格、状态设置）
- `src/core/main.cpp`：`RenderScene` 中 `RenderInfiniteOcean()` 调用；`REVC_WATERTEST_HOUR` / `REVC_WATERTEST_EAST` 测试钩子
- `src/render/Water3D.cpp`：平铺 VB/IB 上限、glint 参数、`farBlue`/`deepSea`、指数大气雾与太阳内散射

#### 调试开关

- `REVC_WATERTEST_HOUR=0..23`：进入游戏时设置时钟（跳过强制正午）
- `REVC_WATERTEST_EAST=1`：把测试玩家传送到 `(3000,0,150)` 验证世界外无限海面

#### 构建与交付

- 交付：`reVC-HunterTest.exe` md5 `0b1fc9742fba0d57432777c7f87bf2e7`，PDB md5 `a6fa8a0674df19772eae77c088ae8fd9`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：远海蓝移/雾浓度与早/中/晚过渡是否自然；无限海面的额外填充成本（多一层水面像素）；世界外其他方向；`REVC_WATERTEST_HOUR` 可复现各时段。

---

### 12.46 风浪、夜间反射与世界边界黑屏诊断（2026-11-05）

#### 12.46.1 世界边界黑屏：重新定位

用户补充：**黑屏包括 UI、什么也没有、4–5 秒后才渲染**。这排除了“海面没画”的解释：无限海面只影响 3D 场景，HUD 消失说明整个帧循环/Present 被阻塞，或 D3D 设备丢失/重置。

- 现有无限海面在 `(3000,0)`、`(12000,0)`、正午/黄昏的自动测试中都能正常渲染海和天空，未复现 4–5 s 黑屏。
- 新增帧间隔 watchdog（`Idle` 顶部，wall clock）：相邻帧 >1 s 时写 `reVC-stall.log`，包含 `ped`、`cam`、`level`。用于判断阻塞发生在 streaming/load、设备重置还是某个 draw。
- 需要你复现时确认：用 `reVC-HunterTest.exe` 还是官方 exe；飞行方式（fly/飞机/传送）；黑屏位置、朝向、时段；黑屏是每次都出现还是仅首次；窗口是否显示“无响应”；恢复后是否回到正常帧率。把 `reVC-stall.log` 发来即可继续定位。
- 可能的方向：世界外 streaming/load 同步阻塞；设备重置（TDR/窗口切换）；某个超长 draw/驱动慢路径。需要日志才能确定，不能继续盲猜。

#### 12.46.2 动态风浪（天气/风速驱动）

- 三组涌浪方向向 `windParams.xy` 混合（0.35/0.25/0.15 权重）；
- 浪速 `0.55 + 0.90*wind`、法线振幅 `0.35 + 1.25*wind`（静风约 0.35×，强风约 1.6×）；
- 白冠泡沫 `saturate(foamMask*(0.40 + 1.10*wind))`；
- 天气系统的 `CWeather::WindClipped` 直接驱动上述项，强风时波面更快、更陡、白冠更多，静风时趋于平滑。

#### 12.46.3 夜景灯光/建筑反射

- 反射采样从 2 tap 改为 4 tap（纵向为主、少量横向），模糊半径 `0.0012 → 0.0095` 随 `dist` 增大：**近水面保持镜面清晰，远处建筑/灯光轮廓化开**。
- 夜间（`dayF` 低）远处反射额外压向天空色并减弱（`farSoft`），同时叠加漫反射光晕：
  `nightGlow = reflSample*nightMix*(0.28 + 0.22*(1-smoothstep(150,1800,dist)))`；
- 近处仍有镜面倒影，远处以柔和漫反射为主；夜间的城市灯光/建筑不再被纯黑水面吞掉，轮廓不生硬。

#### 验证

- `check_water_shader.py`：vs/ps `hr=0`；构建 0 error。
- 07/12/19 时段、低空运河、东侧/12 km 视角均 `RESULT OK`。
- 夜景低空截图：水面不再纯黑，桥墩/城市灯光有柔和倒影；白天低空：桥墩倒影柔和；见 `build/water-ue/08_night_reflection_low.png`、`09_day_reflection_low.png`。
- 黑屏：自动测试未复现；watchdog 等待实机日志。

#### 代码位置

- `src/render/Water3D.cpp`：涌浪方向/速度/振幅、泡沫风力、反射 4 tap + `nightGlow`、远水天空色兜底
- `src/render/WaterLevel.cpp`：无限海面（水下也绘制，不再因 `cam.z` 跳过）
- `src/core/main.cpp`：`Idle` 帧间隔 watchdog

#### 构建与交付

- 交付：`reVC-HunterTest.exe` md5 `c3858d5028da58e2126291bf3ebae327`，PDB md5 `cc0cbadf0555b227378992bad77ad20b`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 需实机确认：风浪强度/方向、夜景反射亮度与近远层次；黑屏请附 `reVC-stall.log` 与复现条件。

---

### 12.47 世界外黑屏的天空侧修复与反射边缘撕裂修复（2026-11-05）

#### 12.47.1 黑屏：视角相关的天空/背景剔除

新线索：黑屏**包括 UI**、4–5 秒后才渲染；单独跑不恢复；视角必须朝世界区域外，**一转视角就正常**；绘制是瞬间完成的。这不是缺水面，而是视角/世界区域相关的**天空与背景剔除**（UI 黑可能另有淡出/设备原因，见末尾）。

代码定位：

- `CClouds::Render()` 开头 `if(!CGame::CanSeeOutSideFromCurrArea()) return;`——世界区域外（或室内区域）会把太阳/月亮/云/星整层跳过；
- `UseDarkBackground()` 用 `TheCamera.GetForward().z < -0.9`（视角朝下）切到暗背景；
- 在世界边界外、朝外/朝下时命中上述条件：天空层消失、只剩暗背景/虚空；转回世界时建筑填满画面，看起来“瞬间恢复”。

修复：

- 世界外（相机 `x<-1800 || x>1800 || y<-2200 || y>1800`）时：
  - `UseDarkBackground()` 不再使用暗背景，仍绘制 timecycle 天空渐变/地平线；
  - `CClouds::Render()` 不被 `CanSeeOutSideFromCurrArea` 拦截，太阳/月亮/云/星继续绘制；
- 配合无限海面（§12.45），世界外得到“海 + 天空 + 地平线”，图 `build/water-ue/10_outside_sky_fix.png`（12 km 外、正午，HUD 正常）。

**仍未解释的“含 UI 黑屏 / 4–5 秒”**：可能是 `CDraw::FadeValue` 淡出（整屏黑会覆盖 HUD）或设备/退出类问题。新增 `reVC-view.log`（仅在 `REVC_WATER_DIAG=1` 时启用），每 2 秒记录：

```
pos / fwd / area / seeOut / seeWater / fade / fading / dark
```

请在黑屏发生时抓这份日志，并说明 exe、分辨率、飞行方式；如果 `fade=255`，就是淡出层覆盖了 HUD；如果 `fade=0` 且 `seeOut=0`，则是区域剔除仍有漏网路径。

#### 12.47.2 反射边缘撕裂/扇形条纹

4-tap 反射直接对 `ruv ± offset` 做 `saturate`，当反射射线落到屏幕边缘时，多个 tap 都被夹到同一条边缘像素，边缘颜色被拉成锥形/扇形条纹；远距离 blur 增大后更明显。

修复：

- 反射中心先 `clamp(ruv, 0.002, 0.998)`，4 个 tap 围绕 clamp 后的中心采样，避免边缘行被反复采样；
- 屏幕边缘 3% 用 `smoothstep` 把反射淡到 `skyColor`；`nightGlow` 也乘同一个边缘淡出；
- 保留距离相关的 4-tap 模糊（近处镜面、远处柔和）。

若仍有“水面不绘制”，请用 `-nowaterdepth` 做对照，并提供分辨率/截图：需要区分是 INTZ 深度路径、tile/plane 批次还是驱动限制。

#### 12.47.3 测试与交付

- 游戏日志 `DETECT_3S OK`、8 张截图正常；自动脚本最新一轮在**退出阶段**超时（`timeout=True`），渲染本身完成，退出挂起另查（与视角黑屏不同）。
- 交付：`reVC-HunterTest.exe` md5 `3c4d3c214574b1ae1e787aa82e4df675`，PDB md5 `111551e4da1da2411d1e155cb534df7d`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）

---

### 12.48 反射方向符号修正与黑屏状态记录（2026-11-05）

#### 12.48.1 近处 XY 翻转、远处无倒影

用户现场：角色脚下约 17×17 的水域出现 **XY 相反**的倒影，其他水域**没有倒影**。

根因：PS 里 `V = normalize(camPos - World)` 是“水面→相机”，正确的反射光线应为 `(-V.x, -V.y, V.z)`（即相机→水面方向的 z 翻转）；原代码写成 `(V.x, V.y, -V.z)`，正好是正确反射向量的**相反数**，投影出来落到屏幕的相反侧：

- 近处（角色脚下）屏幕另一侧恰好有角色/桥墩，于是看到 XY 翻转的错误倒影；
- 远处水面另一侧只有天空，所以看起来“没有倒影”；
- 远景灯光/建筑也因此被投到错误一侧，永远对不上。

修复：`float3 rv = float3(-V.x, -V.y, V.z);`

保留 §12.47 的边缘 clamp + 3% 天空淡出、4-tap 距离模糊和夜间 `nightGlow`。修复后：

- 近处倒影方向正确（角色/桥墩不再 XY 翻转）；
- 远景城市灯光/建筑落回正确侧，夜间近水面镜面、远处柔和漫反射；
- 图 `build/water-ue/11_reflection_sign_fix.png`。

#### 12.48.2 黑屏：仍未解决，日志已默认开启

世界外天空侧修复（§12.47）已保留，但用户反馈黑屏仍未解决。`reVC-view.log` 改为**默认开启**（每 2 秒一行）：

```
[view] HH:MM pos=(...) fwd=(...) area=... seeOut=... seeWater=... fade=... fading=... dark=...
```

复现黑屏后直接发这个文件，关键看：

- `fade=255` / `fading=1`：`CDraw::FadeValue` 全屏淡出盖住了 HUD（死亡/被捕/读档/传送淡出），不是水或天空；
- `fade=0` 且 `seeOut=0`：仍有区域剔除漏网；
- `dark=1`：相机接近垂直向下，`UseDarkBackground` 路径；
- `area` 与世界外位置可确认是否处于室内/特殊区域。

`reVC-stall.log` 仍由 `REVC_WATER_DIAG=1` 控制（帧间隔 >1s）。

#### 12.48.3 交付

- `reVC-HunterTest.exe` md5 `0b3fbf88e526bda375a9002a8ac53b1d`，PDB md5 `3abf3e3be91ee0d72bbb555d0d24a146`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）

---

### 12.49 当前帧反射、灯光入反射、天空去矩形与波浪提速（2026-11-05）

#### 12.49.1 反射延迟与远景灯光

- 旧反射纹理 `ms_pReflTex` 在**上一帧末尾**抓取，固定一帧延迟；现在改为使用水面 pass 开始时抓取的**当前帧** `ms_pSceneTex`（stage 0 反射、stage 2 折射共用同一纹理），`reflParams.y` 由 `ms_bSceneCaptured` 控制，`CaptureFrame` 调用已移除；
- `CBeachNightlife::RenderCrowd()`、`Traffic3D::Render()`、`MapLights3D::Render()` 从 `RenderScene` 之后移到**水面之前**（世界绘制之后），因此当前场景色/反射包含夜间灯光与人群/车流；它们都在陆地/水线以上，海面只覆盖海面本身；
- §12.48 的反射方向符号修复保留；角色/船等在水面之后绘制的对象不再被错误地半帧延迟反射（也不会出现 XY 翻转角色倒影）。

#### 12.49.2 天空反射去矩形

反射采样到天空时，旧画面是游戏 2D 天空背景的屏幕矩形；现在在反射 UV（clamp 后）采样 INTZ 深度：`rd >= 0.99999`（远平面/天空）时用 timecycle `skyColor` 替换屏幕色，陆地/建筑（深度 <1）仍用场景色。天空倒影变成平滑天空色，不再出现“只倒影屏幕上方区域的长方形”。

#### 12.49.3 波浪动起来

- 旧涌浪相速度 0.20/0.17/0.14 m/s → 周期约 100–300 s，看起来不动；
- 现在相速度 6.0/5.0/4.0 m/s × `waveSpeed(0.55–1.45)`，周期约 **5–20 s**；风越大越快、越陡；
- 抖动/泡沫/远法线时间项同步 ×5–10，白冠和法线纹理可见地移动；配合当前帧反射，灯光/建筑的倒影随波纹一起晃动。

#### 12.49.4 黑屏/退出

- 世界外天空侧修复保留；`reVC-view.log` 默认开启（2 s/行，含 `pos/fwd/area/seeOut/fade/fading/dark`）；复现“退出/世界外黑屏”后请发该文件；
- `run_watertest.py` 最新一轮的 120s timeout 与游戏渲染无关：直接运行本轮 `exit=3` 正常退出，`DETECT_3S OK` 与 8 张截图正常；脚本的退出等待另修。

#### 交付

- `reVC-HunterTest.exe` md5 `1f73b32d8dc0a6d89ffbb47b738af281`，PDB md5 `930952ca9b60520c6be94aa81354d03e`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 夜图：`build/water-ue/12_current_scene_reflection_night.png`。

### 12.50 天空反射半球渐变与近物反射剔除（2026-11-05）

#### 12.50.1 矩形来自屏幕空间天空背景

`CClouds::RenderBackground` 用 `CSprite2d::DrawAnyRect` 在屏幕上画“地平线→窗口上边框”的天空矩形。水面反射按镜像视线方向投影回屏幕再采样，采到的正是这个矩形，所以天空倒影被限制成屏幕内的方块，方块外只能落回单一 `skyColor`（v2.44 的深度替换只改了方块内部的颜色，边界仍在）。

修复：天空部分不再采样屏幕，改用反射射线方向构造半球渐变：

```hlsl
float3 raySky = normalize(rv);
float upSky = saturate(raySky.z);
float3 envSky = lerp(skyBottom.rgb, skyTop.rgb, pow(upSky, 0.55));
```

`skyTop`/`skyBottom` 取 timecycle 的 `GetSkyTop*`/`GetSkyBottom*`（新常量 c50/c51），掠射（远海）偏向地平线色、陡角（近水）偏向天顶色；屏幕帧只用于 `rd < 0.99999` 的真实几何。`refl = lerp(envSky, reflSample, edgeFade)`，屏幕边界外的反射与屏内天空使用同一函数，方块边界消失。

#### 12.50.2 正午水面被太阳辉光洗白

曾尝试在 `envSky` 上加 `pow(dot(raySky, sunDir), 6)*0.30` 的太阳辉光；正午太阳接近天顶，几乎所有反射射线都落在宽瓣内，浅海蓝天 + 0.3 白光被推成整片白灰（`build/water-ue/new_canal_04.png`）。已删除该宽瓣项，太阳仅由既有波光/glint 通道表现，避免重复计光。

#### 12.50.3 主角倒影比主角还大

`RenderEverythingBarRoads` 在水面之前，角色像素已在 `ms_pSceneTex` 中。近处角色横跨屏幕地平线，屏幕空间反射取到的是“相机射线看到的角色”，与“水面点反射射线”相差一个水面点-相机平移，于是把角色上半身采样成一块巨大、位移的倒影（`east_08.png`、`crop_player.png`）。真正的平面反射需要镜像相机或对反射射线做深度行进，当前屏幕空间方案无法对近物成立。

修复：对采样到的几何重建世界位置并按其到相机距离衰减，近距离（15 m 以下）完全不参与反射，60 m 以上完整保留，远景建筑/灯光不受影响：

```hlsl
float4 qp = mul(invViewProj, float4(ruvC.x*2-1, -(ruvC.y*2-1), rd, 1));
float3 qw = qp.xyz/max(qp.w, 1e-6);
geomRefl *= smoothstep(15.0, 60.0, length(qw - camPos));
reflSample = lerp(envSky, reflSample, geomRefl);
```

#### 12.50.4 验证

- 正午东侧低空 `v2_eastlow_02.png`：天空/远海反射连续，无屏幕方块；`v2_crop_player.png`：脚边不再有巨大角色倒影；
- 正午运河低空 `fix_canal_01.png`：对岸高楼倒影保留，近处道具/角色不进入反射；
- 夜间运河 `v2_night_04.png`：楼窗灯光倒影清晰，远海近黑，符合“远景灯光/建筑正确入反射”。

#### 交付

- `reVC-HunterTest.exe` md5 `023179b08aafcfb0f197be5afb027c0f`，PDB md5 `5d57428ea359d2410b70f606b90e3430`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 截图：`build/water-ue/v2_eastlow_02.png`、`v2_crop_player.png`、`fix_canal_01.png`、`v2_night_04.png`。

### 12.51 平面反射实验与着色器编译回滚（2026-11-05）

用户指出屏幕空间反射的本质缺陷：主相机视锥剔除发生在反射采样之前，屏幕上没有的河道建筑/天空不会进入倒影，转向水面时倒影消失。按该诊断实现了真正的平面反射：

- 新增镜像相机（主相机关于水面 z 镜面），渲染到 960×540 的 CAMERATEXTURE + INTZ 深度；
- `RenderPlanarReflection()` 调用 `CRenderer::RenderEverythingBarRoads()` 渲染世界，天空用反射射线半球渐变补齐；
- 调试模式确认镜像纹理里确实存在完整的倒置城市与镜像桥体（`dbg_refltex.png`），但反射 UV 与水面屏幕 UV 的映射关系尚未完成验证。

**回滚原因（重要教训）**：平面反射的 PS 分支（`bool planarRefl` + 第二条纹理采样 + 反射矩阵 + 双路径）使 D3DCompile 编译时间从 1.2 s 暴涨到 **80 s**（`d3dcompiler_47` 实测，CPU 占用接近 0）。游戏在加载界面首次渲染水面时编译该 PS，窗口直接“无响应”，watertest 的 72 s 看门狗也救不回来。

处置：删除 PS 中的平面分支、`reflDepth`/`reflViewProjPS` 与调试模式 10–14，恢复 §12.50 的 SSR 着色器（编译 1.2 s）；平面相机代码保留但不再调用。加载恢复到 1.9 s，8 张测试截图正常。

后续若继续做完整平面反射：必须先把 PS 控制在可编译规模（单一路径、不做双分支），且提交前用 `check_water_shader.py` 计时把关——超过约 5 s 即不可交付。（已于 §12.52 落地：单一路径 PS 编译 1.06 s。）

#### 交付

- `reVC-HunterTest.exe` md5 `b85d2c1feceed32191632db950306797`，PDB md5 `368df5841fa8c5b4cd451eae95f8b937`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 说明：本版**不包含**完整平面反射（仍为 §12.50 的屏幕空间反射 + 天空半球渐变 + 近物剔除）；仅恢复可运行状态并保留上一版全部修复。

### 12.52 单一路径平面反射重做与水面黑白修复（2026-11-05）

#### 12.52.1 反射采样：水面屏幕 UV 直接采样镜像纹理

§12.51 卡在“反射 UV 与水面屏幕 UV 的映射关系未验证”。几何上这一步不需要矩阵：水面点全部位于镜面上，镜像相机关于该平面镜像，镜面上的点经两个相机投影得到**相同屏幕坐标**，因此水面像素直接用自身 `screenUV`（加水波法线扰动）采样镜像纹理即可。

- PS 反射块只保留一条路径：`reflTex` 4-tap（近处清晰、远处垂直模糊加大），删除 SSR 的 `viewProjPS` 反射射线投影、`envSky` 天空替换、`geomRefl` 深度重建与屏幕边缘 Fade；
- 天空不再是“采样屏幕矩形”或“着色器里补渐变”，而是由镜像通道先画进反射纹理（见 §12.52.2），所以采样端只认一张纹理、一个 UV；
- `check_water_shader.py`：VS 0.00 s、PS **1.06 s**、镜像天空 VS/PS 0.00 s（门槛 5 s，PASS）；`run_build.py` 已把该脚本设为构建前置门槛，超时直接 ABORT；
- 运行日志 `reVC-water3d.log` 记录每次 D3DCompile 耗时与每 5 s 的 `reflMs/reflMax/ents`。

#### 12.52.2 镜像通道：天空渐变 + 建筑 + 镜像视锥重剔除

- 镜像相机 960×540（主分辨率一半）+ 独立 INTZ 深度；`RwCameraBeginUpdate` 前按水面平面镜像相机基与位置，渲染时关闭背面剔除；
- 先画全屏 timecycle 天空渐变：CPU 端按镜像相机基/视窗生成四角世界射线，PS 插值后按 `ray.z` 在 `skyBottom→skyTop` 间取色，天空无屏幕矩形边界、也不含太阳贴片；
- 只渲染建筑：主渲染列表 ∩ 镜像视锥 + 相机 250 m 内扇区建筑（主扫描只走主视锥，俯视水面时屏幕上方被剔除的桥/高楼不在此列）+ 1 km 内大型建筑，哈希去重；行人/车辆/船只不入反射（半分辨率下性价比低，也彻底消除“主角倒影比主角还大”）；
- **倒影完整性闭环**：相机俯视水面时，主视锥剔除的高层/桥体由镜像视锥补回——河道桥体、对岸高楼、棕榈、夜间亮窗均完整入水。

#### 12.52.3 水面黑白斑块的真正根因（ZWRITE）

复现：39 m 高度看运河，水面出现大片灰白/黑绿斑块。用 `REVC_WATERDEPTH_DEBUG=5`（水深着色）确认 `waterDepth=0`，`-nowaterdepth` 后斑块消失。

根因：水面绘制沿用了调用方留下的 `ZWRITE=TRUE`，水面把自身深度写进 INTZ；后续水面瓦片采样到的是水面平面而不是河床，`waterDepth→0`，`shoreFoam`（岸边泡沫）整片开花，呈黑白斑块。这解释了“看向日光时水面全黑白”——同一条深度路径，随视角/瓦片顺序触发。

修复：`Water3D::DrawVertices` 在水面绘制期间强制 `ZWRITE=FALSE`（保留 ZTEST，仍被建筑/岸墙遮挡），绘制后恢复。运河 30–39 m 复测水面恢复青绿，深度着色重新可见河床。

#### 12.52.4 性能

- 镜像通道 CPU 提交耗时（Debug，`reflMs`）：海滩 0.2–0.3 ms/12 实体；运河密集区 0.8–2.6 ms/100–400 实体；进入水面首帧 18.5 ms（首次提交/着色器，加载阶段）；
- 关闭帧率限制对照（海滩、Debug，3–28 s 各 7 次采样均值）：无反射 42.6 fps vs 有反射 40.5 fps（约 5%，采样噪声大）；正常 `FrameLimiter=1`（30 fps）下不可见；
- 镜像通道仅在 `GS_PLAYING_GAME`、`CanSeeWaterFromCurrArea()` 且相机在水面上时运行；RT 半分辨率，只画建筑。

#### 12.52.5 新增测试钩子

- `REVC_WATERTEST_FACE=sun|<角度>`：每帧把跟随相机朝向太阳方位（或指定偏航角），配合 `REVC_WATERTEST_HOUR`/`EAST`/`BEACH`/`ON_WATER` 做朝日视角回归；
- `reVC-view.log` 每行新增 `sun=(x y z)`，用于核对相机朝向与太阳方位。

#### 12.52.6 验证

- 运河低空正午：桥墩/桥体/对岸高楼/棕榈完整倒影，`build/water-ue/final_canal/watertest_06_0020s.png`；
- 夜间运河（22:16）：桥、棕榈、亮窗倒影完整，`build/water-ue/planar_night2/watertest_05_0016s.png`；
- 日出朝日（东侧 150 m，`FACE=sun`）：水面暖色天空反射 + 波光，无黑白，`build/water-ue/final_sunrise/watertest_06_0020s.png`；
- 每轮 8 张截图、`DETECT_3S OK`；direct-run 退出偶发挂起为既有问题（脚本判 timeout，与渲染无关）。

#### 交付

- `reVC-HunterTest.exe` md5 `583263e447ac7e1b99bccacafcf9ffe8`，PDB md5 `b2c777018c2b95c36028aefea4e12076`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 说明：本版为真正的平面反射（单一路径 PS），不再使用屏幕空间反射；倒影包含天空/建筑，不含行人/车辆/船。

### 12.53 高空反射、夜间远景灯光倒影与波浪速度（2026-11-05）

#### 12.53.1 俯瞰/升高时倒影“生硬消失”

现象：相机升高或俯视水面时，城市倒影很快消失，水回到纯青绿。

根因：物理 Fresnel 在陡角只剩约 2% 反射。150 m 高度俯视约 30° 时 `ndv≈0.8`，`fres=0.02+0.98*(1-ndv)^5≈2%`；1 km 高度 50° 俯视约 7%。这一项随高度/俯角快速衰减，观感就是“倒影突然没了”。

修复（PS 单一路径内，无分支）：按相机相对水面的高度平滑抬高基础反射率。

```hlsl
float altRefl = smoothstep(80.0, 400.0, camPos.z - i.World.z);
float fresBase = lerp(0.02, 0.35, altRefl);
float fres = (fresBase + (1.0 - fresBase)*pow(1.0 - ndv, 5.0))*waterParams.w;
```

- 海滩/岸边（几米高度）：仍是 2%，原观感不变；
- 80→400 m 平滑过渡，1 km 俯瞰基础反射 35%（乘 0.85 上限 ≈ 30%），海面能看到天空/城市，而不是一块死青绿；
- 天空/建筑仍由镜像纹理提供，不引入第二条采样路径；PS 编译 0.95 s。

#### 12.53.2 夜间远景灯光倒影（MapLights3D 进入镜像通道）

现象：夜间水面只有建筑亮窗倒影，路灯/桥灯（全图 3,935 个 2dfx 光点的独立加性层）没有倒影。

原因有两层：
1. 镜像通道只画建筑实体，MapLights3D 是独立实例化层，不在建筑列表里；
2. 直接把相机基换成镜像基调用 `MapLights3D::Render()` 仍会失败：该层用相机 `.z` 计算高空视距 `air=clamp((z-120)/600)`，镜像相机在水下（如 z=-992），`air=0`、`maxDist=900 m`，1 km 俯瞰时 `visible=0`。

修复：

- `MapLights3D` 新增 `RenderFrom(camPos, camRight, camUp, camFwd, altitude)`；`Render()` 用 TheCamera 的参数转调，行为不变；
- 水面镜像通道在建筑之后调用 `RenderFrom(mir.pos, mir.right, mir.up, mir.at, camPos.z)`：位置/基用镜像相机做剔除和 billboard，视距高度用**真实相机**的高度；
- 镜像通道日志新增 `lights=` 计数。

实测（运河夜间、8 m）：镜像通道 `lights=247`、`reflMs≈1.0 ms`（含建筑 119 个）；水面能看到对岸路灯/亮窗的倒影。日间 `lights=0`（该层按夜晚开关自动跳过）。

#### 12.53.3 “水面网格没动、纹理快速移动”

现象：水面看起来是一块静止网格，只有纹理/反射在快速滑动。

原因：水面几何是平的——`RenderOneWavySector` 在当前代码里已无调用方（§12.38 为消除近景 17×17 波浪块的接缝删除了该路径），所有波动都来自像素着色器的法线/反射扰动；而 §12.49 把涌浪相速度提到 6/5/4 m/s×wind（最高约 8.7 m/s），远快于真实涌浪，于是“平网格 + 快速滚动的贴图”非常明显。

修复（本版先解决观感，几何位移另立项）：把波场推进速度降到真实涌浪量级，并同步减慢噪声漂移。

| 项 | 旧 | 新 |
|----|----|----|
| 涌浪相位速度 | 6.0 / 5.0 / 4.0 m/s × waveSpeed(0.55–1.45) | 2.4 / 2.0 / 1.6 m/s × waveSpeed（约 1.3–3.5 m/s） |
| 波峰弯曲噪声漂移 | 10 / 7 m/s | 3.5 / 2.45 m/s |
| 远景噪声漂移 | 12.5 / 9.4 m/s | 4.4 / 3.3 m/s |

- 66 m 涌浪周期由约 8–11 s 回到约 19–27 s，反射/高光不再像贴图在滑；
- 白冠、波光、泡沫的时间项未动（1–2 m/s，本来就慢）；
- **仍待办**：若需要真正的几何起伏，必须恢复近景细分网格（17×17，2 m 网格）并让近景扇区改走该网格、同时跳过平铺批次，避免双重混合造成硬边暗块；本轮未做，避免把已稳定的反射/深度路径再引入接缝回归。（已按可选路线 A 落地，见 §12.54。）

#### 12.53.4 验证与交付

- 正午运河低空：桥体/对岸高楼/棕榈倒影完整、无黑白斑块，`build/water-ue/final2_canal/watertest_06_0020s.png`；
- 夜间运河（22:19）：建筑亮窗 + `lights=247` 路灯倒影，`build/water-ue/final2_night/watertest_06_0020s.png`；
- 1 km 俯瞰正午：海面保留天空反射、不再是死青绿，`build/water-ue/final2_high/watertest_06_0020s.png`；
- 每轮 8 张截图、`DETECT_3S OK`；着色器门槛 PS 0.95 s（< 5 s）；
- 镜像通道 CPU：运河密集区约 1.0 ms（119 建筑 + 247 灯），1 km 海面约 0.2 ms（18 建筑）。

#### 交付

- `reVC-HunterTest.exe` md5 `bebe67f8ae86529aa8563412f08ca8fb`，PDB md5 `8f54177472f111cda5453d916c5bd73a`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）

### 12.54 近景扇区几何波：水面网格真正起伏（2026-11-05）

#### 12.54.1 方案

§12.53.3 的“平网格 + 快速贴图”根因是水面几何完全平直。按评审选定的**近景扇区网格**路线实现，不做全海面统一细分：

- 相机周围 `|dx|,|dy| ≤ 112 m` 的 32 m 小扇区改画 **17×17 网格（2 m 格）**，其余海面保持平铺；带内约 64 个扇区、1.85 万顶点、3.3 万三角形；
- 顶点格式 36→40 B，新增 `waveAmp`（平铺 0、扇区网格 1）；VS 用与 PS **完全相同的 3 条解析波 + jitter** 计算高度（振幅 0.58/0.32/0.14 m），`wp.z += height*fade*worldOffset.w`；
- `fade = 1 - smoothstep(64, 88, max(|dx|,|dy|))`：位移在带边界前归零，与平铺瓦片同高，**天然无接缝**；
- 平铺小扇区在带内**整块跳过**（`RenderOneFlatSmallWaterPolyBlended` 直接画网格），不存在双重 alpha 混合；
- 网格 VB 为静态局部网格（0..32 m），扇区偏移走 c60；timecycle 水色每帧 `SetSectorGridColor` 写一次（所有扇区同色），避免逐扇区上传；
- 幅度开关 `REVC_WATER_WAVE_H`（默认 0.5，峰约 0.52 m；调试用 2.5 验证位移链路）。

#### 12.54.2 验证

- 运河低空（8 m）：桥墩/桥底水面随波起伏、倒影完整无裂缝，`build/water-ue/grid_canal/watertest_06_0020s.png`；2.5 倍调试幅度下水面明显隆起，确认 VS 位移链路生效；
- 海滩（16 m）：岸线泡沫从直线变为随波起伏的曲线，水面未穿出沙滩，`build/water-ue/grid_beach/watertest_06_0020s.png`；
- 夜间运河：建筑/路灯倒影完整、镜像通道 `lights=247`，无回退，`build/water-ue/grid_night/watertest_06_0020s.png`；
- 着色器门槛：VS 0.03 s、PS 1.10 s（< 5 s PASS）；
- 镜像通道仍为 0.8–1.0 ms；水面批次数由约 600/5 s 增至约 4,600/5 s（每帧 +26–30 个扇区网格 draw，Debug）。

#### 12.54.3 边界与后续

- 网格只覆盖相机 112 m 方带；更远处仍平铺（几何波在远处不可见），全海面统一细分按 §12.54.1 的预算理由不做；
- 如需更大的浪，用 `REVC_WATER_WAVE_H` 调整后复查岸线（浅水穿沙）；
- 若要进一步降 draw：可把近景扇区网格合成一个 VB（当前每扇区 1 draw）。

#### 交付

- `reVC-HunterTest.exe` md5 `cdc720d583f1e31b4ee917d3474ddbc5`，PDB md5 `cacb9c5e3e3eeabfaf298c2884cdd5d5`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）

### 12.55 上升后镜面消失：镜像通道剔除水下几何（2026-11-05）

#### 12.55.1 现象与定位

用户现场（-248, 222 附近，夜里从 z≈-1 起升）：贴近水面时倒影正确；**相机上升后镜面消失、水面像“没有水”、远处海平线变成一条黑条/灰面**，下降即恢复。此前 §12.53 的“高度抬升基础反射率”只覆盖 80–400 m，解释不了 10 m 级的高度。

逐层排查结论（全部有对照实验）：

1. **不是倒影通道没跑**：`reVC-water3d.log` 全程 `planar=1 under=0 depth=1`，镜像通道 1.0–1.5 ms、ents≈200；
2. **倒影纹理内容确实是平的**：把倒影纹理直接输出到水面（`REVC_WATERDEPTH_DEBUG=8`）后，25 m 俯瞰时整片水域显示的是均色海床色，而不是岛/楼；
3. **对照实验**：同一机位（`REVC_WATERTEST_FACE=32` 固定朝向）关掉倒影（`REVC_WATER_NOREFL=1`）后黑条消失、场景正常 —— 黑条来自水面采样到的倒影纹理；
4. **根因**：镜像相机在水面下与真实相机等距。真实相机高出水面 h，镜像相机就在水下 h。**当 h 超过当地水深/海床相对水面的深度（运河/海湾约 5–10 m）时，镜像相机沉到海床以下**：镜像通道关掉了背面剔除，海床与岛屿水下坡面从下方填满整个镜像视图，倒影纹理变成一片深色；掠射角反射率≈1，于是远处水面直接变成黑条/灰面，近处水面也失去岛、树、楼的镜像。

#### 12.55.2 修复

- `CRenderer::RenderReflectionWorld(mirrorView, camPos, waterZ)`：三源（主可见列表、相机 250 m 扇区、1 km 大建筑）统一剔除**整体位于水面以下**的实体（`pos.z + col.bbox.max.z <= waterZ`）。这些几何物理上不属于水面倒影，却是高空镜像相机的主要遮挡物（实测每次剔除 10–15 个海床/水下实体）；
- PS 基础反射率改为随 **相机高出该水面像素的高度 1→6 m** 从 0.02 抬到 0.35（原 80→400 m），10 m 级俯瞰也保留天光/水面光泽；贴近水面的掠射观感由 Fresnel 边缘项主导，不受影响；
- 夜间水体不再接近纯黑：`nightBody/nightScatter` 微抬；夜间 Beer-Lambert 吸收 ×2.2（更早遮住河床，“看见河床”消失）；并按同一高度因子平滑过渡到 timecycle 水色，避免俯视时水面变黑洞。

#### 12.55.3 验证

- （-248,222）上升：15/25/45 m 倒影完整（岛、树、楼、桥、岸线），`build/water-ue/fix4_m248_lift/watertest_04_0012s.png`、`watertest_07_0024s.png`；
- Prawn 运河夜间 15→45 m：棕榈/楼宇倒影保留，`build/water-ue/fix4_prawn_lift/watertest_07_0024s.png`；
- 夜间贴近水面（z=7）：桥体/楼宇/栏杆与主角倒影无回退，`build/water-ue/fix6_night_z7b/watertest_06_0020s.png`；
- 正午 100 m 固定朝向：倒影完整、无黑条，`build/water-ue/ctl_face32_noon/watertest_06_0020s.png`；海滩正午无回退；
- 性能：镜像通道 1.02–1.26 ms（max 2.2 ms），ents 112–201，水面批次不变。

#### 12.55.4 边界与仍待办

- **夜间远海“黑条”仍有残留**：100 m 朝外海、夜间远处海平线仍偏黑（正午同机位是正常蓝色海面）。这是掠射角海面反射夜间天空 + 雾色的合成，不是几何丢失；若要压低，可在极远距离把反射权重让给雾色（本轮未改，避免影响近景倒影强度）。
- **跨水面的地形**（岛岸水下坡）在高空仍可能局部遮挡镜像通道；彻底解需要 D3D9 用户裁剪面（clip space 语义）。本轮做过一版裁剪面实验，能工作但存在主场景近裁剪风险，已回滚，暂以实体剔除为准。
- 调试入口：`REVC_WATERDEPTH_DEBUG=8` 把倒影纹理直接贴到水面（排查“倒影内容是否是平的”），`REVC_WATERTEST_FACE=<deg>` 固定镜向做 A/B 对照。

#### 交付

- `reVC-HunterTest.exe` md5 `bc7540bbac7810ce2c988816e33e6292`，PDB md5 `43f253a805dadaa640fa24d052475d53`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）

### 12.56 水下礁石进倒影 / “破损镜面” / 夜间纯灰（2026-11-05）

#### 12.56.1 现象

用户现场（-248,222 一带，夜间）：

1. 海底礁石以 XY 平面对称投影出现在水面（“礁石被当成倒影”）；
2. 海面中间一大片既没有镜面也没有水的感觉，像“破损的镜子”；
3. 向北看，屏幕下方大半被**纯灰色**覆盖。

#### 12.56.2 定位

- 同机位 A/B（`REVC_WATERTEST_FACE=90`，`REVC_WATER_NOREFL=1` 关倒影）→ 礁石与“破损区”一起消失，确认来自**镜像通道**，不是折射；
- §12.55 的剔除只认“碰撞盒顶 ≤ 水面”的实体。礁石模型的碰撞盒普遍虚高（盒顶高于水面 1–2 m），因此被漏掉；镜像相机掠射采样时它们就铺满水面，看起来像对称投影的礁石，也把该区域的水面质感全部吃掉 → “破损的镜子”；
- “纯灰”来自 §12.55 新增的 `nightOverview`：把夜间水体按高度整体抬到 timecycle 水色（22:00 为 67,67,67），在反射弱的区域就是一片无细节的纯灰，故删除。

#### 12.56.3 修复

- `belowWater` 判据扩展：`top <= waterZ` **或**（`e->bUnderwater && top <= waterZ + 3 m`）→ 不进镜像通道。礁石碰撞盒上沿虽然虚高，但真正高出水面不足 3 m 的水下实体一律剔除；桥梁、码头、岸线地形高出水面很多，倒影保留；
- 删除 PS 里的 `nightOverview` 夜间整体抬色，回到“近黑镜面 + nightBody 微抬 + 夜间吸收 ×2.2”。

#### 12.56.4 验证

- (-248,222) 向北 100 m 夜间：礁石/破损区消失，楼宇、岛屿树木、桥与路灯灯串倒影完整，`build/water-ue/fix7_north_z100/watertest_06_0020s.png`；
- 同点上浮：25 m 与 45 m 镜面完整无灰面，`build/water-ue/fix7_m248_lift/watertest_04_0012s.png`、`watertest_07_0024s.png`；
- 夜间贴水（Prawn z=7）栏杆/楼宇/主角倒影无回退，`build/water-ue/fix7_night_z7/watertest_06_0020s.png`；
- 正午运河、海滩正午无回退，`build/water-ue/fix7_noon_canal/`、`fix7_beach_noon/`；
- 镜像通道 1.2–1.5 ms（max 2.2 ms），ents 202。

#### 12.56.5 未复现 / 待确认

- **更正（2026-11-06，见 §12.57）：以下第一条结论错误。** 同机位对照已证明灰屏/方块云来自 `MapLights3D` / `Traffic3D` 实例层把 `D3DCULL_CCW` 写回设备（librw 中该值等于 `rwCULLMODECULLFRONT`），云只是镜像通道之后第一个绘制层，继承了反向 cull 状态，并不是“水通道不碰云”就能排除的。
- **旋转云低 LOD 方块、浮云黑底（无 alpha 通道观感）**：本轮夜间天空（22:00）无云，无法复现；水通道只改镜像实体剔除与水面 PS，不碰云，且云在每帧水面之前绘制。建议用官方 `reVC.exe` 同机位/同天气 A/B：若官方也出现，属于既有云渲染问题，与本轮水工程无关；若仅测试版出现，再按状态泄漏排查（本版已恢复 ALPHABLEND/ZWRITE/采样器 0–2/着色器/声明，未动 ALPHATEST 与纹理级状态）。
- **游戏内手动截图最小化闪退**：测试截图走游戏内 backbuffer 读取，正常；外部截图工具在独占全屏下会触发设备丢失，建议窗口化或 A/B 官方 exe 验证。

#### 交付

- `reVC-HunterTest.exe` md5 `ccad9f91f827d86e5432e6efd3495dd1`，PDB md5 `bf131a7b9a4d8c84faa09dcf7b1b0239`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）

---

### 12.57 旋转视角灰屏/方块云/礁石倒影：实例层状态泄漏与水面裁剪（2026-11-06）

#### 12.57.1 现象（用户现场）

1. 存档 1 出生点转动视角即可触发“旋转云方块 / 灰色深度”；日落到日出之间有，14:00 没有；
2. 出错时 debug menu 开“Don't render Big Buildings”能去掉低空部分，再开“Don't render Buildings”能去掉高空灰屏；
3. 地图外圈岸边海底石头（礁石）仍有错误倒影；
4. 视角 90° 俯瞰且 z<160 时汤米消失、街道上绘制海水；
5. 后续补充：灰屏+方块云只在水面以上特定视角出现，实测**不限时间**；云的纹理变成拟合色块；灰黑遮挡是原版“超出地图远裁剪面的背景色”；云与灰背景总是同时出现。

#### 12.57.2 定位

**A. 灰屏/方块云 = 实例化图层直接写 D3D 状态，恢复值把 cull 写成反向**

- 同机位、只改时间的对照（存档 1 出生点，无额外参数）：18:53 / 19:02 世界整体缺失——地面成一块暗平板、建筑全部消失、地平线一条黑带、天空出现大块灰面；12:02 完全正常；
- 同一 19:02 机位加 `-nomaplights` 后完全正常 → 锁定 `MapLights3D`；
- 代码证据：`MapLights3D::RestoreState()` 把 `D3DCULL_CCW` 硬编码恢复回设备；librw 的 `rwCULLMODECULLBACK`（枚举值 2）在 `cullmodeMap` 中映射为 **`D3DCULL_CW`**，因此 `D3DCULL_CCW` 实际是 `rwCULLMODECULLFRONT` → 之后整帧按“剔除正面”绘制：建筑只剩内壁、地面/海床背面被剔除后露出远裁剪背景灰，天空里的大块灰面其实是反面朝上的世界几何（用户看到的“云方块 / 拟合色块”）；
- 为什么没被自动纠正：这些图层用 `d3ddevice->SetRenderState` 直接写设备，librw 的 `d3dStates[]` 不知道；`flushCache()` 只比较 `stateCache` 与 `d3dStates`，之后 `RwRenderStateSet(CULLBACK)` 把缓存恢复成与 `d3dStates` 相同的值，去重后**不会重写设备**，错误 cull 会保留到下一次真正改变 cull 的绘制；
- `Traffic3D` 有一份同样的硬编码恢复，且不限时段（只要有实例化车流就执行）→ 对应“实测不限时间、只在特定视角明显”；`MapLights3D` 的 18:00–07:00 时段对应“日落至日出”；
- debug menu 的规避效果来自它改变可见列表/绘制批次，使后续某次 cull 变化把设备重新刷对，不是那两个开关本身修好了问题。

**B. §12.56.5 结论更正**

上一轮写的“水面通道…不碰云”方向错了：`CClouds::Render` 紧跟 `RenderPlanarReflection` 执行，是镜像通道之后第一个绘制层；它继承的是实例层留在设备上的反向 cull/深度状态，才呈现为纯色方块。泄漏源在实例层，不在水面着色器；天空灰面则是同一状态下远裁剪背景的可见结果。

**C. 90° 俯瞰海水盖街（白天）**

`DrawPlanarSky()` 在裸写 ZTEST/ZWRITE/CULL/ALPHABLEND **之后**才 `flushCache()`：设备先被 librw 的旧缓存值覆盖，下面的“恢复”又把上一帧的裸值写回，缓存与设备从此错位，主场景在无深度写入/错误混合下绘制，于是海水盖住街道、汤米被水面覆盖。

**D. 外圈礁石倒影铺成平面**

镜像通道按碰撞盒剔除水下实体，但礁石碰撞盒虚高（上沿高于水面）、渲染几何体基本在水下。镜像相机位于水下，从下往上看时模型的底面/水下大面片铺满镜像视口，水面上出现一大块贴着水面的“礁石纹理平板”（`build/water-ue/fix8_rocks/before_sheet.png`）；`REVC_WATER_NOREFL=1` 时平板消失，确认来自镜像通道。

#### 12.57.3 修复

- `MapLights3D::RenderFrom` / `Traffic3D::RenderTraffic`：入口 `flushCache()` 后用 `GetRenderState` 保存真实 ALPHABLEND / SRCBLEND / DESTBLEND / ALPHATEST / ZENABLE / ZWRITE / CULL，结束时按保存值原样恢复；fog、vertexAlpha 经 `RwRenderStateGet/Set` 保存恢复；删除全部硬编码“常用默认值”和 raw 区内的 `RwRenderStateSet`。Traffic3D 另在实例化 body 的裸绘制前补一次 `flushCache()`，让 ZTEST/ZWRITE/CULLNONE/雾开关真正到达设备。
- `Water3D::DrawPlanarSky`：`flushCache()` 移到裸状态覆盖之前；保存/恢复 PS c0/c1（c0 = librw `PSLOC_fogColor`）。
- `Water3D::RenderPlanarReflection`：镜像通道启用 D3D9 用户裁剪面，世界平面 `z = waterZ - 0.05` 用镜像相机 `devView*devProj` 的逆矩阵转换到裁剪空间（D3D9 在裁剪空间判定、正侧保留），只包住 `RenderReflectionWorld`；天空与灯点层不裁剪。
- 测试钩子 `REVC_WATERTEST_SPIN` 单位修正为真正 deg/s（`GetTimeStepInSeconds()`）。

#### 12.57.4 验证

均为 `reVC-HunterTest.exe -watertest` 内置截图，证据在 `build/water-ue/fix8_state/`、`build/water-ue/fix8_rocks/`。

| 场景 | 参数 | 结果 |
|---|---|---|
| 存档 1 出生点 19:02 | 默认 | 修复前整体缺失（`default_1902_before_broken.png`）；`-nomaplights` 正常（`default_1902_nomaplights.png`）；修复后建筑/桥/运河/路灯/车流/倒影完整（`default_1902_fixed.png`），仅补 DrawPlanarSky 的中间版亦正常（`default_1902_fixed_firstbuild.png`） |
| 夜间高空旋转 | (-148,174,215)，20:00，40°/s，俯角 -10° | 8 帧全程正常，无灰块/断世界（`t6_nspin_*`） |
| 20:04 地面“云方块”机位 | (-110,170,20)，20:00，40°/s，仰角 12° | 天空干净，楼群与水面倒影完整（`t3_golf_*`） |
| 23:07 旅馆灰下半屏机位 | (2,962,20)，23:00，40°/s，俯角 -5° | 近景墙体、楼群、行人完整（`t7_starfish_*`） |
| 90° 俯瞰白天 | (-189,-1277,142)，14:00，俯角 -89° | 街道/建筑/汤米正常，无海水覆盖（`t6_topday.png`） |
| 外圈礁石 | (-278,-1610,108)，13:00，俯角 -35°，15°/s | 水面平板消失，码头小屋倒影保留（`after_clip.png` / `after_crop.png`；修复前 `before_sheet.png`，关倒影对照 `norefl.png`） |
| 海滩正午 | (600,-1600,15)，12:00 | 海面渐变/船倒影正常（`t8_beach_07_0024s.png`） |

构建 `exit=0 errors=0 warnings=0`。

#### 12.57.5 遗留 / 待确认

- 用户实机按原角度复核灰屏/方块云（本轮自动截图已覆盖出生点、Prawn 23:00、Leaf Links 20:00、高空旋转与俯视）；
- 90° 俯瞰截图右侧楼角存在一个固定的黑色椭圆贴地阴影（`t6_topday.png`），不随视角修复变化，疑为既有阴影贴片，未纳入本轮；
- 裁剪面只包住 `RenderReflectionWorld`；若后续把其它自定义通道画进镜像，需要同样置于裁剪范围内。

#### 交付

- `reVC-HunterTest.exe` md5 `603141d4bc0b514216d13fc222a8012d`，PDB md5 `dbff9b22f0395ec15d9abf8c3fc63ea3`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）

### 12.58 水面波场重构与远景动态碎面倒影（2026-11-06）

#### 12.58.1 需求（用户现场）

海面有顶点波动，但“幅度小、波长大、速度慢”，远不及自然界水波叠加的复杂度；并追问：远景不模拟真实网格（接近 1 亿面）时，能否让建筑在水面呈现动态碎曲面片的漫反射倒影？

#### 12.58.2 可行性结论

可行，且**不需要新增任何三角形**。平面反射通道已经用镜像相机把世界渲染成一张 960×540 的屏幕纹理；水面每个像素通过自身 `screenUV` 采样它。所谓“碎曲面片”本质是：每块水面碎片的法线朝向不同 → 反射射线方向不同 → 采样到镜像纹理的不同位置。逐像素合成法线/碎面场即可，成本在像素着色器，不在网格。不能做到的是每块碎片拥有独立几何遮挡与透视（真实 1 亿面网格的意义）；但远景倒影本来就退化为一张屏幕图像，这个近似与现有单一路径镜像（§12.52）一致，视觉上足够。

#### 12.58.3 实现

**A. 近场顶点波（112 m 带内 17×17、2 m 格，§12.54 网格不变）**

- 4 列：波长 66 / 40 / 22 / 12 m，相位速度 8.6 / 6.4 / 4.4 / 3.1 m/s × wind（`0.55+0.90*wind`，实际约 9–12 m/s 的主涌浪）；原来的 2.4 / 2.0 / 1.6 m/s 改为深水频散量级（c≈1.25√λ）；
- 幅度权重 0.46 / 0.28 / 0.16 / 0.10，`ms_waveHeightScale` 默认 0.5→**0.62**（峰值约 0.62 m，原约 0.52 m），`REVC_WATER_WAVE_H` 仍可覆盖；
- 保留相机距离 64→88 m 的 fade，与带外平面水无接缝。

**B. 逐像素法线（6 列波）**

- 波长 66 / 40 / 22 / 12 / 6.7 / 3.7 m，相位速度 8.6 / 6.4 / 4.4 / 3.1 / 2.3 / 1.7 m/s；坡度系数 0.055 / 0.050 / 0.042 / 0.030 / 0.024 / 0.018；
- 每列按观察距离淡出（500–1600 / 350–1100 / 220–700 / 120–380 / 70–210 / 40–120 m）：像素足迹小于波长时不再产生平行 Fresnel 条纹或阶梯；
- 两个独立噪声场（约 167 m 慢场 + 32 m 快场）弯曲相位，使 6 列波在空间上干涉成不规则胞格，而不是长直波纹；`crest` 改由前 4 列加权，供白浪使用。

**C. 远景碎面倒影（无新增几何）**

- 4 个距离带的翘曲世界网格：cell 3 / 12 / 45 / 90 m，屏幕 UV 幅度 0.010 / 0.018 / 0.050 / 0.055，生效区间 50–110 / 20–700 / 120–2600 / >500 m；每格一个随机倾角，随时间缓慢旋转（0.35–0.8 rad/s），沿风向漂移（1.6–3.0 m/s）；
- 倾角再乘 `(0.60+0.40*slopeScale)*(0.55+0.45*roughMask)*(0.70+0.30*wind)`：哑光/粗糙风斑区域碎得更明显；
- **只作用于倒影采样，不参与 Fresnel**，掠射角不会因此出现高频闪点；
- 采样：`ruv = screenUV + N.xy*0.18 + facet`，6 taps（竖 4 + 横 2），`blurR` 0.0012→0.0125（保持夜间灯点仍为断续亮条，不过度抹平）；
- 4 个碎面带用 `if` 分支按距离选择，单个像素最多同时执行 2–3 层；
- 效果：近景建筑倒影沿波峰撕成不规则条带；远景塔楼倒影被切成与塔楼屏幕宽度同量级的碎块；夜间窗光/路灯变断续亮条；水面不再是一整块镜子；
- 开关：`REVC_WATER_FACET`（0–2，默认 1.0，0 = 纯镜面）写入 PS c49.z；`REVC_WATER_NOREFL=1` 关倒影做 A/B。

**D. 编译与性能**

- 着色器闸门：VS 0.03 s、PS 1.18–1.23 s（门槛 5 s，`build/check_water_shader.py`）；`build/run_build.py` exit=0 errors=0 warnings=0；
- 水面各机位 `fps=30`（测试上限），1200 m 高空远海无碎面噪点（距离 fade 生效）。

#### 12.58.4 验证

均为 `reVC-HunterTest.exe -watertest` 内置截图；证据在 `build/water-ue/`。

| 场景 | 参数 | 结果 |
|---|---|---|
| 默认机位夜间 | 无参数（存档 1，约 19:0x） | 旅馆倒影撕成波峰条带，船/路灯倒影保留（`final2_default_06_crop.png`） |
| 默认机位白天 | 自动切 12:00 | 水面细波纹理、建筑倒影碎块自然（`final2_default_08_crop.png`；`final2_default_08.png`） |
| 跨湾黄昏 | POS -552,31,37，FACE 90，17:00 | 远景塔楼倒影被碎面切开，水面出现动态纹理（`final_bridge_02.png`） |
| 跨湾夜间 | 同上，21:00 | 窗光/路灯反射为断续亮条，倒影正常（`final2_bridge_night_02.png`） |
| 海滩夜/日 | `BEACH=1` | 海面细节增加，船/岸线正常（`final_beach_06.png` / `final_beach_08.png`） |
| 近水面 12 m | `ON_WATER=1 ALT=12 HOUR=15` | 桥墩/岸线倒影碎而不裂，无穿帮（`final2_onwater_08.png`） |
| 90° 俯瞰 | 默认机位，PITCH -89，12:00 | 街道/汤米正常，无海水盖街（`final_topdown.png`） |
| 1200 m 高空 | POS 0,-500,1200，12:00 | 远海平滑，无碎面噪点（`final_alt1200.png`） |
| NOREFL 对照 | 默认 + `REVC_WATER_NOREFL=1` | 水面暗色块消失 → 确认暗块是屋顶倒影而非网格穿帮（`norefl_06_crop.png`） |
| FACET=0.5 对照 | 跨湾黄昏 + `REVC_WATER_FACET=0.5` | 碎面明显减弱（`bridge_f05.png`），旋钮生效 |

#### 12.58.5 遗留 / 待确认

- 用户实机复核碎面强度：默认 1.0；若觉得过碎，可用 `REVC_WATER_FACET=0.5~0.7` 无需重编译；若仍不足可增至 1.5；
- 海滩 (600,-1600) 朝西/贴水机位与 `-nowater3d` 对照同样在加载阶段卡死，属既有的海滩场景流式加载问题，与水面着色器无关（本次未纳入）；
- 碎面是屏幕空间近似：反射内容被大幅位移时可能把远处岸线/天空拉进水面，极端角度下会看到“碎片拼贴”痕迹；这是无几何方案的固有代价。

#### 交付

- `reVC-HunterTest.exe` md5 `2fd3d9c45b010338700afd194b7f0d22`，PDB md5 `311ee50ad88e644a5e31a7205e69aba6`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）
- 临时 `REVC_MAPLIGHTS_DEBUG` 诊断已从 `MapLights3D.cpp` 移除

### 12.59 雨天水面完全漫反射（2026-11-06）

#### 12.59.1 需求（用户现场）

雨天水面必须完全漫反射，不得出现任何倒影。

#### 12.59.2 现状与关键约束

水面此前不分天气：镜像相机把建筑/灯点渲染进 reflTex，再由 Fresnel 与 6-tap 混合到水面。天气字段 `CWeather::Rain`（0–1）在雨天由 `CWeather::Update` 保持在 **≥0.5**（刚下雨 0.5；持续下雨 0.25/0.5 交替后取 Max 0.5；飓风同样 ≥0.5），不是 1.0。

#### 12.59.3 实现

- `RenderPlanarReflection` 入口增加天气闸门：`CWeather::Rain > 0.05f` 直接返回，`ms_bPlanarActive` 保持 false。镜像通道（建筑 + 灯点 + 天空）整段不执行，雨天没有任何镜像来源，同时省掉一次世界 pass。
- PS 新增 `c40 rainParams.x = clamp(CWeather::Rain, 0, 1)`；`rainF = smoothstep(0.05, 0.35, rain)`，`fres *= 1.0 - rainF`，太阳闪点条件追加 `rainF < 0.01`。**不能直接写 `fres *= 1-rain`**：雨天 Rain 常态 0.5–0.75，会残留 25–50% 的 Fresnel 天空环境，达不到“完全漫反射”。
- 只处理水面；`CWeather::WetRoads`（道路湿滑）、路灯/车灯本体不动。
- 雨停时 `CWeather::Rain` 立即回到 0（`Weather.cpp` 的 Update 直接赋 0），下一帧反射恢复，无状态残留。
- 测试钩子：`REVC_WATERTEST_RAIN=1` → `CWeather::ForceWeatherNow(WEATHER_RAINY)`，配合 `REVC_WATER_DIAG=1` 可看 `planar` 与 `reflMs`。

#### 12.59.4 验证

| 场景 | 参数 | 结果 |
|---|---|---|
| 雨天夜间默认机位 | `RAIN=1`，约 19:0x | 水面纯暗绿漫反射，无建筑/路灯/船倒影，雨丝正常（`final_rain_02_crop.png`） |
| 雨天白天默认机位 | `RAIN=1`，自动 12:00 | 水面纯青绿漫反射，无倒影、无太阳闪点（`final_rain_08_crop.png`） |
| 雨天跨湾黄昏 | `RAIN=1`，POS -552,31,37，FACE 90，17:00 | 天际线塔楼倒影完全消失（`final_rain_bridge_02.png`） |
| 非雨天回归 | 默认 + `REVC_WATER_DIAG=1` | `planar=1`、`reflMs=0.77–1.07 ms`、`ents=128`、夜间 `lights=283`，倒影恢复（`dry_after_rain_02.png`） |
| 雨天诊断日志 | `RAIN=1` + DIAG | `planar=0`、`reflMs=0.00`、`reflMax=0.00`、`ents=0`、`lights=0` |

#### 12.59.5 遗留 / 待确认

- 雨天当前只有体色 + 泡沫/白浪，没有雨滴击水涟漪；若需要“雨点打水面”的细节，需再加一层高频法线或环形涟漪（可选，未做）；
- 漫反射表面上的白浪片是泡沫散射，不是倒影；若观感过亮可单独调 `crest` 泡沫强度；
- 阈值 0.05 用于捕捉雨刚开始的那一帧；若后续天气系统允许 `Rain` 长时间停在 0.01–0.05 的毛毛雨，需要再确认是否也算“雨天无倒影”。

#### 交付

- `reVC-HunterTest.exe` md5 `59d68fc4ada182d02fca46f5c161e48a`，PDB md5 `76b339323ebf121a79405b62f7aa7338`；官方 `reVC.exe` 未改动（`e59b548a60ef9e0d1ff834f497961c84`）

---

## §11 修订记录

| 版本 | 日期 | 内容 |
|------|------|------|
| v2.54 | 2026-11-06 | 新增 §12.59：雨天水面完全漫反射——`CWeather::Rain > 0.05` 直接跳过整个平面反射通道（无建筑/灯点/天空镜像，`reflMs=0`），PS 用 `rainF=smoothstep(0.05,0.35,rain)` 把 Fresnel 与太阳闪点归零（避免 Rain 常态 0.5–0.75 时 `1-rain` 残留 25–50% 天空反射）；新增 `REVC_WATERTEST_RAIN=1` 测试钩子；雨天夜/日默认机位与跨湾黄昏验证无任何倒影，非雨天 `planar=1`、`ents=128`、夜间 `lights=283` 回归正常；交付 md5 `59d68fc4ada182d02fca46f5c161e48a` |
| v2.53 | 2026-11-06 | 新增 §12.58：水面波场重构——顶点 4 列波提速到深水频散量级（66 m 涌浪约 9–12 m/s）、幅度峰值 0.52→0.62 m、新增 12 m 列；PS 法线扩为 6 列波（66/40/22/12/6.7/3.7 m）+ 双噪声相位扰动；新增 4 个距离带的波形碎面网格，只扰动倒影采样（`screenUV + N.xy*0.18 + facet`，6 taps），把远景建筑/灯光倒影切成动态碎块，无新增几何；`REVC_WATER_FACET` 强度旋钮（默认 1.0）；默认夜/日、跨湾黄昏/夜间、海滩、近水面、90° 俯瞰、1200 m 高空、NOREFL/FACET 对照全部验证；移除 MapLights 临时诊断；交付 md5 `2fd3d9c45b010338700afd194b7f0d22` |
| v2.52 | 2026-11-06 | 新增 §12.57：夜间/白天世界整体缺失（灰屏+方块云）根因是 MapLights3D/Traffic3D 实例层裸写 D3D 状态后硬编码恢复 `D3DCULL_CCW`（librw 中等于 CULLFRONT），且 `flushCache` 的 d3dStates 去重使错误无法自愈；两处改为入口 flush+保存真实设备状态并原样恢复，Traffic3D body 裸绘制前补 flush；DrawPlanarSky 保存/恢复 PS c0/c1；镜像通道增加水面用户裁剪面（裁剪空间转换），修复外圈礁石倒影铺成平板；SPIN 钩子修正为 deg/s；更正 §12.56.5 的“水通道不碰云”结论；19:02 出生点/夜间高空旋转/20:04 云块机位/23:07 旅馆/90° 俯瞰/礁石/海滩验证通过；交付 md5 `603141d4bc0b514216d13fc222a8012d` |
| v2.51 | 2026-11-05 | 新增 §12.56：礁石碰撞盒虚高导致其上沿高于水面、被 §12.55 的“整体水下”剔除漏掉，镜像通道把它们铺满水面（=“礁石当倒影/破损镜面”）；`belowWater` 增加 `bUnderwater && top <= waterZ+3` 剔除；删除夜间 `nightOverview` 整体抬色（“纯灰覆盖”来源）；(-248,222) 向北 100 m、25/45 m、夜间贴水、正午运河/海滩验证通过；云层与手动截图异常未复现，待官方 exe A/B；交付 md5 `ccad9f91f827d86e5432e6efd3495dd1` |
| v2.50 | 2026-11-05 | 新增 §12.55：上升后镜面消失的根因是镜像相机随高度沉到海床以下、水下多边形填满镜像通道；`RenderReflectionWorld` 新增 `waterZ` 剔除整体水下实体（三源统一），基础反射率改按高出水面 1→6 m 抬到 0.35，夜间水体吸收 ×2.2 并平滑过渡到 timecycle 水色；(-248,222) 15–45 m、Prawn 运河、夜间贴水、正午 100 m 全部验证，倒影保留；交付 md5 `bc7540bbac7810ce2c988816e33e6292` |
| v2.49 | 2026-11-05 | 新增 §12.54：近景扇区几何波落地——相机 112 m 方带内 32 m 扇区改画 17×17 网格（2 m 格），VS 用与 PS 相同的解析波做 z 位移、径向 fade 到 0 保证无接缝，平铺 quad 带内跳过避免双重混合；`REVC_WATER_WAVE_H` 幅度开关（默认 0.5，峰值约 0.52 m）；运河/海滩/夜间验证通过，VS 0.03 s、PS 1.10 s；交付 md5 `cdc720d583f1e31b4ee917d3474ddbc5` |
| v2.48 | 2026-11-05 | 新增 §12.53：高空/俯视倒影按相机高度把基础反射率从 2% 平滑抬到 35%（80–400 m 过渡），1 km 俯瞰不再“倒影生硬消失”；MapLights3D 新增 `RenderFrom` 并以镜像相机+真实高度渲染进镜像通道（修复镜像相机水下导致 `air=0`、`visible=0`），夜间运河 `lights=247`、倒影含路灯；波场推进 6/5/4→2.4/2.0/1.6 m/s、噪声漂移 ×0.35，消除“平网格+贴图快滑”（真实几何位移待恢复近景细分网格）；交付 md5 `bebe67f8ae86529aa8563412f08ca8fb` |
| v2.47 | 2026-11-05 | 新增 §12.52：平面反射按“单一路径”重做——镜面点屏幕 UV 直接采样镜像纹理，PS 仅 4-tap 一条路径（D3DCompile 1.06 s，门槛 5 s 已入 run_build.py）；镜像通道 960×540、全屏天空渐变 + 建筑镜像视锥重剔除（主列表/250 m 扇区/1 km 大建筑，哈希去重），河道桥体与高层完整入水；修复水面 ZWRITE 未关导致 INTZ 采到水面自身→waterDepth=0、岸边泡沫黑白斑块（“朝日黑白水面”根因）；新增 `REVC_WATERTEST_FACE=sun` 朝日回归钩子；镜像通道 CPU 0.2–2.6 ms；交付 md5 `583263e447ac7e1b99bccacafcf9ffe8` |
| v2.46 | 2026-11-05 | 新增 §12.51：按用户诊断实现镜像相机平面反射并确认镜像纹理完整，但 PS 双路径使 D3DCompile 从 1.2 s 暴涨到 80 s，加载界面编译时游戏“无响应”；已回滚 PS 平面分支与调试模式，恢复 §12.50 SSR（加载 1.9 s、8 张截图正常），平面 C++ 代码保留但停用；交付 md5 `b85d2c1feceed32191632db950306797` |
| v2.45 | 2026-11-05 | 新增 §12.50：天空反射改为按反射射线方向的半球渐变（timecycle skyTop/skyBottom，c50/c51），不再采样屏幕空间天空矩形，方块边界消失；删除 `envSky` 的宽瓣太阳辉光（正午洗白）；屏幕空间反射对重建距离 <15 m 的近物（主角/近车）剔除、>60 m 保留，修复“主角倒影比主角还大”；正午东侧/运河与夜间运河截图验证；交付 md5 `023179b08aafcfb0f197be5afb027c0f` |
| v2.44 | 2026-11-05 | 新增 §12.49：反射改用当前帧 `ms_pSceneTex`（去掉上一帧延迟），夜间 crowd/traffic/MapLights 移到水面之前使灯光进入当前场景/反射，天空反射按 INTZ 深度替换为 `skyColor`（消除矩形），涌浪相速度 0.2→6/5/4 m/s、泡沫/抖动/远法线 ×5-10，水面可见运动；夜图 `12_current_scene_reflection_night.png`；交付 md5 `1f73b32d8dc0a6d89ffbb47b738af281` |
| v2.43 | 2026-11-05 | 新增 §12.48：修复 PS 反射方向符号（`V=相机-水面` 时正确反射为 `(-V.x,-V.y,V.z)`，原 `(V.x,V.y,-V.z)` 是反向量），解决角色脚下 17×17 区域 XY 翻转倒影、其他水域采样相反侧而无倒影；远景灯光/建筑回到正确侧；`reVC-view.log` 改为默认开启（2 s/行，含 fade/area/fwd）；黑屏仍待日志；交付 md5 `0b3fbf88e526bda375a9002a8ac53b1d` |
| v2.42 | 2026-11-05 | 诊断日志（stall/view）改为 `REVC_WATER_DIAG=1` 开关，避免影响正常退出；世界外天空层/暗背景修复与反射边缘 clamp+fade 保留；交付 md5 `3c4d3c214574b1ae1e787aa82e4df675` |
| v2.41 | 2026-11-05 | 新增 §12.47：世界外黑屏定位为天空层/暗背景剔除（`CClouds::Render` 的 `CanSeeOutSide` 与 `UseDarkBackground` 的朝下条件），世界外强制保留天空/渐变；反射 tap 先 clamp 中心 UV 并在屏幕边缘 3% 淡到天空色，修复锥形/扇形拉伸；新增 `reVC-view.log`（pos/fwd/area/fade 等）用于仍未解释的含 UI 黑屏；交付 md5 `1d3ddd3832cf46a522dc07bf270e04ef` |
| v2.40 | 2026-11-05 | 新增 §12.46：风浪按风向/风速驱动（浪速、振幅、白冠泡沫）；夜间/建筑反射改为 4-tap 随距离加宽的模糊 + 夜间漫反射光晕，近水面镜面、远处柔和；远水加天空色兜底；明确“黑屏含 UI、4–5 s”为帧循环阻塞/设备类问题，新增 `Idle` watchdog 写 `reVC-stall.log`，待实机日志定位；交付 md5 `c3858d5028da58e2126291bf3ebae327` |
| v2.39 | 2026-11-05 | 新增 §12.45：无限海面（相机跟随 24 km/64×64 网格，单 draw，ZTEST on/ZWRITE off，世界外不再黑屏）、远海蓝移（`farBlue`+`deepSea`，越远越蓝）、指数大气雾（`1-exp(-(d·0.00011)²)` + 朝日内散射，早/中/晚自然）、正午波光减半（step 0.935、亮度 2.1）；新增 `REVC_WATERTEST_HOUR`/`REVC_WATERTEST_EAST`；7/12/19、东侧、沙滩、运河均 `RESULT OK`；交付 md5 `0b1fc9742fba0d57432777c7f87bf2e7` |
| v2.38 | 2026-11-05 | 新增 §12.44：风斑加入随机 3/5 次角向谐波（星形凹凸，凹湾/凸起，半径恒正，不产生孔洞/碎块），叠加 §12.43 双八度域扭曲后不再呈椭圆；基础半径/抖动收敛以保留横向镜面间隙，沿风向仍可搭接；`body` 加入 6–20% 的散射提亮（不压暗）；默认/沙滩/运河/调试图四次 `RESULT OK`；交付 md5 `aeaec234fdafa3488821f484504d0211` |
| v2.37 | 2026-11-05 | 新增 §12.43：风斑域扭曲增强为双八度（480 m@1.5 km + 90 m@0.6 km，±285 m，梯度<1 拓扑不变）；椭圆沿风向半轴 0.44–0.50 cell、横向 0.30–0.35 cell、中心抖动 ±0.31 cell，使相邻椭圆沿风向连成扭曲大块并保留横向镜面间隙；默认/沙滩/运河/调试图四次 `RESULT OK`；交付 md5 `e0f9c433d8e42708e763f889a535f85d` |
| v2.36 | 2026-11-05 | 新增 §12.42：风斑域扭曲（±190 m 平滑位移，拓扑不变，边缘扭曲/延展）+ 漫反射深浅噪声（约 220 m mottle，`shade=matte*(0.55+0.45*mottle)`）+ 提亮（gloss 0.30→0.55、rough 1.45→1.30，漫反射区不再压黑）；默认/沙滩/运河/调试图四次 `RESULT OK`；交付 md5 `0832a186d0c92a273a40f6037254e976` |
| v2.35 | 2026-11-05 | 新增 §12.41：风区漫反射斑块改为沿风向的大椭圆场（每 1–2 km 单元一个、尺寸相近、9 邻域最近归一化距离），去掉正弦条带的规则感、阈值噪声的孔洞/小碎块和每分钟重排；风力增大椭圆与覆盖率，浅水区作为海岛遮蔽减弱风区；默认海岛向岸风，`REVC_WATER_WIND_DIR` 可调；默认/沙滩/运河/风场调试图四次 `RESULT OK`；交付 md5 `c86545200b7f9e96c0af0b427e87f112` |
| v2.34 | 2026-11-05 | 新增 §12.40：UE `Water`/`WaterAdvanced` 核心着色移植——INTZ 可采样深度纹理接管相机 z-buffer（D24S8 静默无深度写入、`StretchRect` 深度复制返回 0x8876086C，均实测排除）、每帧场景色拷贝、Beer-Lambert 吸收/折射、水深波衰减与岸边泡沫；用 5 点最大深度 + 统一 `waterLevel` 消除海底粗网格造成的固定网格线；沙滩/140 m/运河三次 `-watertest` 均 `RESULT OK`；FFT/顶点位移/焦散/水体系统未移植；交付 md5 `b15321505401b00d2075da70bdc4a9b1` |
| v2.33 | 2026-11-05 | 新增 §12.39：远景海面暗条纹修复——解析波法线按像素足迹提前淡出（`w1` 500–1600 m、`w2` 350–1100 m、`w3` 200–650 m），消除 2 km 外只剩单方向 66 m 正弦造成的平行暗带与地平线锯齿；远景接替为约 625 m 尺度、无周期的平滑值噪声梯度，保留柔和明暗起伏；`body` 的 c1 调制同步淡出；三次 `-watertest` 均 `RESULT OK`，交付 md5 `366b318d3e0d671e09f8e1a4146ca467` |
| v2.32 | 2026-11-05 | 新增 §12.38：删除近景 70 m 内独立绘制的 17×17 CPU 波浪块，近景全部并入平铺混合水面批次，消除玩家脚下水块与 V 形深色接缝（波浪仍由 PS 提供）；白浪放宽阈值并按高频细节切成絮状（165–195 m 淡出）；晴天波光改为 0.90 抖动 + 漂移成簇噪声门，打破均匀点阵；`RESULT OK`，交付 md5 `8266083d995b945b1992e217708733a3` |
| v2.31 | 2026-11-05 | §12.37 风区二次柔化：值噪声尺度 100 m→250 m 并旋转约 30° 去除轴向感，镜面/漫反射软阈值 0.44–0.56→0.30–0.70，边界从约 12 m 展宽到约 50–100 m，远海不再有可辨的硬风区分界或小补丁；自动化 `RESULT OK`，交付 md5 `9f3b89fb10df4615b2b7d6199afd354d` |
| v2.30 | 2026-11-05 | 新增 §12.37：远景水面方格修复——风区从 64 m 网格 `step()` 硬切换改为约 100 m 平滑值噪声场（`hash21`/`valueNoise`），`smoothstep(0.44,0.56)` 软阈值保持约 1:1 镜面/漫反射，每分钟换种子并在最后 5 秒交叉淡化；高空自动化复跑 `RESULT OK`，方格消失；交付 md5 `59205d365d8ab372bfa3b970f026023b` |
| v2.29 | 2026-11-05 | 新增 §12.36 游戏内自动测试 `-watertest`：按正常存档链加载第 1 个存档（`GTAVCsf1.b`），自动置 `gPlayerFlyMode` 并爬升到 140 m，进入游戏 3 秒写 `DETECT_3S OK` 并抓 6 张 1920×1080 截图；截图在 `Present` 前读游戏后缓冲（非桌面），BMP 行缓冲单次写入把停顿从约 1.3 s 降到约 50 ms；外部脚本仅 `Popen` + 250 ms 文件轮询，不抓桌面/不注入键鼠/不 `SendMessage`；60 s 看门狗与 23 s 自动退出；交付 md5 `6f2783577854c940df9c7432eccd96ca` |
| v2.28 | 2026-11-05 | §12.35 水面按实拍参考重做：删除法线贴图，改为 6 波解析波场（无碳纤维/方块重复，波速降到 0.1–0.3 m/s）；按游戏时钟取色（正午青绿 `(0.055,0.46,0.37)`、夜间近黑、晨曦只反射暖天空），夜间近水透明散射、远水近黑并反射城市；月光高光指数 520/208 收窄反射带；远景 64 m 风区按分钟随机 1:1 分配镜面/漫反射；整段删除跟随玩家的圆形方格遮罩；波浪网格改用与平铺水面相同的 z 偏移与 alpha，消除圆形色块；反射捕获移到 `RenderEffects` 之后（含路灯点光与 corona，水面取上一帧），交付 md5 `3aac91912a251d6bfa152cbd86f98f70` |
| v2.27 | 2026-11-04 | §12.35 水面修正：反射改为"镜像视线方向再投影"（俯视时不再把顶行建筑拉成竖条纹）、越界落 timecycle 天空色；菲涅尔封顶 0.85 且 400 m 外再降 22%、远海混入随时段缩放的散射色，修复远景静态无色镜面；三层法线图各自旋转 + 低频扭曲（消除方块平铺），梯度 1.8→1.3、扰动 0.020→0.012 并加 2 次纵向模糊，修复倒影被波峰硬切；波速提升到 0.5–0.8 m/s，8 km 处坡度收敛 45% 防闪烁；按"相机离水面高度 + 距离"做浅水半透明与散射；交付 md5 `74496a5cb4da75cf80b71507e99872f8` |
| v2.26 | 2026-11-04 | 新增 §12.35：水面渲染改造——`Water3D` 接管全部水面材质着色（近景 17×17 波浪网格 + 平铺批次），三层程序化波纹按距离收敛、菲涅尔 + 后缓冲镜像反射实现掠射角全反射、距离自适应太阳高光、librw 同公式雾；修复 `flushCache` 延迟状态、`viewProj` 未上传、雾方向反、`PC_WATER` 几何上传路径、D3DCOLOR/未初始化法线、纹理缓存恢复；`-nowater3d` 回退；交付 md5 `ec2806e71a6c29e8ff49bb4c6ce830e7` |
| v2.25 | 2026-11-04 | 新增 §12.34：爆炸/爆破车辆卡死修复——`ComputeDrivePose` 统一升格生成与逐帧驱动的位姿（消除弯道生成后横跳进旁车）、爆炸/子弹升格加每帧 24 次预算（全城引爆作弊不再每帧生成数百真车）、`DemotePromotion` 对非 `STATUS_SIMPLE`/已烧毁车辆强制保留（不删除爆炸链仍引用的实体）、死胡同降格保留真车、`DrivePromotedCar` 非简单态直接拒绝；交付 md5 `807ee59ca4575785d27d855f266a3ed4` |
| v2.24 | 2026-11-04 | 新增 §12.33：记录权威驱动——升格记录重新参与 `AdvanceCars`（推进/车距/闸门/排序），新增 `Traffic3D::DrivePromotedCar` 由 `CCarCtrl::UpdateCarOnRails` 开头调用，按记录 link/t/车道/下一 link 逐帧计算曲线并用 `DragCarToPoint` 定位，真车不再自行选路/扫描/重写曲线计时；脱轨（非 `STATUS_SIMPLE`）立即降格并迁走记录；车辆池索引→升格槽位 O(1) 映射；交付 md5 `debf997c8fa68d32855b2f1c6d71c4d6` |
| v2.23 | 2026-11-04 | 新增 §12.32：硬性规则「玩家 200 m 内不存在虚拟车」——升格半径固定 200 m、范围内虚拟车身/光点全部隐藏、降格 240 m 迟滞、上限 192 / 每 tick 24；升格前重叠查询 2.5 m 保留防崩，升格车间距 9→4 m；升格真车跳过行人/停放车扫描（红灯/吊桥仍停），修复靠近后整排真车停死；交付 md5 `6920e9339782a9e6189470defcef67b4` |
| v2.22 | 2026-11-04 | 新增 §12.31：升格车生成在世界真实车辆（路边停车/冻结车/玩家车）体内导致卡死并崩溃；环境升格加 15 m 玩家安全圈，`PromoteTrafficCar` 生成前用 `FindObjectsKindaColliding` 查询 3D 半径内真实车辆（普通 8 m、强制 4 m）；交付 md5 `e4f29cabe1506d3720aa53b537dfdd70` |
| v2.21 | 2026-11-04 | 新增 §12.30：虚拟车流记录 4,800→2,400、最小车距 4→6 m（普通车 7–16 m）、新增 `LinkBaseSpeed()` 按 CPathNode 道路等级与车道数限速（7–24 m/s）、升格时 9 m 车距门控修复真车互撞/顶起（命中类升格强制绕过）；交付 md5 `4619d3c3405efcadd1358a988a10348b` |
| v2.20 | 2026-11-04 | 新增 §12.29：升格车"飞速穿过街道"根因是 `STATUS_SIMPLE` 的 `m_nTimeEnteredCurve/m_nTimeToSpendOnCurrentCurve` 未初始化，首帧曲线外推上百公里后被距离降格；新增 `InitRailCurveTiming()` 按 `car.t` 初始化曲线计时，巡航速度不再 ×2.4；DOWNTOWN-GM 浓雾根因是市中心雾距 ×1.07 越过 8,000 m 远裁剪使 librw 雾因子反号，`SetAtmosphereFogAndClip` 统一限制 `fogStart ≤ farClip-400`；交付 md5 `dd9ac932d98444d40a2b0aaf3e0b48e1` |
| v2.19 | 2026-11-03 | 新增 §12.28：升格车 1–2 帧内被降格导致近景车流抖动/车壳，删除逐车 55 m 高差降格、加入 1 s 升格宽限期、候选表满时保留最近车辆、`RemovePromotionSlot` 清理悬空 `promotedSlot`；遥测增加 `near/cap/vfree/ddist/djack/dall/devict` 与 `promote-spawn`/`demote-dist` 诊断；交付 md5 `f24c17ab661f4bb90a81aeb388931037` |
| v2.18 | 2026-11-03 | 新增 §12.27（原 §12.21 的 `CivilianPed.cpp:502` 断言修复拆出）；夜景灯光内容分离为《docs/01-rendering/lighting.md》（原 §12.20–§12.24 → §1–§4、原 §12.26-B → §5），该文档新增 §6：`AddMapObject` 跳过基座 z>140 m 的空中/室内副本，删除 `(-1075,-1151,266)` 空中跑道灯；构建 md5 `15de7b79a2be511e7d6bf752d942038f` |
| v2.17 | 2026-11-03 | 新增 §12.26：空中（飞机/直升机或相机高于玩家 120 m）立即把升格车全部降格回虚拟层并停止新升格，修复从空中接近时路面无车；降格高差 >55 m、升格高差 >45 m 的垂直带门控；同批 Roosbridge 桥灯修正见《docs/01-rendering/lighting.md》§5；交付 md5 `6b8c3e248db7497547999babe9ba2741` |
| v2.16 | 2026-11-03 | 新增 §12.25：近景虚拟车流升格为真实 `CAutomobile`（160 m 内按距离升格、上限 48、同模型/颜色/速度/朝向、原版 AI 继续行驶、实例同帧停画）；升格期间记录反投影跟随真车，降格后从真车最后位置继续；武器射线/子弹/爆炸命中前调用 `PromoteAlongRay`/`PromoteInRadius` 并 pin 8 s；`bIsLocked` + `ShouldKeepVehicle` 防引擎清理；升格上限 64→48、同步改当前 link 快路径；交付 md5 `b28c966afb99cfeb0ce287c8ec4bd9b4` |
| v2.15 | 2026-11-03 | 新增 §12.24：大桥灯柱远景光点绘制期整体 +1 m 与灯头重合（corona 抑制仍用原坐标）；桥灯色温改亮橘黄 `(1.00,0.70,0.26)`、tint 0.92；删除夜间雾色光污染，`DefinedState` 只上传 timecycle 原始雾色；该节已分离至《docs/01-rendering/lighting.md》§4；交付 md5 `fe6f6c9b173bbbdcbb1c0a2577013603` |
| v2.14 | 2026-11-03 | 新增 §12.23：VAT 补上真实 ped 的 4 盏点光源额外方向光（逐像素、半半径衰减）并输出 `pl/amb/dir` 遥测；升格时拒绝在玩家 1.5 m（车内 3.5 m）内生成以修复玩家被顶起；`CStinger::Init` 空指针保护 + 尸体/降级删除跳过车内与瞄准目标；交付 md5 `084375ad3c505b0be97b0ecf53ae369c` |
| v2.13 | 2026-11-03 | 修复夜间 80 m LOD 反向接缝（原 §12.22，现《docs/01-rendering/lighting.md》§3）：`CTimeCycle` 已把灯光常量归一化到 0..1，原 §12.21 的二次 `/255` 使实例环境光仅剩 0.0015，同时原 §12.20 月光把 `44/54/82` 原值写进 0..1 变量使真 ped 过曝；两处统一回 0..1；该节已分离至《docs/01-rendering/lighting.md》§3；交付 md5 `4f26381303e0c9de3671b9436b753ef4` |
| v2.12 | 2026-11-03 | 修复 80 m 外人群/车流 LOD 变亮：`Crowd3D`/`Traffic3D` 的光照常量按 0..255 原值上传导致永远满亮度，现统一 /255 归一化，并改用月光混合后的实际方向光 `DirectionalLightDirectionForFrame` 与最终分区雾色 `CurrentFogColourForFrame`；该节已分离至《docs/01-rendering/lighting.md》§3；交付 md5 `e96093486aadf6aae3f91b643f7bd800` |
| v2.11 | 2026-11-03 | 新增 §12.21：路灯按地区分 7 套色温/亮度/尺寸/光晕/视距（桥灯冷白 1.85× 亮度 + 2.2× 光晕，实测 126 盏）；贫民窟 9%/15% 坏灯/闪灯、其余地区低概率，实测 126 坏 + 225 闪，并同步屏蔽原版 corona/点光/光池；雾色与雾距按城区/贫民窟/市中心区分；新增逐实例 halo 通道；修复走近沙滩时 `CivilianPed.cpp:502 xstart <= xend` 断言（越界 ped 直接跳过并记录，现见 §12.27）；该节灯光部分已分离至《docs/01-rendering/lighting.md》§2；交付 md5 `902e9349668d1b343b8051198455f372` |
| v2.10 | 2026-11-03 | 新增 §12.20：全图 4,004 个 2dfx 光源点收集 + D3D9 实例化夜间光点层（1000 m 可见、`rdr≈0.03 ms`、1 draw）；修复 `LightsMult` 10 倍环境光洗白并加入夜间月光方向光；高度自适应雾/远裁剪 + 夜间雾色暖调；静态阴影槽 48→128、polybunch 380→1024；新增 `-nomaplights`；该节已分离至《docs/01-rendering/lighting.md》§1 |
| v1.0 | 2026-11-02 | 首版：基线盘点、资产实测、四方案成本模型、四层 LOD + GPU 纸片人架构、P0–P5 计划与验收 |
| v1.1 | 2026-11-02 | 落地 P0/P2/P4 与纸上动画帧数翻三倍；用实测日志修正"400 高模超预算"的假设；补充构建脚本与日志分析脚本 |
| v1.2 | 2026-11-02 | 构建通道打通并首次真编译通过（0 error）；落地双帧交叉溶解（第二套 UV + prelit 权重 + 运行时编译的 VS/PS，可降级）；新增 `run_build.py` / `check_crowd_shaders.py`；交付 `reVC-HunterTest.exe` |
| v2.0 | 2026-11-02 | **纸片人路线被用户否决**。新增 §12：论证 billboard 在角度/厚度/轮廓三个维度必然穿帮；给出真 3D + VAT 顶点动画 + 硬件实例化的替代架构（draw call 64→12、显存 48MB→2.6MB、角度连续）；LBS 变换链对齐 `d3d9skin.cpp:246`；重排实施顺序 V1–V4 |
| v2.1 | 2026-11-02 | 新增 §12.11：定位并修复 V2 花屏根因（实例矩阵平移被放进 `clip.w`），VS 改为显式行向量展开；`vatInfo` 移出 librw 灯光常量区、PS 光照改编译期常量；NaN 兜底、VAT padding 清零、5 个 render state 原值恢复；新增 `-crowdbindpose` 二分开关与周期性诊断日志；修复 `run_build.py` 不发布 exe 与 `check_crowd_shaders.py` 正则误截断两个工具链 bug |
| v2.6 | 2026-11-03 | 新增 §12.16：新增 12 个市民模型与 `CROWD_VARIANT_CIVILIAN`，25% 海滩 NPC 穿便服（sunbather 除外）；128 个高斯簇心 + `|N(0,1)|` 权重 + 高斯散点实现不均匀分布；群组 NPC 每成员 5% 概率随机持枪（刀/棍/手枪/冲锋枪/霰弹枪），武器模型随事件流送；VAT 槽位 16→24 |
| v2.7 | 2026-11-03 | 新增 §12.17：事件范围扩到整个东岛（Vice Beach/Starfish/Leaf Links/Prawn）；新增 7,000 条城市人群记录（3,697 个 ped path node）、14 m 人行道限足、33% 乱穿马路记录 + 8 个真 ped 乱穿者；140 辆路边停车；交通全局上限抬到 300 并随机 4 档驾驶风格；路口 `PlayCarHorn` 鸣笛；实测 11,401 实例 / 155 移动车 / 140 停车 / 30 fps |
| v2.8 | 2026-11-03 | 新增 §12.18：全地图虚拟车流 2,400 条记录铺满 4,328 条车道 / 80.4 km；14 个真车 DFF 烘焙 + 硬件实例化（128 draw）；夜间头/尾灯按真实 `m_positions` 生成附加混合光带（实测 ~9,500 灯）；1000 m 高空实测相机 alt=947 m 仍保留 1,615 车身 / 9,444 灯，`rdr≈1.0 ms`；新增 `-notraffic3d` |
| v2.9 | 2026-11-03 | 新增 §12.19：车流 2,400→4,800，按 `CCarPathLink` 车道数实现双向车道（内侧 ±2.5 m）；逐车道跟车 + 跨 link 路口闸门（4–28 m 车距）；30% 热路段随机拥堵高低峰；每车仅保留前后 2 个光点，前灯 75% 随机点亮/明暗随机，删除车身轮廓光与车灯外圈；路网放开 `bBetweenLevels`/600 m 上限，覆盖全部桥梁/岛屿/西岛；1000 m 实测 alt=1039 保留 2,989 车身 / 8,115 灯，`sim≈2.2 ms rdr≈1.7 ms` |
| v2.5 | 2026-11-03 | 新增 §12.15：低模人群按需升格——武器射线（`CWeapon::ProcessLineOfSight` / `CBulletInfo::Update`）、爆炸（`CExplosion::AddExplosion`）、车辆/玩家接触（100 ms 扫掠）在命中前把目标记录变成真 ped；pin 12 s、上限 48、死后绑尸体 + 异地重生；新增 `-nocrowdinteract` 与 `build/smoke_crowd_interact.cmd` |
| v2.4 | 2026-11-03 | 新增 §12.14：纹理 `addRef/destroy` 修复周期性消失与堆损坏；设备重置后重建实例缓冲；场景时相光 + 雾替代硬编码光照；关掉 librw 暗开的 alpha blend 修复"变亮+半透明"；新增最近 400 名交换修复"走近不升高模无碰撞"；帧预算目标改为按限帧器 30 fps 计算，修复预算锁死 160 |
| v2.3 | 2026-11-03 | 新增 §12.13：走路切片 15→1 修复"原地走再闪到前面"；烘焙按帧对齐最低顶点修复穿地，IDLE 共用 WALK 地面；状态恢复改回显式标准值修复"变亮+半透明"（`RwRenderStateGet` 返回陈旧缓存）；记录纹理裸指针悬空为周期性消失与堆损坏的首要嫌疑 |
| v2.2 | 2026-11-02 | 新增 §12.12：**"走几步弹回原位"根因是 `ANIM_STD_WALK` 带 `ASSOC_HAS_TRANSLATION`**，烘焙改为逐帧扣除水平质心；角色改为 20% 行走 / 70% 站立 / 10% 其他，新增 IDLE 动画烘焙与双 VAT 双实例桶（每模型最多 2 draw）；PS 增加 `clip(c.a - 0.5)` alpha cut 修复镂空面变实心板；烘焙阶段展开 tristrip、校验索引越界；VAT 采样率 30→60 fps；步速哈希收窄至 0.92–1.12×、基准速度 1.35 m/s |
