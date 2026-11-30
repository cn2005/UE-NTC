# 方案 A 技术规格：实时渲染标准基线（UE 5.8 VT Page Producer）

> 状态：**v0.3.0 已封版**（PA1–PA5 已拍板；M0/M1/M2 单资产 RenderDoc 验收与 `DerelictCorridor` 全场景 126 套同口径 Win64 Shipping 对拍已全部闭环）  
> 日期：2026-11-30  
> 所属基线：**方案 A — 实时渲染标准基线（Real-Time Rendering Baseline）**  
> 关联文档：[双基线架构与权衡](./NTC-UE-VT-Routes-And-Tradeoffs.md) · [总规格](../NTC-UE-Spec.md) · [v1 On-Load VT 实测](../On-Load/NTC-UE-OnLoad-VT-Benchmark.md) · [方案 B 规格（离线渲染）](./NTC-UE-PlanB-Offline-Spec.md)  
> 目标环境：UE 5.8.4 源码构建、Windows x86_64（Win64）、D3D12 RHI、LibNTC `v0.10.1-beta`；目标硬件画像为 RTX 3060 / 4060、RX 6600–7600 级别 8 GB 主流独显（1080p–1440p @ 60 FPS）

---

## 0. 先给上下文：本规格涉及的新概念

| 术语 | 英文原名 | 一句话定义 |
| :--- | :--- | :--- |
| **缺页推理** | Inference on Feedback | 不在加载时整图解压，也不在每帧像素着色器里跑 MLP；仅当 UE VT Feedback 报告某虚拟页缺失时，按页调度一次 GPU 推理。 |
| **物理组** | Physical Group | UE VT 中共享同一份页表 UV 映射的多个纹理层分组（如 BaseColor + Normal + ORM 同步缺页、同步淘汰）。 |
| **瓦片边界** | Tile Border（`TileBorderSize`） | 每个 VT 物理页四周额外多算的一圈像素（典型 4 px），用于保证硬件双线性/各向异性过滤跨页不出现接缝。 |
| **UAV 格式别名** | UAV Format Aliasing | D3D12/UE RHI 允许把 `PF_BC7` / `PF_BC4` 物理池纹理以 `PF_R32G32B32A32_UINT` / `PF_R32G32_UINT` 视图绑定为 UAV，让 Compute Shader 直接把压缩后的 BCn 块写进物理池，免一次 GPU Copy。 |
| **融合 Mip 层** | Fused Mip Levels | LibNTC 用同一张较低分辨率的 Latent 图像同时表达相邻多级颜色 Mip（通过 `GetFusedMipLevels` 查询），因此同一块 Latent 可服务多级 VT 缺页。 |

---

## 1. 产品定位、目标与非目标

### 1.1 核心定位

方案 A 旨在打破 [v1 On-Load VT 实测](../On-Load/NTC-UE-OnLoad-VT-Benchmark.md) 暴露的「保留 VT 没收益 vs 关掉 VT 显存与加载雪崩」死局：

- **真正解决的问题**：在广泛使用 Streaming Virtual Texture（SVT）的现代 UE5 实时项目中，**拿走 50%+ 的磁盘包体压缩收益**（同时省去传统 VT 磁盘瓦片 Border 冗余），并**完整保住原生 UE VT 的 60 FPS 渲染帧率、硬件各向异性过滤与平稳显存曲线**。
- **诚实边界（底线声明）**：方案 A 的物理页池最终存放的是标准 BCn（或未压缩 RGBA）页，外加少量常驻/按需 Latent + Weights 缓冲；**不得宣称方案 A 比原生 UE SVT 更省显存**。稳态显存的验收目标是「持平或仅有界微增（由 Latent/Weights 与 transient scratch 决定）」，而非低于原生 VT。

### 1.2 Must（必须达成）

| ID | 要求 |
| :--- | :--- |
| A-M1 | 完整接入 UE 5.8 原生 VT Feedback、Page Table、Physical Pool 预算与 LRU 页淘汰；**不得绕开 VT 系统私建第二套页表或物理池**。 |
| A-M2 | 仅对当前缺页请求（`vLevel`, `vAddress`, `LayerMask`）执行有界页级 GPU 推理（含 `TileBorderSize` 边界），禁止首次可见时解码整套纹理或全 Mip 链。 |
| A-M3 | 一次缺页推理同时产出该 `UNTCTextureSet` 的全部所需 PBR 通道层，避免 BaseColor / Normal / ORM 各自重复运行 MLP。 |
| A-M4 | 页驻留后，BasePass / Nanite / Deferred 材质走**100% 原生硬件 VT 采样与各向异性过滤**；**零每帧像素着色器 MLP 开销，零 STF，零全局材质着色器污染**。 |
| A-M5 | 复用 L0 资产 `UNTCTextureSet`（`.ntc` `FByteBulkData`、语义表、源签名），不破坏 v1 On-Load 插件在未打补丁引擎上的独立运行能力。 |
| A-M6 | 全链路在 UE 主 D3D12 设备与 RDG（`FRDGBuilder`）内完成：禁止独立第二个 D3D12 设备、禁止 CPU Readback、禁止任意 worker 线程直接调用 RHI。 |
| A-M7 | 引擎源码补丁最小化、可独立开关（CVar + 编译宏）、文档化补丁清单，可与原生 SVT（`A_Std_VT`）同场景同机对照评测。 |

### 1.3 Non-Goals（首版非目标）

- 不处理 Runtime Virtual Texture（RVT，如地形实时烘焙输出）转 NTC。
- 不解决硬件光追 / Path Tracer 次级光线无 VT Feedback 的问题（该场景归属[方案 B](./NTC-UE-PlanB-Offline-Spec.md)）。
- 不支持移动端、非 DX12 RHI、运行时压缩/训练、Mixed 动态切换。
- 不把 Latent 直接存进 VT 物理池做逐像素推理（该合体形态归属未来 Phase C）。

---

## 2. 总体架构与数据流

```text
[离线/编辑期 - 复用 L0]
  源 PBR 贴图组 → Editor CUDA 训练 → UNTCTextureSet (.ntc FByteBulkData + 语义表)
  （可选：若采用 LibNTC BC7 Mode Buffer，Cook/训练期可评估是否存储加速表）
                                        │
                                        ▼
[运行时 - 首次注册（轻量化，不解 BCn）]
  UNTCVirtualTextureSet / UNTCVirtualTextureProxy (UTexture 子类, MCT_TextureVirtual)
        │  InitRHI()
        ├─► 解析 .ntc 头 (CreateTextureSetMetadataFromStream)
        ├─► 创建共享 Latent Texture2DArray (B4G4R4A4) + Weights ByteAddressBuffer（按需/LRU 或全 Latent 常驻）
        └─► GetRendererModule().RegisterVirtualTextureProducer(ProducerDesc, FNTCVirtualTextureProducer)
                                        │
                                        ▼
[运行时 - 每帧渲染（零额外 Shader 开销）]
  标准材质 VT TextureSample ──► UE 原生 VT Page Table & Physical Pool 采样
        │ (Page Miss)
        ▼
  UE VT Feedback ──► FVirtualTextureSystem
        │
        ├─► 1. RequestPageData(LayerMask, vLevel, vAddress, Priority)
        │       └─► 检查所需 neuralMip / neuralMip+1 Latent 是否已上传 GPU
        │           · 已就绪 → 返回 EVTRequestPageStatus::Available
        │           · 需异步 IO/GDeflate 解压上传 → 投递后台任务，返回 Pending / Saturated
        │
        ├─► 2. ProducePageData(..., RequestHandle, TargetLayers[])
        │       └─► 将 (vLevel, vAddress, LayerMask, TargetLayers[]) 入队至 FNTCVirtualTextureFinalizer
        │
        └─► 3. FNTCVirtualTextureFinalizer::Finalize(FRDGBuilder& GraphBuilder)
                ├─► Pass 1 (RDG Compute): NTC 页级 MLP 推理（单次覆盖 tileSize + 2*border）
                │       └─► 输出各层瞬态 RDG 纹理（PF_R8G8B8A8 / PF_G8，仅 136×136 级）
                ├─► Pass 2 (RDG Compute): GPU 块压缩写入 TargetLayers[i].PooledRenderTarget
                │       └─► 编码为 PF_BC7 / PF_BC5 / PF_BC4（优先 GRHISupportsUAVFormatAliasing 直写）
                └─► UE 原生 Page Table 更新与物理池发布
```

---

## 3. 核心设计细化（基于 UE 5.8.4 与 LibNTC `v0.10.1-beta` 源码）

### 3.1 资产与材质绑定形态（如何不改材质就能多槽共享单次推理？）

UE 5.8 的 `UVirtualTextureAdapter`（`VirtualTextureAdapter.cpp`）证明了：`UTexture` 子类只要返回 `GetMaterialType() == MCT_TextureVirtual`、`IsCurrentlyVirtualTextured() == true`，并在 `CreateResource()` 返回 `FVirtualTexture2DResource` 子类，就可以**直接插进现有材质实例（MIC/MID）的标准 Virtual Texture 采样参数槽**，无需新建材质表达式或改动任何材质图。

但存在一个已实证的 UE 5.8 约束：
- `MaterialRenderProxy.cpp:436-437` 在构建材质 VT Stack 时硬编码了 `VTDesc.ProducerLayerIndex[LayerIndex] = 0u;`。
- 若一套 `UNTCTextureSet` 包含 3 张 PBR 贴图（Layer 0=BaseColor、Layer 1=Normal、Layer 2=ORM），直接用 3 个代理 `UTexture` 指向同一个 `FVirtualTextureProducerHandle` 会全部读到 Layer 0。

**架构设计**：
- **核心共享对象**：`FNTCVirtualTextureProducer`（实现 `IVirtualTexture`），每个 `UNTCTextureSet` 注册 **1 个**多图层 Producer：`NumTextureLayers = K`（如 3），`NumPhysicalGroups = 1`，`PhysicalGroupIndex[0..K-1] = 0`，使所有 PBR 槽位在 UE VT 内部绑定在同一物理组，缺页请求自然合并为一次 `ProducePageData` 调用。
- **槽位代理贴图**：`UNTCVirtualTextureLayer`（轻量 `UTexture` 子类，只持有一个 `TObjectPtr<UNTCTextureSet>` 与 `int32 SlotIndex`，几乎零磁盘体积），用于填入 `MI_*_NTC` 的 BaseColor / Normal / ORM 参数槽。
- **最小引擎补丁（2 处）**：
  1. `FVirtualTexture2DResource`（`TextureResource.h`）新增虚函数 `virtual uint8 GetProducerLayerIndex() const { return 0u; }`；
  2. `MaterialRenderProxy.cpp:437` 改为 `VTDesc.ProducerLayerIndex[LayerIndex] = VirtualTextureResourceForLayer->GetProducerLayerIndex();`。

### 3.2 坐标映射、Mip 语义与跨页 Border 处理

对照 `VirtualTextureAdapter.cpp:346-358` 与 `ntc.h:1032-1037`：

1. **虚拟页到像素矩形的精确映射**：
   - 从 bit-interleaved `vAddress` 经 `FMath::ReverseMortonCode2_64` 解出 `(TileX, TileY)`；
   - 该 `vLevel` 下的纹理尺寸为 `MipW = max(ImageWidth >> vLevel, 1)`、`MipH = max(ImageHeight >> vLevel, 1)`；
   - 包含四周边界的源像素区域（`pSrcRect`）为：
     - `Left = TileX * TileSize - TileBorderSize`
     - `Top  = TileY * TileSize - TileBorderSize`
     - `Width = Height = TileSize + 2 * TileBorderSize`（典型 `128 + 2*4 = 136`）
   - 写入物理池目标位置为 `DestPos = (TargetLayer.pPageLocation.X * PhysicalTileSize, TargetLayer.pPageLocation.Y * PhysicalTileSize)`。
2. **越界 Border 像素处理**：
   - 当 `Left < 0`、`Top < 0` 或超出 `MipW/MipH` 时，页级推理 Compute Shader 按材质 Wrap/Clamp 规则对 `texel` 取模（Wrap）或钳位（Clamp）后再送入 `NtcSampleTextureSet`；因为 Latent 纹理采样器本身为硬件 `AM_Wrap`，无缝贴图在边界处可天然保持周期连续。
3. **Mip 语义一致性**：
   - NTC 训练时已对完整 Mip 链（最多 16 级）联合监督，`NtcTextureSetConstants.colorMips[vLevel]` 直接给出该 `vLevel` 对应的 `(neuralMip, positionLod, positionScale)`；
   - 页级推理直接以 `mipLevel = vLevel` 评估 MLP，**严格等价于 NTC 原生 Mip 分布**，不做粗糙的从 Mip 0 双线性下采样替代。
   - 当 `vLevel` 对应的 `MipW < TileSize`（尾部小 Mip）时，按 UE VT 约定填充有效区并 Clamp 尾部像素，保证 `bPersistentHighestMip = true` 的最高 Mip 常驻页正确。

### 3.3 GPU 推理与块压缩双 Pass 设计（RDG 管线）

在 `FNTCVirtualTextureFinalizer::Finalize(FRDGBuilder& GraphBuilder)` 中，对本帧收集的 `Tiles` 批次执行：

1. **Pass 1：页级 NTC MLP 推理（`FNTCPageDecompressCS`，UE `FGlobalShader`）**
   - 为什么优先用 UE `FGlobalShader`（封装 `Inference.hlsli` DP4a 逻辑）而非直接喂 LibNTC 预编译 DXIL 字节码（`MakeDecompressionComputePass`）？
     - **RDG 原生集成**：无需绕过 RDG 手动管理 D3D12 Root Signature、Descriptor Heap、Resource Barrier 与 PSO 缓存；
     - **完全可控的边界与通道打包**：直接在同一个 Compute Dispatch（每页 `ceil(136/8) × ceil(136/8) = 17×17 = 289` 个 ThreadGroup）里完成 Wrap/Clamp 边界处理、色彩空间解码（`NtcConvertChannelToLinearColorSpace`）、Normal XY/XYZ 重建与 ORM 通道重排，输出到 `K` 张 `136×136` 瞬态 RDG 纹理（`PF_R8G8B8A8` / `PF_G8`）。
     - 注：LibNTC 预编译 DXIL（`MakeDecompressionComputePass`）保留为备选路径（见开放决策 PA2），用于对照精度与性能。
2. **Pass 2：页级 GPU BCn 块压缩（写入 `TargetLayers[i].PooledRenderTarget`）**
   - 直接复用 UE 5.8 内建的 **`FCopyCompressCS`**（`CopyCompressShader.h` / `VirtualTextureAdapter.usf`，已支持 `PF_BC7` / `PF_BC5` / `PF_BC4` / `PF_DXT1` / `PF_DXT5`）与 `GRHISupportsUAVFormatAliasing` 路径，将瞬态 `136×136` 解压结果压缩并直写物理池槽位（每页仅 `34×34 = 1,156` 个 4×4 块，`ceil(34/8)² = 25` 个 ThreadGroup）。
   - **画质与速度对照项**：UE 内建 `FCopyCompressCS` 的 BC7 编码器偏实时快速模式；若实测出现明显块压缩画质损失，可在 M2 阶段评估接入 LibNTC `MakeBlockCompressionComputePass`（带或不带 BC7 Mode Buffer）做画质/耗时对照。

### 3.4 Latent 纹理格式与驻留策略

1. **Latent 格式（已实证坑点）**：
   - LibNTC Latent 固定为 `DXGI_FORMAT_B4G4R4A4_UNORM`，而 UE 5.8 `EPixelFormat` 缺失 `PF_B4G4R4A4`；
   - **推荐方案**：最小引擎补丁注册 `PF_B4G4R4A4`（`PixelFormat.h` + `PixelFormat.cpp` + `D3D12RHI` 映射至 `DXGI_FORMAT_B4G4R4A4_UNORM`），保留 **1× 显存占用与免费硬件双线性过滤**（详见开放决策 PA1）。
2. **Latent 数据流送与驻留预算**：
   - `.ntc` 内部经 `GetLatentTextureFootprint(latentMipLevel, arrayLayer, ...)` 按 `(neuralMip, arrayLayer)` 分段存储（可选 GDeflate 压缩）。
   - **分层驻留策略**：
     - **M1 原型**：允许活跃 `UNTCTextureSet` 的全部 Latent Mip + Weights（9.5 KB）常驻 GPU，测出精确基准显存（一套 2K 5 通道 PBR 贴图的全部 Latent + Weights 约 **2.5 MB**，124 套全常驻约 ~250–300 MB，需按实际场景实测）；
     - **M2 生产级预算**：引入 **Latent LRU Cache（按 `neuralMip` 粒度按需加载）**——高 Mip（粗分辨率）常驻，细 `neuralMip 0/1` 仅在收到对应 `vLevel` 的 `RequestPageData` 时由后台线程经 `IContext::DecompressBuffer` 解压并异步上传，受全局 CVar 显存上限（如 `r.NTC.VT.LatentCacheMB`）约束淘汰。
   - **Transient Scratch 预算**：每帧受 `r.NTC.VT.MaxPagesPerFrame`（如默认 8–16 页）节流；单页 3 层 `136×136×4B` 瞬态 RDG 纹理仅 **~222 KB**，即使并发 16 页也仅 **~3.5 MB**，由 RDG Transient Allocator 自动复用回收。

---

## 4. 运行时生命周期、并发与错误降级

1. **并发与线程契约**：
   - `RequestPageData` / `ProducePageData` / `Finalize` 均严格运行在 UE Render Thread；
   - 后台线程仅执行磁盘/BulkData 读取与 CPU GDeflate 解压（`IContext::DecompressBuffer`），产出的中间 CPU 缓冲通过无锁队列或 Render Command 交给 Render Thread 上传；
   - 若本帧超过 `r.NTC.VT.MaxPagesPerFrame` 或 Latent 正在加载，则 `RequestPageData` 返回 `EVTRequestPageStatus::Saturated` 或 `Pending`，绝不阻塞渲染线程。
2. **生命周期与防泄漏**：
   - `UNTCVirtualTextureLayer` 销毁时释放对共享 `FNTCVirtualTextureProducer` 的引用计数；仅当引用归零时调用 `ReleaseVirtualTextureProducer` 并经 Render Thread Fence 释放 Latent/Weights GPU 资源；
   - 支持 PIE 反复进出、关卡切换、热重载与 `FlushVirtualTextureCache`；
   - 设备丢失（Device Lost）或初始化失败时，`RequestPageData` 返回 `EVTRequestPageStatus::Invalid`，不死锁 VT 请求队列。
3. **能力探测与降级**：
   - 启动时探测：Win64 + D3D12 RHI + SM 6.4+（DP4a）+ `PF_B4G4R4A4` 支持 + `libntc.dll` 可加载；
   - 能力不足或资产缺失 `.ntc` 时，遵循 D8 降级策略（见开放决策 PA5），输出含资产名、阶段、RHI 与原因的 `LogNTC` 诊断日志。

---

## 5. UE 5.8 源码补丁清单（严格受控）

所有引擎补丁均由编译宏 `WITH_NTC_VT_PRODUCER` 与运行期开关 `r.NTC.VT.Enable`（默认可控关闭）护栏保护：

| 补丁点 | 目标文件（UE 5.8.4） | 改动内容 | 必要性 |
| :--- | :--- | :--- | :--- |
| **P-A1** | `Core/Public/PixelFormat.h`、`Core/Private/PixelFormat.cpp`、`D3D12RHI/Private/D3D12RHI.cpp` | 注册 `PF_B4G4R4A4` 并映射 `DXGI_FORMAT_B4G4R4A4_UNORM` | 若 PA1 选原生格式则必须；若选 `PF_R16_UINT` 软件双线性则可省 |
| **P-A2** | `Engine/Public/TextureResource.h`、`Engine/Private/Materials/MaterialRenderProxy.cpp:437`、`Engine/Private/Texture2D.cpp:1865`、`Renderer/Private/VT/AllocatedVirtualTexture.cpp:50`、`Renderer/Private/VT/VirtualTextureSystem.cpp:2400` | `FVirtualTexture2DResource::GetProducerLayerIndex()` 虚函数（默认 `0u`）；`MaterialRenderProxy` 与 `AcquireAllocatedVT` 透传该层号；`FAllocatedVirtualTexture` 按 Producer 物理组内实际槽位计算 `PhysicalTextureIndex`；`VirtualTextureSystem` 允许子集材质栈跳过未请求且未驻留的物理组 | **必须**（否则多槽材质无法共享单次页级 MLP 推理，且单层/子集 VT Stack 会错读 `PhysicalSpace[0]` 或触发 `pAddress != ~0u` 断言） |
| **P-A3** | 新增模块（插件内 `NTCVTProducer` 或引擎模块，见 PA4） | `UNTCVirtualTextureLayer`、`FNTCVirtualTextureProducer`、`FNTCVirtualTextureFinalizer`、`FNTCPageDecompressCS` | 核心业务实现，不污染现有引擎文件 |

> **零改动保证**：不修改 BasePass 像素着色器、不修改 `HLSLMaterialTranslator`、不修改 `MaterialTemplate.ush`、不修改全局 Shader 变体数。

---

## 6. 开放决策（已拍板）

| ID | 决策项 | 候选方案 | 权衡与最终拍板 |
| :--- | :--- | :--- | :--- |
| **PA1** | Latent 纹理在 UE RHI 的像素格式 | 1. 引擎补丁注册 `PF_B4G4R4A4`<br>2. 上传到 `PF_R16_UINT` + Shader 手动 4-tap 双线性解包<br>3. CPU/GPU 展开为 `PF_B8G8R8A8` | **已选 1（`194b3c3` 落地）**：导出补丁 `patches/P-A1-PF_B4G4R4A4.patch`，1× 显存 + 免费硬件双线性过滤。 |
| **PA2** | 页级 MLP 推理着色器来源 | 1. UE `FGlobalShader`（封装 `Inference.hlsli` DP4a）<br>2. 直接调用 LibNTC 预编译 DXIL（`MakeDecompressionComputePass`） | **已选 1（`194b3c3` 落地，`8252bb3` 升级多图层）**：通过虚拟 `.ush` 注入 `Inference.hlsli`，与 `FRDGBuilder` 原生集成。 |
| **PA3** | 物理池格式与 GPU 块压缩路径 | 1. BCn 物理池 + UE `FCopyCompressCS`<br>2. BCn 物理池 + LibNTC `MakeBlockCompressionComputePass`（可选 Mode Buffer）<br>3. 未压缩 `PF_B8G8R8A8` 物理池 | **已选 1 起步（`8252bb3` 落地，支持 `r.NTC.VT.UseBlockCompression 0` 回退 3 作基准对照）**：M2 画质实测后视情况决定是否对照 2。 |
| **PA4** | 方案 A 代码载体位置 | 1. 保留在 `Plugins/NTC` 新增 Runtime 模块 + 2 处极小 Engine patch<br>2. 放进 `Engine/Source/Runtime/NTCRendering/` | **已选 1（`194b3c3` 落地）**：新增 `Plugins/NTC/Source/NTCVTProducer` 模块 + P-A1 / P-A2 两处最小补丁。 |
| **PA5** | 能力不足/不支持时的降级策略（对应总规格 D8） | 1. 仅当保留源图时回退原生 SVT，否则明确报错拒绝<br>2. 自动回退 v1 On-Load<br>3. 始终拒绝报错 | **已选 1（`194b3c3` 落地）**：`FNTCVTCapabilityPolicy` 显式门控，严禁静默回退 On-Load。 |

---

## 7. 小步里程碑与作者可验证停点

| 里程碑 | 状态 | 目标 | 作者可独立验证的停点 |
| :--- | :--- | :--- | :--- |
| **M0：单页 RDG Spike** | **已完成（`194b3c3` + RenderDoc 验收通过）** | 打通 P-A1 + 单层 `UNTCVirtualTextureLayer` + 未压缩 `PF_B8G8R8A8` 物理池；1 套 2K PBR Albedo 接入标准 VT 材质 | 编辑器视口实时漫游，用 `r.VT.Borders 1` 可见页流送与淘汰正常，RenderDoc 抓帧确认无 CPU Readback 且仅缺页帧触发 `FNTCPageDecompressCS` |
| **M1：多层共享推理 + GPU BCn 入池** | **已完成（`8252bb3` + RenderDoc 验收通过）** | 合入 P-A2（`GetProducerLayerIndex` + `AllocatedVirtualTexture` 物理层索引），接入 BaseColor + Normal + Roughness/Metallic/AO 单次推理 + `FCopyCompressCS` 写入 BC7/BC5/BC4 物理池 | RenderDoc 确认单次缺页只跑 1 次 MLP（`Mask=0x1F`）、UAV Format Aliasing 直写 5 个物理层；BasePass 绑定 `BC7` + `BC5` + `3×BC4` 独立纹理 |
| **M2：Latent 预算管理 + 全场景对拍** | **已完成（`v0.3.0` 封版，`DerelictCorridor` 126 套全场景同口径 Shipping 对拍通过）** | 实现 `r.NTC.VT.MaxPagesPerFrame` 节流与 Latent 按 `neuralMip` LRU 缓存；接入 `DerelictCorridor`（311 张 VT）打包 Win64 Shipping | 与 `A_Std_VT` 同机同配置对拍：产出包体、切关耗时、VRAM/RAM 拆分、Page Miss→Ready P50/P95/P99、每页 GPU ms 与完整踩坑记录 |

### 7.1 单资产实机与 RenderDoc 验收实测记录（2026-11-29）

- **测试资产与环境**：2K 5 通道 PBR 贴图集 `TS_TestPBR`（BaseColor / Normal / Roughness / Metallic / AO，`Tile=128+4`），UE 5.8.4 D3D12 SM6，**NVIDIA GeForce RTX 5090 D**。
- **缺页帧 RenderDoc 实测（`r.VT.Flush` 后 `T+1` 帧，`VirtualTextureFinalizeRequests` 共 5 页 × 6 Dispatch = 30 Dispatch）**：
  - 每页仅 1 次 `NTC.VT.PageDecompressMulti(Mask=0x1F)`，随后 5 次 `NTC.VT.CompressBCn`（`BC7` + `BC5` + `3×BC4`），**0 次 `CopyCompressedTile`**（100% 走 `GRHISupportsUAVFormatAliasing` 直写物理池），**0 次 CPU Readback**。
  - **单页 GPU 耗时**：`PageDecompressMulti` 首冷页 `0.0392 ms`、热页均值 **`0.0281 ms`**；5 层 `CompressBCn` 合计均值 **`0.0148 ms`**（BC7 ~3.8 µs / BC5 ~2.8 µs / BC4 ~2.7 µs）；5 页总计 **`0.2259 ms`**（全均值 **`0.0452 ms/tile`**）。
- **稳态帧 RenderDoc 实测**：
  - BasePass `M_PBR_MasterVT_Inst` 仅绑定原生 `VirtualTexture_PageTable`、`VirtualTexture_Physical`（`BC5_UNORM` + `BC7_TYPELESS` + `3×BC4_UNORM` 5 张独立纹理）与 `VirtualTexture_FeedbackBuffer`，`VirtualTextureUpdate` 内 **0 次** NTC Compute Dispatch（A-M4 达标）。
- **运行期懒加载统计（`NTC.VT.DumpStats`）**：
  - `ActiveProducers=1 LatentCache=2.66/256.00 MB (6 entries) PagesProduced=13 LatentMipsLoaded=4 Evicted=0`。
- **实机踩坑与修复记录**：
  1. **UE 5.8 RDG 异步 Setup Task 线程断言崩溃**：`FVirtualTextureSystem::BeginUpdate` 通过 `FRDGBuilder::AddCommandListSetupTask` 在后台工作线程调用 `RequestPageData` / `ProducePageData`（`IsInRenderingThread() == false`），触发旧代码 `TouchCache` / `TryConsumeGlobalPageBudget` / `ScheduleAsyncLatentMipLoad` 断言崩溃。修复为非嵌套 `FCriticalSection` 保护 `TilesToRender` / `RequestGate` / `FNTCVTSharedProducerRegistry`，并补齐后台线程回归测试。
  2. **UE 5.8 `AllocatedVirtualTexture` 物理层索引错位（P-A2 补齐）**：`FAllocatedVirtualTexture` 构造函数原用本 `AllocatedVT` 的递增计数 `TextureLayerCount++` 填充 `PhysicalTextureIndex`，导致单层或子集 VT Stack 绑定多图层共享 Producer 的非 0 槽位（Normal/Roughness/Metallic/AO）时全部错读 `PhysicalSpace[0]`（BC7 BaseColor）。改为按 Producer 物理组内实际槽位计算并同步修补 `FVirtualTexture2DResource::AcquireAllocatedVT()`。

### 7.2 `DerelictCorridor` 全场景同口径 Win64 Shipping 对拍实测（2026-11-30）

- **测试场景与接入规模**：官方 Fab 大场景 `DerelictCorridor`（311 张 SVT），通过 `UNTCEditorLibrary::ConvertFolderToPlanAVT` 自动分桶去重与 16 通道/8 槽位自动拆分，覆盖 **215 个 `MI_*` 的 718 个 VT 槽位（300 张唯一源 VT）→ 126 套共享 `UNTCTextureSet`（284.67 MiB 离线资产）+ 376 个轻量 `UNTCVirtualTextureLayer`（合计 0.98 MiB）**；126 套 CUDA 训练耗时 310.8 秒（0 失败），全程零改动 `StaticMesh` / `PackedLevelActor` / 关卡 / 主材质。
- **同日同配置 Win64 Shipping 对拍（Oodle Kraken Level 4，`r.VT.TileSize=512`，RTX 5090 D，`benchmark_results_v2.csv`）**：

| 指标 | `A_Std_VT`（原生 311 SVT） | `PlanA_VT`（126 套 NTC VT） | `PlanA_VT` 相对 `A_Std_VT` |
| :--- | ---: | ---: | ---: |
| **未压缩 Cooked 内容** | 2,433.68 MiB | **1,620.21 MiB** | **-813.47 MiB (-33.4%)** |
| **净内容体积（`.pak` + `libntc.dll`）** | 1,311.02 MiB | **1,126.38 MiB**（1,119.71 + 6.67） | **-184.64 MiB (-14.1%)** |
| **地图加载耗时 (`MapLoadMs`)** | 873.76 ms | **841.73 ms** | **-32.03 ms (-3.7%)** |
| **首帧总耗时 (`FirstFrameTotalMs`)** | 1,134.25 ms | **1,054.63 ms** | **-79.62 ms (-7.0%，彻底打破 v1 5.54s 瓶颈)** |
| **窗口最大单帧 (`MaxFrameTimeMs`)** | 1,704.96 ms | **1,051.67 ms** | **-653.29 ms (-38.3%)** |
| **DXGI VRAM 基线 → 峰值 → 稳态** | 2,538 → 4,847 → **4,847 MB** (Δ+2,309) | 2,550 → 5,718 → **5,363 MB** (Δ+3,168) | 稳态 **+515 MB**（含 Latent 275.5 + Weights 1.1 MB） |
| **进程 RAM 基线 → 峰值 → 稳态** | 1,731 → 2,206 → **2,198 MB** (Δ+474) | 1,655 → 3,011 → **2,918 MB** (Δ+1,356) | 稳态 **+720 MB**（含 CPU 压缩态 `.ntc` 273.9 MB） |
| **活跃共享 Producer / 产出页数** | 0 / 0 | **120 套 / 669 页** | 零同步解码（`DecodeMs = 0.00`） |
| **Page Miss → Ready P50 / P95 / P99** | — | **3.22 / 377.96 / 391.20 ms** | P50 3.22 ms；突发长尾受 `MaxPagesPerFrame=32` 可控整形 |

> **诚实边界说明**：同口径整包包含 626.7 MiB 未压缩 Nanite 网格与 416.2 MiB 引擎/Shader/OIDN 固定底座；另有约 234.4 MiB 未压缩源 VT 因仍被 `M_Walls` 等主材质默认参数节点引用，受 `OnModifyCook` 共享引用保护保留，未强行剥离以保证 Cook 零缺失报错。

- **全场景实机踩坑与修复记录**：
  1. **项目 `r.VT.TileSize=512` 与 `VTL` 默认 `128` 冲突崩溃**：同一材质 VT Stack 混用原生 SVT（512）与 `VTL`（128）触发 `MaterialRenderProxy.cpp:428` 断言。修复为 `UNTCVirtualTextureLayer::bUseProjectVTTileSettings = true`（默认开启），通过 `FVirtualTextureBuildSettings::Init()` 自动对齐项目瓦片规格。
  2. **多格式物理池组合爆炸（+3.02 GB VRAM）**：初期 `NumPhysicalGroups = 1` 时，126 套贴图产生的十余种不同多层格式签名使 UE 为每种组合各建 256 MB×N 物理池，导致 DXGI VRAM 飙至 8,745 MB。改为每层独立物理组（`NumPhysicalGroups = NumLayers`, `PhysicalGroupIndex[i] = i`）汇聚到全引擎仅有的 **BC7 / BC5 / BC4** 三个单层物理池，并在 `FNTCVirtualTextureFinalizer::Finalize` 按 `(VLevel, VAddress)` 合并同帧多物理组缺页保持 **1 次 MLP/页**，DXGI VRAM 峰值直降 **-3,024 MB**（8,745 → 5,718 MB）。
  3. **`VirtualTextureSystem.cpp:2400` 子集物理组断言（P-A2 补齐）**：每层独立物理组后，仅绑定共享 Producer 子集层的材质栈会因未请求层 `pAddress == ~0u` 触发 `checkf`。补丁改为 `if (pAddress != ~0u)` 条件填充，同步导出至 `patches/P-A2-GetProducerLayerIndex.patch`。
  4. **Shipping 门材质退化灰格**：`SM_Door_01` 开启 Nanite 但继承的 Fab 主材质 `/Fab/Materials/VT/M_MS_Srf_VT` 未落盘 `Used with Nanite / InstancedStaticMeshes` 标记（编辑器动态补编正常、Shipping 退化）。落盘保存 Usage Flag 后实机画质恢复正常。

---

## 8. 验收门槛与评测指标

1. **正确性门槛**：
   - 全 Mip 级对照原生 SVT 与离线 LibNTC 参考解：记录每语义 PSNR/SSIM、法线平均/最大角误差、sRGB/Linear 一致性、跨页 Border 接缝检查；
   - 压力测试：相机高速瞬移、快速拉近拉远 Mip 跳变、遮挡重现、并发重复/取消请求、连续 10 次 PIE 进出无显存/UObject 泄漏、无死锁。
2. **性能对比矩阵（固定场景 Win64 Shipping，对比 `A_Std_VT` 原生 SVT）**：
   - 必须同时记录：**净包体大小（`.pak` + `libntc.dll`）**、**切关首帧耗时**、**稳态与峰值 VRAM（拆出 Physical Pool / Latent / Scratch）**、**稳态与峰值 RAM**、**Page Miss → Ready 延迟（P50/P95/P99）**、**单页推理 + BCn 压缩 GPU 耗时（ms/tile）**、**60 FPS 稳态帧时间与 1% Low 帧率**；
   - 明确声明是否计入 PSO 冷启动；**不得仅凭包体压缩率宣布成功**。

---

## 9. 许可证与合规声明

- 本仓库新增 C++ / HLSL 代码与文档遵循 MIT License；
- 引擎源码补丁（P-A1、P-A2）严格遵循 Epic Games Unreal Engine EULA 分发范围，仅以可审查 patch / 私有分支形式维护；
- LibNTC 头文件、着色器与 `libntc.dll` 受 NVIDIA RTX SDKs License 约束，不随本仓库再分发。
