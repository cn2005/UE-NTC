# UE-NTC：面向 Unreal Engine 5.8 的 NVIDIA RTX 神经纹理压缩集成

[English](README.md) | **简体中文**

本项目将 [NVIDIA RTX Neural Texture Compression](https://github.com/NVIDIA-RTX/RTXNTC)（`LibNTC v0.10.1-beta`）以**按需缺页解压（Virtual Texture Page Producer）**的方式接入 Unreal Engine 5.8 的原生 Streaming Virtual Texture（SVT）管线。

与“加载时整图解压”或“在像素着色器里逐像素跑神经网络”不同，本方案直接挂接 UE 的 **VT 缺页反馈（VT Feedback）** 闭环：仅当某个虚拟纹理页缺失时，在主 D3D12 设备的 RDG 中执行一次页级 Compute MLP 推理，并直接将结果块压缩写入 UE 原生 BC7/BC5/BC4 物理池。页面驻留后，正常渲染走 **100% 原生硬件 VT 采样**——稳态帧零神经网络着色器开销、零材质节点改动、零全局 Shader 变体膨胀。

> 本仓库为独立工程项目，**并非** NVIDIA 或 Epic Games 官方产品。

---

## 1. 为什么这样设计（问题与架构取舍）

NVIDIA NTC 将一整套 PBR 贴图（如 BaseColor、Normal、Roughness、Metallic、AO 及完整 Mip 链）联合压缩为紧凑的 4-bit 潜在特征网格（Latent Grid）和一个极小的 INT8 MLP 网络（权重约 9.5 KB）。将它接进现代 UE5 渲染管线时，存在三条典型架构路线：

| 集成路线 | 打包体积 | 稳态帧 GPU 开销 | 硬件各向异性过滤 | 材质 / 着色器侵入度 | 稳态显存（相对原生 SVT） |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **加载时整图解压**（On-Load） | 变小（仅限非 VT 贴图） | 原生 BCn | 保留 | 破坏 VT 流送，切关时整图同步解码导致卡顿 | 显著上升（失去 VT 按需流送） |
| **逐像素着色器推理**（On-Sample） | 变小 | 高（每帧每个像素均需运行 MLP） | 丧失或需引入随机滤波 | 侵入全局材质模板与 BasePass | 降低（显存仅存紧凑 Latent） |
| **VT 缺页按需生产者**（本项目核心方案） | **变小** | **原生 BCn（页驻留后 0 次 MLP 调度）** | **100% 保留** | **零材质改动、零 BasePass 改动** | **持平 + 有界 Latent 开销**（*不低于原生 SVT*） |

**核心取舍逻辑**：
现代 UE5 大场景普遍高度依赖 Streaming Virtual Texture。加载期整图解压会破坏流送并拉长首帧加载；逐像素推理会污染全局着色器并破坏硬件各向异性过滤。将 NTC 实现为 UE 原生的 `IVirtualTexture` Producer，可以把神经网络推理严格限制在 **VT 缺页瞬间**，用按页分摊的少量 Compute 成本，换取磁盘包体缩减与完全原生的 60 FPS 实时渲染体验。

> **明确边界**：因为解压后的页面最终仍以标准 BC7/BC5/BC4 格式存放在 UE VT 物理池中，同时 GPU 侧还需保存 Latent 与权重缓冲，所以本方案的目标是 **“保住原生 VT 帧率与画质特性的前提下缩小包体”**，**不宣称比原生 SVT 更省显存**。

---

## 2. 运行原理与数据流

```text
[离线 / 编辑期]
  源 PBR 虚拟纹理组 ──► CUDA 离线训练 (LibNTC) ──► UNTCTextureSet（内含 .ntc BulkData）
                                                      + 轻量级 UNTCVirtualTextureLayer 代理资产

[运行时 — 稳态渲染帧（零 NTC 着色器开销）]
  标准材质 VT 采样节点 ──► UE 原生 VT 页表 & 物理池 (BC7 / BC5 / BC4)
                             │
                             │  （仅当所需虚拟页不在物理池中时触发）
                             ▼
[运行时 — VT 缺页处理（主 D3D12 设备 RDG 管线）]
  UE VT Feedback ──► 共享 FNTCVirtualTextureProducer（每套 PBR 贴图组注册 1 个）
    1. RequestPageData()：检查所需 neuralMip 与 neuralMip+1 是否驻留
                          （缺失时由后台线程池执行 CPU GDeflate 解压，再交渲染线程上传）
    2. ProducePageData()：将 (vLevel, vAddress, LayerMask, 目标物理池槽位) 入队
    3. Finalize(RDG)    ：合并同帧内同一页跨物理组的缺页请求
        ├─ Pass 1 [Compute]：每页仅执行 1 次 NTC DP4a INT8 MLP（覆盖 TileSize + 2×BorderSize）
        │                    ──► 同时输出最多 8 个 PBR 图层到瞬态 RDG 纹理
        └─ Pass 2 [Compute]：复用 UE 内建 FCopyCompressCS + UAV Format Aliasing
                             ──► 将 BC7 / BC5 / BC4 块直接写入 UE VT 物理池
```

1. **材质零侵入接入**：每个 PBR 通道（BaseColor、Normal、Roughness 等）在材质实例中由一个轻量的 `UNTCVirtualTextureLayer`（返回 `MCT_TextureVirtual` 的 `UTexture` 子类）代理，原有主材质、StaticMesh 与关卡无需任何改动。
2. **单页只跑一次 MLP**：同一套 PBR 贴图的所有通道共享同一个 `IVirtualTexture` Producer。当同一帧内多个通道对同一虚拟页同时缺页时，Finalizer 会按 `(vLevel, vAddress)` 合并请求，确保每页（含硬件过滤所需的 `TileBorderSize` 边界像素）只运行 **1 次 MLP 推理**。
3. **零拷贝直写物理池**：在支持 `GRHISupportsUAVFormatAliasing` 的 D3D12 设备上，Pass 2 直接把目标 BC7/BC5/BC4 物理池纹理以 `PF_R32G32B32A32_UINT` / `PF_R32G32_UINT` UAV 绑定并原地写入压缩块，全程零中间 Copy、零 CPU Readback。
4. **严格的线程隔离与预算控制**：后台线程仅做纯 CPU GDeflate 解压；所有 RHI 上传与计算调度严格留在 UE 主 D3D12 设备与 RDG 内，并由 `r.NTC.VT.MaxPagesPerFrame` 全局限流。

---

## 3. 最小化引擎改动（UE 5.8.4 源码 Fork）

在官方 `UnrealEngine 5.8.4-release` 基础上，本方案仅改动 **13 个引擎文件（2 个独立提交）**，**零修改** `MaterialTemplate.ush`、`HLSLMaterialTranslator`、BasePass 着色器或全局 Shader 变体数：

- **UE 5.8.4 源码 Fork 分支（Epic Games EULA 私有仓）**：[`cn2005/UnrealEngine@5.8.4-ntc-plan-a`](https://github.com/cn2005/UnrealEngine/tree/5.8.4-ntc-plan-a)
  - *访问说明*：按 Epic Games EULA 规定，`EpicGames/UnrealEngine` 的 GitHub Fork 均为私有仓库，未绑定 Epic Games 账号的 GitHub 用户点开会返回 404。任何访客都可以直接在当前公开仓库中逐行审查完全一致的 13 个文件 diff：

| 补丁文件 | 涉及范围 | 为什么必须改引擎 |
| :--- | :--- | :--- |
| [`P-A1-PF_B4G4R4A4.patch`](docs/On-Sample/patches/P-A1-PF_B4G4R4A4.patch) | 7 个文件（`Core`、`CoreUObject`、`RHI`、`RenderCore`、`D3D12RHI`、`Renderer`） | LibNTC 的 Latent 网格固定采用 `DXGI_FORMAT_B4G4R4A4_UNORM`，而 UE 5.8 的 `EPixelFormat` 缺少该枚举。注册 `PF_B4G4R4A4` 可保留 1× Latent 显存与免费硬件双线性过滤，避免软件解包或 2× 显存展开。 |
| [`P-A2-GetProducerLayerIndex.patch`](docs/On-Sample/patches/P-A2-GetProducerLayerIndex.patch) | 6 个文件（`Engine`、`Renderer/VT`） | UE 5.8 在构建材质 VT Stack 时硬编码 `ProducerLayerIndex = 0`。该补丁增加 `FVirtualTexture2DResource::GetProducerLayerIndex()` 虚函数，修正 `FAllocatedVirtualTexture` 与 `FVirtualTextureSystem` 在共享多图层 Producer 子集栈下的物理槽位索引，并导出内建 `FCopyCompressCS`（`ENGINE_API`）供插件复用。 |

---

## 4. 实测数据与验证

### 4.1 商业级全场景 Win64 Shipping 对拍（`DerelictCorridor`）

测试对象为官方 Fab 环境场景 `DerelictCorridor`（共 311 张 Streaming Virtual Texture）。通过编辑器批量工具自动分桶去重，将 215 个材质实例的 718 个 VT 槽位（300 张唯一源 VT）打包为 **126 套共享 `UNTCTextureSet`**（离线资产 284.67 MiB）+ 376 个代理资产（0.98 MiB），0 失败、零改动模型与主材质。

**测试环境**：UE 5.8.4 Win64 Shipping · Oodle Kraken Level 4 打包 · `r.VT.TileSize=512` · NVIDIA GeForce RTX 5090 D。

| 指标 | 原生 UE SVT（311 张 VT） | NTC VT Page Producer（126 套） | 对比变化 |
| :--- | ---: | ---: | :--- |
| **未压缩 Cooked 内容** | 2,433.68 MiB | **1,620.21 MiB** | **-813.47 MiB (-33.4%)** |
| **净打包体积**（`.pak` + `libntc.dll`） | 1,311.02 MiB | **1,126.38 MiB** *（1,119.71 + 6.67）* | **-184.64 MiB (-14.1%)** |
| **地图加载耗时** | 873.76 ms | **841.73 ms** | **-32.03 ms (-3.7%)** |
| **首帧总耗时** | 1,134.25 ms | **1,054.63 ms** | **-79.62 ms (-7.0%)** |
| **采样窗口最大单帧耗时** | 1,704.96 ms | **1,051.67 ms** | **-653.29 ms (-38.3%)** |
| **DXGI VRAM**（基线 → 峰值 → 稳态） | 2,538 → 4,847 → **4,847 MB** | 2,550 → 5,718 → **5,363 MB** | 稳态 **+515 MB** *（Latent 275.5 + 权重 1.1 MB）* |
| **进程 RAM**（基线 → 峰值 → 稳态） | 1,731 → 2,206 → **2,198 MB** | 1,655 → 3,011 → **2,918 MB** | 稳态 **+720 MB** *（`.ntc` 常驻 273.9 MB）* |
| **活跃共享 Producer / 产出页数** | 0 / 0 | **120 / 669** | 同步解码耗时：`0.00 ms` |
| **缺页到就绪延迟**（P50 / P95 / P99） | — | **3.22 / 377.96 / 391.20 ms** | 突发长尾受 `MaxPagesPerFrame=32` 限流整形 |

> **为什么 `.pak` 压缩率（-14.1%）低于未压缩 Cooked 压缩率（-33.4%）？**
> 1. 两份整包共同包含约 1.04 GiB 非贴图固定体积（626.7 MiB 未压缩 Nanite 网格 + 416.2 MiB 引擎/Shader/OIDN 底座），另有约 234.4 MiB 源 VT 因仍被主材质默认节点引用，受 Cook 共享引用保护未强行剥离。
> 2. 标准 BCn 贴图本身可被 Oodle Kraken 压掉约一半体积，而 `.ntc` 已是高熵压缩数据，二次 Oodle 压缩几乎没有冗余空间。

### 4.2 单资产 RenderDoc 抓帧验证（2K 5 通道 PBR，`Tile=128+4`，RTX 5090 D）

在执行 `r.VT.Flush` 后的 `T+1` 缺页帧（BaseColor / Normal / Roughness / Metallic / AO，突发 5 页）实测：
- **单页 GPU 耗时**：**1 次** `NTC.VT.PageDecompressMulti`（热页均值 `0.0281 ms`，首冷页 `0.0392 ms`）+ **5 次** `NTC.VT.CompressBCn`（`BC7 + BC5 + 3×BC4`，合计均值 `0.0148 ms`）= **总均值 `0.0452 ms/tile`**。
- **数据传输**：**0 次**中间块拷贝（`CopyCompressedTile`，100% 走 UAV Format Aliasing 直写），**0 次** CPU Readback。
- **稳态帧**：**0 次** NTC Compute Dispatch，BasePass 仅绑定 UE 原生 `VirtualTexture_PageTable` 与 `VirtualTexture_Physical`（`BC7`、`BC5`、`3×BC4`）。

---

## 5. 全场景实机解决的两个关键引擎问题

1. **消除多格式 VT 物理池组合爆炸（峰值 VRAM 直降 3.02 GB）**
   - 初期把同一套贴图的所有层放进同一个物理组（`NumPhysicalGroups = 1`），导致 126 套贴图的不同格式排列组合（如 `[BC7, BC5, BC4]`、`[BC7, BC5, BC4, BC4]` 等）各自触发 UE 独立分配多通道物理池，DXGI 显存峰值飙升至 **8,745 MB**。
   - **解法**：改为每层独立物理组（`NumPhysicalGroups = NumLayers`），使全场景所有层汇聚到全引擎仅有的 **BC7 / BC5 / BC4** 三个单层池；同时在 `FNTCVirtualTextureFinalizer::Finalize` 中按 `(vLevel, vAddress)` 合并同帧跨物理组缺页，**保住单页 1 次 MLP 推理**的同时把峰值显存压回 **5,718 MB（-3,024 MB）**。

2. **适配 UE 5.8 RDG 异步 Setup Task 并发模型**
   - UE 5.8 的 `FVirtualTextureSystem::BeginUpdate` 通过 `FRDGBuilder::AddCommandListSetupTask` 在后台工作线程调用 `RequestPageData` 和 `ProducePageData`（`IsInRenderingThread() == false`），触发旧实现的渲染线程断言与锁顺序竞态。
   - **解法**：使用非嵌套互斥锁解耦页状态机、待渲染页队列与全局 LRU/预算统计，并补齐后台线程回归用例（14 项 D3D12 SM6 自动化测试全部通过）。

---

## 6. 已知实现局限（Known Implementation Limitations）

本仓库旨在端到端验证 **VT Page Producer 架构路径** 的工程可行性。以下属于当前实现层面的已知局限，特此明确列出：

1. **Latent LRU 目前为逻辑淘汰，尚未释放底层显存**：`FNTCVTSharedProducerRegistry` 初始化时分配了完整的 `Texture2DArray` Mip 链；LRU 淘汰目前仅在状态机中将细 Mip 置为未驻留，尚未对底层 D3D12 显存执行按需缩容或 Reserved/Tiled Resource 回收。
2. **压缩态 `.ntc` 当前常驻进程 RAM**：活跃 Producer 在内存中保存整份 `.ntc` 载荷（120 套合计 273.9 MB），尚未改为基于 `FByteBulkData` / `IAsyncReadFileHandle` 的按 `neuralMip` 偏移异步读盘流送。
3. **定量画质对比与 8 GB 中端卡实测待补齐**：现有数据均采自 RTX 5090 D；双重有损压缩（NTC 重建 + 实时 `FCopyCompressCS` 二次 BCn 编码）相对离线 BC7 的 PSNR / SSIM / 法线角误差定量数据，以及 RTX 3060/4060 级 8 GB 显卡在 512 瓦片下的耗时尚未补测。
4. **运行期源 SVT 降级尚未接管资源绑定**：当环境能力检测不通过且存在 `FallbackSourceVT` 时，`UNTCVirtualTextureLayer::CreateResource()` 目前仅打印诊断 Warning 并返回 `nullptr`，尚未实际回退绑定源 SVT 资源。

---

## 7. 快速开始

### 环境要求
- **平台与 RHI**：Windows x86_64（Win64）、D3D12、Shader Model 6.4+（DP4a）。
- **引擎**：基于 [`cn2005/UnrealEngine@5.8.4-ntc-plan-a`](https://github.com/cn2005/UnrealEngine/tree/5.8.4-ntc-plan-a) 编译的 UE 5.8.4（或将 `P-A1`、`P-A2` 补丁手动应用至官方 `5.8.4-release`）。
- **SDK**：[NVIDIA RTX NTC `v0.10.1-beta`](https://github.com/NVIDIA-RTX/RTXNTC)（编辑期离线压缩需要支持 CUDA 的 NVIDIA 显卡）。

### 接入流程
1. **编译带补丁的 UE 5.8.4 引擎**（`5.8.4-ntc-plan-a` 分支）。
2. **克隆本仓库**，将 `Plugins/NTC` 复制到你的工程 `Plugins/` 目录（或直接打开仓库内置对比工程 `Host/NTC.uproject`）。
3. **组装 LibNTC 二进制与头文件**（遵循 NVIDIA 许可，不随本仓库分发）：
   ```powershell
   .\Scripts\SetupLibNTC.ps1 -NtcZipPath "<LibNTC-v0.10.1-beta.zip 路径>" -HeadersDir "<RTXNTC-Library/include 路径>"
   ```
4. **在编辑器内批量接入材质目录**：
   - 调用 `UNTCEditorLibrary::ConvertFolderToPlanAVT`，自动完成同分辨率分桶、CUDA 压缩、生成 `UNTCVirtualTextureLayer` 代理并原位替换材质实例槽位；
   - 随时可调用 `UNTCEditorLibrary::RestorePlanAVTMaterialsInFolder` 一键无损还原原始材质；
   - 运行期可用控制台命令 `NTC.VT.DumpStats` / `NTC.VT.ResetStats` 查看实时延迟与显存拆分，并通过 `r.NTC.VT.Enable`、`r.NTC.VT.MaxPagesPerFrame`、`r.NTC.VT.LatentCacheMB`、`r.NTC.VT.UseBlockCompression` 进行调节。

---

## 8. 备选方案：零改引擎的 On-Load 纯插件模式

若项目**无法修改 UE 引擎源码**，且贴图以**传统非 Virtual Texture（非 VT）** PBR 资产为主，本插件仍保留 `v0.2.0` 的纯插件 **On-Load** 路径（`NTC` + `NTCEditor` 模块）：
- 在加载期通过独立 D3D12 设备将 `.ntc` 解码为瞬态 BCn `UTexture2D`（124 套非 VT 场景净打包体积 **-55.6%**），内置非 VT 占比与盈亏平衡预检门控及共享贴图 Cook 保护。
- **不适用于 VT 主导场景**（会引入数秒切关加载卡顿与瞬时内存尖峰，详见 [docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md](docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md)）。

---

## 9. 延伸文档与许可证

- **VT Page Producer 详细规格与路线权衡**：[NTC-UE-PlanA-Realtime-Spec.md](docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md) · [NTC-UE-VT-Routes-And-Tradeoffs.md](docs/On-Sample/NTC-UE-VT-Routes-And-Tradeoffs.md)
- **纯插件 On-Load 文档**：[NTC-UE-OnLoad.md](docs/On-Load/NTC-UE-OnLoad.md) · [NTC-UE-OnLoad-Build.md](docs/On-Load/NTC-UE-OnLoad-Build.md)
- **版本记录**：[CHANGELOG.md](CHANGELOG.md)
- **许可证与合规**：
  - 插件 C++ / HLSL 代码与文档：[MIT License](LICENSE)。
  - 引擎补丁（`P-A1`、`P-A2`）与 UE 5.8.4 私有 Fork：遵循 Epic Games Unreal Engine EULA。
  - NVIDIA LibNTC（`libntc.dll` 与头文件）：遵循 NVIDIA RTX SDKs License，不随本仓库分发（见 [NOTICE.md](NOTICE.md)）。
