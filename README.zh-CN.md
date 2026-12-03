# NTC for Unreal Engine 5.8（`UE-NTC`）

[English](README.md) | **简体中文**

面向 Unreal Engine 5.8 的**实时神经纹理压缩方案（方案 A — UE 5.8 Virtual Texture Page Producer）**：通过 **2 处极小引擎补丁（共 13 个文件）** 与模块化插件（`NTC` / `NTCVTProducer` / `NTCEditor`），将 [NVIDIA RTX Neural Texture Compression](https://github.com/NVIDIA-RTX/RTXNTC)（`LibNTC v0.10.1-beta`）原生接入 UE 5.8 Streaming Virtual Texture（SVT）管线。

> **定位与诚实边界（请先阅读）**
> - **核心方案 — 方案 A（实时 VT Page Producer，`v0.3.0`）**：仅在 UE VT 发生缺页（Page Miss）时，在主 D3D12 设备 RDG 内执行有界页级 GPU MLP 推理，并经 GPU BCn 块压缩 + UAV Format Aliasing 直写 UE 原生 BC7/BC5/BC4 物理池。稳态帧 **零 BasePass MLP 开销**、**零全局着色器变体污染**，完整保留 **100% 原生硬件 VT 采样与各向异性过滤**。
> - **不宣称比原生 SVT 更省显存**：方案 A 以有界的 Latent / Weights 显存与 `.ntc` 内存占用，换取磁盘包体缩减与原生 60 FPS 实时渲染体验。
> - **次选方案 — On-Load（零改引擎纯插件）**：保留给**无法修改引擎源码且以非 VT 贴图为主**的项目，见 [次选模式：On-Load](#次选模式on-load零改引擎纯插件) 与 [docs/On-Load/](docs/On-Load/NTC-UE-OnLoad.md)。

本仓库**不是** NVIDIA 或 Epic Games 官方产品。

---

## UE 5.8.4 源码 Fork（方案 A）

方案 A 在官方 `UnrealEngine 5.8.4-release` 基础上仅包含 2 个高度克制、可逐行审查的引擎提交（`P-A1` + `P-A2`，共 13 个文件）：

- **私有 UE 5.8.4 Fork 分支**：[`cn2005/UnrealEngine@5.8.4-ntc-plan-a`](https://github.com/cn2005/UnrealEngine/tree/5.8.4-ntc-plan-a)
  - **Epic Games EULA 访问说明**：按 Unreal Engine EULA 规定，`EpicGames/UnrealEngine` 的所有 GitHub Fork 均为私有仓库，仅对已绑定 Epic Games 账号的 GitHub 用户可见。若未绑定（点击上方链接显示 404），可直接在当前公开仓库审阅完全一致的源码 diff：
    - [`docs/On-Sample/patches/P-A1-PF_B4G4R4A4.patch`](docs/On-Sample/patches/P-A1-PF_B4G4R4A4.patch) — 注册 `PF_B4G4R4A4` 并映射至 `DXGI_FORMAT_B4G4R4A4_UNORM`（7 个文件），保留 1× Latent 显存与硬件双线性过滤。
    - [`docs/On-Sample/patches/P-A2-GetProducerLayerIndex.patch`](docs/On-Sample/patches/P-A2-GetProducerLayerIndex.patch) — 透传共享 Producer 的 `GetProducerLayerIndex()`、修正 `FAllocatedVirtualTexture` 物理层索引、放行 `FVirtualTextureSystem` 子集物理组缺页并导出 `FCopyCompressCS`（6 个文件）。
  - **零侵入保证**：不修改 `MaterialTemplate.ush`、`HLSLMaterialTranslator`、BasePass 着色器或全局 Shader 变体数。

---

## 方案 A 总体架构与数据流

```text
[离线 / 编辑期]
  源 PBR VT 贴图组 ──► CUDA 训练 (LibNTC) ──► UNTCTextureSet (.ntc BulkData)
                                                + 轻量级 UNTCVirtualTextureLayer 代理资产

[运行时 — 稳态帧（零 NTC 着色器开销）]
  标准材质 VT TextureSample ──► UE 原生 VT Page Table & 物理池 (BC7 / BC5 / BC4)
                                      │ (仅 VT Page Miss 时触发)
                                      ▼
  FVirtualTextureSystem Feedback ──► FNTCVirtualTextureProducer（每套 UNTCTextureSet 共享 1 个）
    ├─ 1. RequestPageData()：检查 neuralMip 与 neuralMip+1 驻留状态；缺失则投递后台 CPU GDeflate 解压
    ├─ 2. ProducePageData()：入队 (vLevel, vAddress, LayerMask, TargetLayers[])
    └─ 3. FNTCVirtualTextureFinalizer::Finalize(FRDGBuilder&)
            ├─ 按 (vLevel, vAddress) 合并同帧跨物理组缺页请求，保持单页 1 次 MLP
            ├─ Pass 1 (RDG Compute)：FNTCPageDecompressCS（DP4a INT8 MLP，一次输出最多 8 个 PBR 图层）
            └─ Pass 2 (RDG Compute)：复用 UE FCopyCompressCS + GRHISupportsUAVFormatAliasing 直写 BC7/BC5/BC4 物理池
```

### 核心工程突破
- **多格式物理池重构直降 3.02 GB VRAM 峰值**：初期采用 `NumPhysicalGroups = 1` 时，126 套贴图的多格式排列组合导致 UE 为每种签名各建多通道物理池，DXGI 显存飙至 8,745 MB。改为每层独立物理组汇聚到全引擎仅有的 **BC7 / BC5 / BC4** 三个单层池，并在 `FNTCVirtualTextureFinalizer::Finalize` 内按 `(vLevel, vAddress)` 合并同帧缺页，保住 **单页 1 次 MLP 推理** 的同时把峰值 VRAM 压回 5,718 MB（**-3,024 MB**）。
- **UE 5.8 RDG 异步 Setup Task 并发修复**：排查并修复 `FVirtualTextureSystem::BeginUpdate` 通过 `AddCommandListSetupTask` 在后台工作线程调用 `RequestPageData` / `ProducePageData` 触发的渲染线程断言与锁顺序竞态。
- **非破坏式全场景接入工具链**：`UNTCEditorLibrary::ConvertFolderToPlanAVT`（同分辨率分桶、16 通道/8 槽位自动拆分、跨材质去重）与 `RestorePlanAVTMaterialsInFolder`（一键无损回滚），全程零改动 StaticMesh、PackedLevelActor、关卡与主材质。

---

## 实测数据（Win64 Shipping，UE 5.8.4）

### 1. 全场景同口径对拍：`DerelictCorridor`（311 张 SVT、215 `MI_*`、718 槽位 → 126 套共享 `UNTCTextureSet`）

同机同配置 Win64 Shipping（`Oodle Kraken Level 4`、`r.VT.TileSize=512`、NVIDIA GeForce RTX 5090 D）：

| 指标 | `A_Std_VT`（原生 311 SVT） | `PlanA_VT`（126 套 NTC VT） | `PlanA_VT` 相对 `A_Std_VT` |
| :--- | ---: | ---: | ---: |
| **未压缩 Cooked 内容** | 2,433.68 MiB | **1,620.21 MiB** | **-813.47 MiB (-33.4%)** |
| **净内容体积（`.pak` + `libntc.dll`）** | 1,311.02 MiB | **1,126.38 MiB** | **-184.64 MiB (-14.1%)** |
| **地图加载耗时 (`MapLoadMs`)** | 873.76 ms | **841.73 ms** | **-32.03 ms (-3.7%)** |
| **首帧总耗时 (`FirstFrameTotalMs`)** | 1,134.25 ms | **1,054.63 ms** | **-79.62 ms (-7.0%)** |
| **窗口最大单帧 (`MaxFrameTimeMs`)** | 1,704.96 ms | **1,051.67 ms** | **-653.29 ms (-38.3%)** |
| **DXGI VRAM（基线 → 峰值 → 稳态）** | 2,538 → 4,847 → **4,847 MB** | 2,550 → 5,718 → **5,363 MB** | 稳态 **+515 MB**（Latent 275.5 + Weights 1.1 MB） |
| **进程 RAM（基线 → 峰值 → 稳态）** | 1,731 → 2,206 → **2,198 MB** | 1,655 → 3,011 → **2,918 MB** | 稳态 **+720 MB**（`.ntc` 常驻 273.9 MB） |
| **活跃共享 Producer / 产出页数** | 0 / 0 | **120 套 / 669 页** | 零同步解码（`DecodeMs = 0.00`） |
| **Page Miss → Ready（P50 / P95 / P99）** | — | **3.22 / 377.96 / 391.20 ms** | P50 3.22 ms；突发长尾受 `MaxPagesPerFrame=32` 整形 |

> **口径说明**：两套整包均包含 626.7 MiB 未压缩 Nanite 网格与 416.2 MiB 引擎/Shader/OIDN 固定底座；另有约 234.4 MiB 未压缩源 VT 因仍被主材质（如 `M_Walls`）默认参数节点引用，受 `OnModifyCook` 共享引用保护保留。

### 2. 单资产 RenderDoc 验收（2K 5 通道 PBR，`Tile=128+4`，RTX 5090 D）

- **缺页帧（`r.VT.Flush` 后 `T+1`，5 页）**：
  - 每页仅 **1 次 `NTC.VT.PageDecompressMulti(Mask=0x1F)`**（热页均值 `0.0281 ms`）+ **5 次 `NTC.VT.CompressBCn`**（`BC7 + BC5 + 3×BC4`，合计 `0.0148 ms`）= **全均值 `0.0452 ms/tile`**；
  - **0 次 `CopyCompressedTile`**（100% 走 `GRHISupportsUAVFormatAliasing` 直写物理池），**0 次 CPU Readback**。
- **稳态帧**：BasePass 仅绑定原生 `VirtualTexture_PageTable` 与 `VirtualTexture_Physical`（`BC7` + `BC5` + `3×BC4`），**0 次 NTC Compute Dispatch**。

完整技术规格、RenderDoc 抓帧记录与踩坑复盘见：[docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md](docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md) · [docs/On-Sample/NTC-UE-VT-Routes-And-Tradeoffs.md](docs/On-Sample/NTC-UE-VT-Routes-And-Tradeoffs.md)。

---

## 已知工程局限（Known Engineering Limitations）

本仓库定位为聚焦 **方案 A 架构路径端到端验证** 的工程作品集。以下属于已知实现缺陷（非架构路径缺陷），特此坦诚记录：

1. **Latent LRU 当前为逻辑淘汰，尚未回收底层显存**：`FNTCVTSharedProducerRegistry` 初始化时分配了完整的 `Texture2DArray` Mip 链；LRU 淘汰仅在状态机中将 Mip 置为未驻留，尚未对底层 D3D12 显存做按需缩容或 Reserved/Tiled Resource 回收。
2. **压缩态 `.ntc` 当前常驻进程 RAM**：活跃 Producer 在内存中持有整份 `.ntc` 压缩载荷（120 套合计 273.9 MB），尚未改为基于 `FByteBulkData` / `IAsyncReadFileHandle` 的按 `neuralMip` 偏移异步磁盘流送。
3. **画质定量对拍与 8 GB 中端卡实测待补齐**：当前实测均采自 RTX 5090 D；双重有损压缩（NTC 重建 + `FCopyCompressCS` 二次实时 BCn）的 PSNR / SSIM / 法线角误差定量对比，以及 RTX 3060/4060 级别 8 GB 显存下 512 瓦片单页耗时尚未补测。
4. **运行期降级路径尚未真正接管源 SVT**：当 `FNTCVTCapabilityPolicy` 判定 `FallbackToSourceSVT` 时，`UNTCVirtualTextureLayer::CreateResource()` 目前仅打 Warning 并返回 `nullptr`，尚未实际回退绑定 `FallbackSourceVT` 资源。

---

## 快速开始（方案 A）

### 环境要求
- **系统与 RHI**：Windows x86_64（Win64）、D3D12、Shader Model 6.4+（DP4a）。
- **引擎**：基于 [`cn2005/UnrealEngine@5.8.4-ntc-plan-a`](https://github.com/cn2005/UnrealEngine/tree/5.8.4-ntc-plan-a) 编译的 UE 5.8.4（或将 `P-A1` / `P-A2` 补丁应用至官方 `5.8.4-release`）。
- **SDK**：[NVIDIA RTX NTC `v0.10.1-beta`](https://github.com/NVIDIA-RTX/RTXNTC)（编辑期离线压缩需要支持 CUDA 的 NVIDIA 显卡）。

### 接入步骤
1. **编译带补丁的 UE 5.8.4 Fork**（`5.8.4-ntc-plan-a` 分支）。
2. **克隆本仓库**，将 `Plugins/NTC` 放入你的工程 `Plugins/` 目录（或直接打开 `Host/NTC.uproject`）。
3. **准备 LibNTC 二进制与头文件**（遵循 NVIDIA 许可，不随本仓库分发）：
   ```powershell
   .\Scripts\SetupLibNTC.ps1 -NtcZipPath "<LibNTC-v0.10.1-beta.zip 路径>" -HeadersDir "<RTXNTC-Library/include 路径>"
   ```
4. **在编辑器内批量接入 VT 材质**：
   - 调用 `UNTCEditorLibrary::ConvertFolderToPlanAVT`（或对已有 `UNTCTextureSet` 右键生成 `UNTCVirtualTextureLayer` 代理资产）；
   - 运行期可通过控制台命令 `NTC.VT.DumpStats` / `NTC.VT.ResetStats` 与 CVar（`r.NTC.VT.Enable`、`r.NTC.VT.MaxPagesPerFrame`、`r.NTC.VT.LatentCacheMB`、`r.NTC.VT.UseBlockCompression`）观测与调节；
   - 随时可通过 `UNTCEditorLibrary::RestorePlanAVTMaterialsInFolder` 一键无损还原原始材质。

---

## 次选模式：On-Load（零改引擎纯插件）

对于**无法修改 UE 引擎源码**且以**非 Virtual Texture（非 VT）** PBR 贴图为主的项目，插件仍保留 `v0.2.0` 的纯插件 **On-Load** 路径（`NTC` + `NTCEditor` 模块）：
- 加载时在独立 DX12 设备解码 `.ntc` 为瞬态 `UTexture2D` BCn 贴图（124 套非 VT 场景净包体 `-55.6%`，内置非 VT 占比与盈亏平衡预检门控 + 共享贴图 Cook 保护）。
- **不适用于 VT 主导场景**（会导致加载卡顿与瞬时显存/内存尖峰，详见 [docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md](docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md)）。
- 完整文档：[docs/On-Load/NTC-UE-OnLoad.md](docs/On-Load/NTC-UE-OnLoad.md) · [docs/On-Load/NTC-UE-OnLoad-Build.md](docs/On-Load/NTC-UE-OnLoad-Build.md)。

---

## 许可证与合规声明

- **插件 C++ / HLSL 代码与文档**：遵循 [MIT License](LICENSE)。
- **引擎源码补丁（`P-A1`、`P-A2`）与私有 UE Fork**：严格遵循 Epic Games Unreal Engine EULA，仅以可审查 patch 或绑定 Epic 账号的私有 Fork 分发。
- **NVIDIA LibNTC（`libntc.dll` 与头文件）**：遵循 NVIDIA RTX SDKs License，不随本仓库再分发，详见 [NOTICE.md](NOTICE.md)。
