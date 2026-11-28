# NTC × UE 5.8 双标准基线架构与权衡：方案 A（实时渲染）vs 方案 B（离线渲染）

> 状态：v1.0 标准基线决策文档（已将旧版「路线 1 / 路线 2」重构为按渲染目标分轨的双标准基线；算力区间仍待各自首个纵向原型实测校准）  
> 日期：2026-11-27  
> 关联文档：[总规格](../NTC-UE-Spec.md) · [v1 On-Load VT 实测](../On-Load/NTC-UE-OnLoad-VT-Benchmark.md) · [方案 A 规格（实时渲染）](./NTC-UE-PlanA-Realtime-Spec.md) · [方案 B 规格（离线渲染）](./NTC-UE-PlanB-Offline-Spec.md)  
> 审计基线：LibNTC `v0.10.1-beta`（`ntc.h`、`InferenceConstants.h`、`Inference.hlsli`、`InferenceCoopVec.hlsli`）、UE 5.8.4 源码（`PixelFormat.h`、`VirtualTexturing.h`、`VirtualTextureAdapter.cpp`、`MaterialRenderProxy.cpp`、`MaterialUniformExpressions.cpp`、`PathTracingMaterialHitShader.usf`、`D3DShaderCompiler.cpp`、`D3DShaderCompilerDXC.cpp`）与本机 RTX 5090 D 环境

---

## 0. 先给上下文：本篇涉及的核心概念

在进入架构权衡前，先把两个正交维度和关键术语钉清：

| 术语 | 英文原名 | 一句话定义 |
| :--- | :--- | :--- |
| **空间稀疏性** | Spatial Sparsity | 整张地图贴图很大，但单帧屏幕只看见一小部分，通过按页加载与淘汰把显存压在固定预算内（UE **Virtual Texture / VT** 解决此问题）。 |
| **表示密度** | Representation Density | 单位像素在磁盘或显存里占多少 bit；传统多通道 PBR BCn 约 **20–28 bpp**，NTC 联合压缩后约 **3–5 bpp**，信息密度提升 **4×–6×**。 |
| **物理页池** | Physical Pool | UE VT 在显存中预分配的固定容量纹理图集，存放当前可见的虚拟页（Virtual Page / Tile），满载时按 LRU 淘汰旧页。 |
| **页生产者** | VT Page Producer（`IVirtualTexture`） | 响应 UE VT 缺页请求（Page Miss），把指定虚拟页（含四周 `TileBorderSize` 边界）填充到物理页池槽位的模块。 |
| **潜在网格** | Latent Grid | NTC 压缩后保留的紧凑特征图（LibNTC 固定为 `DXGI_FORMAT_B4G4R4A4_UNORM` 的 `Texture2DArray`），本身不是可直接显示的颜色。 |
| **逐像素推理** | Shader On-Sample | 不把贴图提前解成 BCn，而是在着色器采样那一刻读取邻域 Latent 与 MLP 权重，现场算出 PBR 通道值。 |
| **随机纹理滤波** | Stochastic Texture Filtering (STF) | 因 MLP 非线性无法使用免费硬件三线性/各向异性过滤，通过随机抖动采样坐标再交由多采样/时域降噪收敛的滤波方法。 |
| **协作向量** | Cooperative Vectors | DX12 SM 6.9（`dx/linalg.h`）引入的着色器内小矩阵硬件加速指令；未支持时需退化为通用 SM 6.4 **DP4a**（`dot4add_i8packed`）指令。 |

---

## 1. 为什么必须重构为「实时 vs 离线」两条标准基线？

在 [v1 On-Load VT 实测](../On-Load/NTC-UE-OnLoad-VT-Benchmark.md) 否定纯插件 On-Load 在 UE5 VT 场景的实用价值后，很容易陷入一个误区：把所有「改引擎源码的 NTC 接入」混成一个单一方案来讨论。

把 **空间稀疏性（VT）** 与 **表示密度（NTC）** 两个正交维度拆开，会发现实时光栅化与离线路径追踪的约束条件**完全相反**：

1. **实时光栅化（60 FPS / 16.6 ms，主流 8 GB 显卡）**：
   - 原生 UE VT 已经把常规场景纹理显存控制在几百 MB 安全水位以内；真正稀缺的是 **每帧 GPU 着色算力** 与 **硬件过滤质量**。
   - 若强行每帧逐像素跑 MLP，只能从 VT 物理池再抠出几百 MB 显存，却常驻吃掉 2–8 ms 帧时间（15%–45% 帧率损失），净收益大概率为负。
   - 合理目标应是 **方案 A（VT Page Producer）**：仅在缺页时跑一次 GPU 推理填进 UE VT 物理池——**拿走 50%+ 磁盘包体压缩，同时保住原生 VT 的显存平稳曲线、零每帧采样推理开销与原生各向异性过滤**。
2. **离线渲染（UE Path Tracer + MRQ，工作站/农场 RTX 显卡）**：
   - 瓶颈彻底反转：**显存成为硬死线（OOM 直接崩渲染）**，且 UE 5.8 源码证实 **Path Tracer 次级光线不触发 VT Feedback**，传统屏幕空间 VT 兜不住反射/折射/GI 光线；
   - 同时单帧耗时按秒~分钟计（64–1024+ SPP），帧时间预算宽裕，蒙特卡洛多采样天生消化 STF 噪声，硬件生态也高度一致（中高端 RTX 显卡）。
   - 合理目标应是 **方案 B（Shader On-Sample）**：显存直接常驻 Latent + Weights，着色器采样时运行 MLP——**同时省 50%+ 包体与 70%–80% 常驻显存，彻底绕开光追 VT 反馈盲区，并免费兼得 BasePass 实时视口预览**。

> **关于「VT 物理池存 Latent + Shader On-Sample」合体形态的定位**：
> 该形态理论上同时叠加空间稀疏性与表示密度（同显存预算装 4× 同屏材质），但它同时继承方案 A 与方案 B 的全部引擎改造复杂度，且在实时 60 FPS 下仍受制于 Cooperative Vector 硬件普及率。本仓库将其明确列为 **未来演进象限（Phase C / Future Convergence）**，**不作为当前主基线**，须等方案 A 与方案 B 各自完成实测闭环后再评估是否合流。

---

## 2. 两条标准基线全景对比

以 L0 共享资产 `UNTCTextureSet`（`.ntc` `FByteBulkData` + 语义表 + 源签名）为共同底座，派生出两条并列的标准引擎基线，并与原生 SVT、v1 On-Load 横向对照：

| 维度 | 原生 UE SVT（BCn） | v1 On-Load（纯插件） | **方案 A：实时渲染标准基线（VT Page Producer）** | **方案 B：离线渲染标准基线（Shader On-Sample）** |
| :--- | :--- | :--- | :--- | :--- |
| **核心定位** | UE5 实时基线 | 非 VT 场景纯插件省包体 | **实时 60 FPS 游戏 / 大世界 VT 省包体** | **UE Path Tracer / MRQ 影视 CG 省显存防 OOM** |
| **目标硬件画像** | 全平台主流卡 | Win64 + DX12 独显 | **RTX 3060/4060、RX 6600–7600（8 GB，1080p–1440p @ 60 FPS）** | **RTX 4090/5090、L40S / A6000（工作站与渲染农场）** |
| **推理发生时机** | 无 | 关卡/材质加载时一次性解整套 | **VT 缺页时（Inference on Feedback）按页触发** | **每次着色器采样 / 光线命中时按像素触发** |
| **显存驻留内容** | 可见页 BCn | 全套全 Mip 常驻 BCn | 可见页 BCn（物理池）+ 按需/常驻 Latent & Weights | **全图紧凑 Latent（`B4G4R4A4`）+ Weights（~5 bpp）** |
| **磁盘包体收益** | 基线（含 VT Border） | -55%+（非 VT） | **-50%+**（且无磁盘 VT Border 冗余） | **-50%+**（Cook 剥离源图后） |
| **相对原生 VT / BCn 显存** | 实时基线 | 高于 VT（+378 MB 稳态，+779 MB 毛刺） | **对齐原生 VT**（不可宣称比原生 VT 更省显存） | **相对 BCn 省 70%–80% 常驻显存**（光追下免 OOM） |
| **每帧采样算力** | 极低（硬件采样） | 极低（硬件采样） | **极低（页驻留后仍是纯硬件 VT 采样）** | **高（逐像素/逐光线 4 层 MLP；离线多 SPP 可承受）** |
| **纹理过滤与抗噪** | 原生各向异性 | 原生各向异性 | **原生硬件各向异性过滤，无需 STF** | **需 STF**，由 Path Tracer 多 SPP（及视口 TSR/DLSS）收敛 |
| **光追次级光线兼容** | 存在 Feedback 盲区 | 完整驻留 | 继承原生 VT 限制（次级光线无 Feedback） | **天然全向全分辨率可用，无 Feedback 盲区** |
| **UE 5.8 引擎改动面** | 无 | 零源码改动 | **中**（`RenderCore`/`Engine` VT Producer + `PF_B4G4R4A4` + `ProducerLayerIndex` 钩子；**不改 BasePass 像素着色器与材质编译器**） | **深**（`PF_B4G4R4A4` + `Material` Uniform Buffer + 专用 `UMaterialExpression` + HLSL 包装头；BasePass 与 Path Tracer 共用同一链路） |
| **详细技术规格** | — | [On-Load 文档](../On-Load/NTC-UE-OnLoad.md) | **[NTC-UE-PlanA-Realtime-Spec.md](./NTC-UE-PlanA-Realtime-Spec.md)** | **[NTC-UE-PlanB-Offline-Spec.md](./NTC-UE-PlanB-Offline-Spec.md)** |

---

## 3. 量化权衡：为什么实时选 A、离线选 B？

### 3.1 实时渲染账本（方案 A 成立、方案 B 在主流卡不划算的依据）

基于本仓库 LibNTC `v0.10.1-beta`（`InferenceConstants.h`、`Inference.hlsli`）的一阶硬件算力与显存建模（目标：RTX 4060 级别 8 GB 显卡，1080p–1440p @ 60 FPS，单帧总预算 **16.6 ms**）：

1. **单次 `NtcSampleTextureSet` 算力开销（默认 4 层 MLP：`48→64→48→32→16`）**：
   - `3,072 + 3,072 + 1,536 + 512 = 8,192` 次 int8 MACs = **16,384 int8 OPs = 2,048 条 DP4a（`dot4add_i8packed`）指令**。
   - **访存**：对 `neuralMip` 与 `neuralMip + 1` 各读最多 4 层 `BGRA4` `Texture2DArray`（最多 **8 次双线性采样**）；每套材质约 **9.5 KB** 权重/偏置/缩放。
   - **寄存器压力**：仅 DP4a 中间数组（`networkInputs[12]`、`hiddenOutput0[16]`、`hiddenOutput1[12]`、`hiddenOutput2[8]`、`networkOutputs[16]`）就占 **64 个 `uint` 寄存器**，叠加 UE BasePass/GBuffer 高寄存器基线会压低 **Wave Occupancy（波前占用率）**。
2. **全屏 1× 覆盖（无 Overdraw、单套材质、单点 STF）粗估帧时间（RTX 4060 级）**：

| 推理路径 | 1440p 理论峰值下限 | 1440p UE BasePass 粗估 | 1080p 实际粗估 | 主流存量机型兼容性 |
| :--- | :--- | :--- | :--- | :--- |
| **通用 DP4a**（`Inference.hlsli`） | ~2.0 ms | **~4 – 10 ms** | **~2 – 5 ms** | 好（SM 6.4+，N/A 卡通用） |
| **Cooperative Vector**（`InferenceCoopVec.hlsli`） | ~0.5 ms | **~1 – 2.5 ms** | **~0.6 – 1.5 ms** | **差**（需 DX12 SM 6.9 / `dx/linalg.h` + 新驱动 + 矩阵引擎） |

   > **乘法风险**：若遇非 Nanite Overdraw（1.5×–2×）或多层混合材质（如 `DerelictCorridor` 含 22 个贴图槽的 `M_Walls`），单像素跑 2–4 次 MLP 会令耗时直接翻倍；而 60 FPS UE5（Nanite + Lumen）留给整个材质着色阶段的预算通常仅 2–4 ms。
3. **实时场景显存账**：
   - [v1 VT Benchmark](../On-Load/NTC-UE-OnLoad-VT-Benchmark.md) 实测 `DerelictCorridor`（311 张 VT 贴图）原生 SVT 稳态进程总显存仅 **1,499 MB**（场景增量 653 MB）。
   - 主流 8 GB 显卡跑常规光栅化 UE5 时，**瓶颈优先在 GPU 算力与帧时间，而非被 VT 压住的几百 MB 物理池**。
   - 因此实时渲染标准基线必须选 **方案 A（VT Page Producer）**：把 MLP 推理从「每帧数百万像素」降频到「仅在相机移动缺页时按页（如 128×128 + Border）生产」，每帧稳态渲染零额外着色器开销。

### 3.2 离线渲染账本（方案 B 成立、方案 A 兜不住的依据）

切换到 **UE 5.8 Path Tracer + Movie Render Queue (MRQ)** 影视 CG 离线出片后，核心矛盾全面反转：

1. **显存从软约束变硬死线**：4K/8K 环境贴图 + 角色 UDIM（单角色 20–50 张贴图）+ 高精 BVH（BLAS/TLAS）+ 4K/8K EXR 帧缓冲，离线出片不允许流送降 Mip 变糊，显存溢出即触发 D3D12 OOM 崩溃。方案 B 直接把常驻 PBR 贴图从 ~20–28 bpp 压到 ~5 bpp（省 70%–80%）。
2. **光追存在原生 VT 次级光线盲区（UE 5.8 源码实证）**：
   - `PathTracingMaterialHitShader.usf:1326-1336` 与 `RayTracingMaterialHitShaders.usf:787-796` 明确仅在 `if (PackedPayload.IsCameraRay())` 时调用 `FinalizeVirtualTextureFeedback`。
   - 反射、折射、漫反射 GI 等次级光线**不触发 VT Feedback**，方案 A 无法覆盖这些命中点；方案 B 的常驻 Latent 可被任意方向光线直接采样完整分辨率。
3. **时间预算宽裕 + 多 SPP 自然收敛 STF**：单帧按秒~分钟计（64–1024+ SPP），MLP 耗时在光线遍历与复杂 Substrate BSDF 中的占比可控，且蒙特卡洛积分天然消除 STF 抖动噪声，不依赖 TSR/DLSS 糊平。
4. **必须坚持分层策略（影视 CG 真实约束）**：ACEScg 近景主角皮肤特写与 16-bit Float EXR 置换（Displacement）高度图对有损压缩敏感；正确做法是将占显存 70%–80% 的中远景环境/建筑/道具 PBR 贴图转入方案 B，把省出的显存留给英雄资产无损 EXR。

---

## 4. UE 5.8.4 与 LibNTC `v0.10.1-beta` 源码与工具链实证

以下均为直接审计本仓库源码树与本机（RTX 5090 D 32 GB，驱动 `621.01`）得到的一手事实，构成方案 A 与方案 B 规格的硬约束：

### 4.1 共同底层约束：`EPixelFormat` 缺失 `B4G4R4A4`

- **LibNTC 约束**（`ntc.h:519-528`）：Latent 纹理固定为 `DXGI_FORMAT_B4G4R4A4_UNORM`（16-bit/texel，4 个 4-bit 特征）`Texture2DArray`，且要求硬件双线性过滤 + Wrap 寻址。
- **UE 5.8.4 现状**（`Engine/Source/Runtime/Core/Public/PixelFormat.h`）：`EPixelFormat`（`PF_MAX = 94`）**没有 `PF_B4G4R4A4`**（仅有 `PF_R5G6B5_UNORM`、`PF_B5G5R5A1_UNORM`、`PF_R16_UINT` 等）；虽然 `D3D12RHI.cpp:1089` 的调试字符串表包含 `DXGI_FORMAT_B4G4R4A4_UNORM`，但 `GPixelFormats` 未注册。
- **影响**：方案 A 与方案 B 都需要解决 Latent 纹理在 UE RHI 里的格式承载问题（首选最小引擎补丁注册 `PF_B4G4R4A4`，保留 1× 显存与免费硬件双线性过滤；备选详见两份 Spec 的开放决策）。

### 4.2 方案 A 关键源码实证（VT Page Producer）

1. **LibNTC 原生支持按矩形 Tile 推理与块压缩**（`ntc.h:1007-1104`）：
   - `MakeDecompressionComputePassParameters` 已内置 `Rect const* pSrcRect`、`Point const* pDstOffset` 与 `int firstLatentMipInTexture`，无需整图解压即可单页推理；
   - `MakeBlockCompressionComputePassParameters` 已内置 `Rect srcRect`、`Point dstOffsetInBlocks` 与 `Point modeMapOffsetInBlocks`（注释明确写出 *"for example when transcoding a tile of an NTC texture set through an intermediate texture at zero offset"*），且支持 `MakeAndStoreBC7ModeBuffer` 加速 GPU BC7 编码；
   - `ITextureSetMetadata::GetLatentTextureFootprint(latentMipLevel, arrayLayer, ...)` 提供按 `(latentMip, arrayLayer)` 粒度的字节范围与 GDeflate 压缩描述（注：它是 **subresource 级** 而非 2D tile 级随机访问，但单张 4K 贴图的 Latent 总大小极小，详见方案 A Spec）。
2. **UE 5.8 已有完整可照搬的自定义 Producer + RDG GPU BCn 范本**：
   - `VirtualTexturing.h`（`IVirtualTexture`、`IVirtualTextureFinalizer`、`FVTProducerDescription`、`FVTProduceTargetLayer`）与 `RendererInterface.h:351-363`（`RegisterVirtualTextureProducer`）为公开 RENDERCORE 接口；
   - `VirtualTextureAdapter.cpp` 完整示范了：`UTexture` 子类（`MCT_TextureVirtual`）→ `FVirtualTexture2DResource` → `IVirtualTexture` → `IVirtualTextureFinalizer::Finalize(FRDGBuilder&)` → **`FCopyCompressCS`（`CopyCompressShader.h`）直接用 `GRHISupportsUAVFormatAliasing`（`PF_R32G32_UINT` / `PF_R32G32B32A32_UINT`）把 RDG 结果 GPU 实时压成 `PF_BC4`/`PF_BC5`/`PF_BC7` 写入 `Tile.Target.PooledRenderTarget`**。
3. **关键引擎补丁点（避免多槽重复跑 MLP）**：
   - `VirtualTexturing.h:327-328` 明确支持单个 `IVirtualTexture` Producer 一次 `ProducePageData` 同时写多个 `TargetLayers[0..K-1]`；
   - 但 `MaterialRenderProxy.cpp:436-437` 硬编码了 `VTDesc.ProducerLayerIndex[LayerIndex] = 0u;`。需为 `FVirtualTexture2DResource` 增加虚函数 `GetProducerLayerIndex()`（1 行引擎补丁）或通过专用多槽 VT 绑定，才能让 BaseColor / Normal / ORM 共享单次页级 MLP 推理。

### 4.3 方案 B 关键源码实证（Path Tracer Shader On-Sample）

1. **DXC 与 Agility SDK 基线**（`D3DShaderCompilerDXC.cpp:643`、`D3DShaderCompiler.cpp:111-146`）：
   - UE 5.8.4 内置 DXC 为 `1.8(dev)` / `dxil 1.8(101.8.2403.18)`，最高 `ED3DShaderModel::SM6_8`；捆绑 Agility SDK `D3D12Core.dll` 为 `1.614.0.0.20240513.5`，**无 `dx/linalg.h`**，开箱不支持 `InferenceCoopVec.hlsli`。
   - 实测内置 `dxc.exe` 编译 `Inference.hlsli`（DP4a 路径）：**`-T ps_6_6 -HV 2021` 与 `-T lib_6_6 -HV 2021` 均编译通过（ExitCode = 0）**；默认 `-HV 2018` 因 `Inference.hlsli:133` 使用 `template<>` 报错，需通过 `CFLAG_HLSL2021` 或展开 4 个固定层宽度的非模板包装头规避。
2. **BasePass 与 Path Tracer 共享同一条材质编译链路**：
   - `PathTracingMaterialHitShader.usf:39` 直接 `#include "/Engine/Generated/Material.ush"` 并调用 `CalcMaterialParametersEx`（L231/L1434）。一套 `UMaterialExpression` + `Material` Uniform Buffer 实现即可**同时打通 Path Tracer 离线渲染与 BasePass 实时视口预览**。
3. **Material Uniform Buffer 现成范本**：
   - `MaterialUniformExpressions.cpp:627-945` 中 `SparseVolumeTexture` 展示了单个资产参数如何展开为打包 `FUintVector4` 常量 + 多资源（`Texture2DArray` / `UBMT_SRV` Buffer / `SamplerState`），与 `UNTCTextureSet`（`NtcTextureSetConstants` 21×`int4` + `Texture2DArray` Latent + `ByteAddressBuffer` Weights + `SamplerState`）高度同构。

---

## 5. 选型决策树与双轨规格入口

```text
你的 UE 5.8 项目核心痛点是什么？
├── 贴图基本不用 VT，只求纯插件零改源码省包体
│     └──► 沿用 v1 On-Load 插件（docs/On-Load/NTC-UE-OnLoad.md）
├── 实时渲染（60 FPS 游戏 / 大世界，已广泛使用 UE SVT）
│     └──► 选【方案 A：实时渲染标准基线】
│          目标：省 50%+ 包体 + 保住原生 VT 显存/帧率/硬件过滤
│          规格：docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md
└── 离线渲染（UE Path Tracer + MRQ 影视 CG / 建筑可视化，受困于 VRAM OOM 与次级光线 VT 盲区）
      └──► 选【方案 B：离线渲染标准基线】
           目标：省 50%+ 包体 + 省 70%–80% 常驻显存 + 全向光追采样 + BasePass 可预览
           规格：docs/On-Sample/NTC-UE-PlanB-Offline-Spec.md
```

**推荐推进顺序（由风险-收益比排序）**：
- 若优先追求「第一个能拿出惊艳显存压缩比 + EXR 画质实测数字」的纵向切片：**先做方案 B 第一里程碑（DP4a 路径，零工具链升级）**，复用 `SparseVolumeTexture` 范本最快可看到 Path Tracer + BasePass 双通实测；
- 若优先追求「现代 UE5 实时游戏生产落地（接管 `DerelictCorridor` 311 张 VT）」：**先做方案 A 第一里程碑（单层/多层 VT Page Producer + `FCopyCompressCS`）**，不碰材质编译器，直接与 v1 Benchmark 的 A 组（`A_Std_VT`）同台对拍。
- 两条基线共享同一个 L0 资产 `UNTCTextureSet`（`.ntc` 无需重训），可在独立分支或同一源码树内通过独立模块并存、互不耦合。

---

## 6. 本文判断的失效条件

以下任一条件变化时，须重新评估方案 A / 方案 B 的边界与取舍：

1. **硬件与 UE 工具链代际演进**：当 UE 正式内置 SM 6.9 DXC + 新版 Agility SDK，且目标实时游戏机群普遍支持 Cooperative Vectors（单帧 1440p MLP 开销稳定收敛到 ~1 ms 内），方案 B 及「VT Latent + Shader On-Sample」合体形态才具备进入实时 60 FPS 主线的条件。
2. **UE Path Tracer 补齐次级光线 VT Feedback**：若未来 UE 版本实现全弹射光追 VT Feedback 与足够快的页流送，方案 B 相对方案 A 的「次级光线盲区」优势会减弱，但「显存表示密度 4×–6×」优势依然存在。
3. **小网络降档或低屏幕覆盖率**：若实时项目仅对极少数屏幕占比低的英雄资产启用 3 层更小 MLP（`NTC_MLP_LAYERS = 3`），方案 B 在实时场景的算力代价会按覆盖率线性下降，可作为局部特例（Mixed 策略）而非全局实时基线。

---

## 修订记录

| 版本 | 日期 | 说明 |
| :--- | :--- | :--- |
| v0.2 | 2026-11-27 | 初版：对比路线 1（VT Producer）与路线 2（Shader On-Sample），完成主流机型先验估测与 UE 5.8 工具链摸底 |
| v1.0 | 2026-11-27 | 重构为双标准基线：方案 A（实时渲染：VT Page Producer）与方案 B（离线渲染：Path Tracer Shader On-Sample）；补充 `EPixelFormat` 缺 `PF_B4G4R4A4`、`VirtualTextureAdapter`/`FCopyCompressCS`、`MaterialRenderProxy.cpp:437` 与 `ntc.h` Tile API 一手源码实证，并拆分出两份独立技术规格 |
