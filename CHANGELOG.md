# Changelog

本项目的所有重要变更记录在此。

格式参考 [Keep a Changelog](https://keepachangelog.com/en/1.1.0/)，版本号遵循
[Semantic Versioning](https://semver.org/spec/v2.0.0.html)。

Godot 时期的条目（0.1.0 / 0.1.1）以原文归档在文末，仅作历史记录，不再维护。

## [0.3.0] - 2026-11-30

完成 **方案 A（实时渲染标准基线 — UE 5.8 VT Page Producer）** 全链路闭环与 `DerelictCorridor`（311 张 SVT）全场景 Win64 Shipping 同口径对拍验收。

### Added

- **Runtime 模块 `NTCVTProducer`（方案 A 核心）**：
  - 按职责拆分为 `NTCVTFinalizer`、`NTCVTProducer`、`NTCVTSharedProducerRegistry`、`NTCVirtualTextureLayer` 四个内聚模块；
  - 仅在 UE VT 缺页时执行页级 RDG Compute MLP 推理（`FNTCPageDecompressCS`，单次覆盖多 PBR 图层），随后复用 UE `FCopyCompressCS` 经 `GRHISupportsUAVFormatAliasing` 直写 `PF_BC7` / `PF_BC5` / `PF_BC4` 物理池（RTX 5090 D 实测 2K 5 槽均值 **0.0452 ms/tile**，0 Copy、0 Readback，稳态帧 **0 次 MLP**）；
  - Latent 按 `neuralMip` 粒度 LRU 预算缓存（`FNTCVTLatentLRUCache`）+ 后台线程池异步 GDeflate 解压与 `r.NTC.VT.MaxPagesPerFrame` 全局节流；
  - 运行期观测埋点：`FNTCVTLatencyTracker`（Page Miss → Ready P50/P95/P99/Max）、`LatentVRAM` / `LatentLRU` / `WeightsVRAM` / `PayloadRAM` 拆分账本、`NTC.VT.DumpStats` 与 `NTC.VT.ResetStats` 命令。
- **最小引擎源码补丁（`docs/On-Sample/patches/`）**：
  - `P-A1-PF_B4G4R4A4.patch`：注册 `PF_B4G4R4A4` 并映射 `DXGI_FORMAT_B4G4R4A4_UNORM`（1× Latent 显存 + 免费硬件双线性过滤）；
  - `P-A2-GetProducerLayerIndex.patch`：透传共享 Producer 槽位索引、按物理组计算 `PhysicalTextureIndex`、导出 `FCopyCompressCS` 及放行多物理组子集材质栈缺页。
- **方案 A 编辑器全场景批量工具**：
  - `FNTCVTBatchPlanner`（同分辨率分桶、超 16 通道/8 槽位自动拆分、跨材质去重）；
  - `UNTCEditorLibrary::ConvertFolderToPlanAVT`（原位替换 `MI_*` VT 槽位，零改动网格/蓝图/关卡/主材质）与 `RestorePlanAVTMaterialsInFolder`（一键无损还原）；
  - `UNTCVirtualTextureLayer` 资产工厂、`AssetDefinition` 预览保护与 14 项 D3D12 SM6 自动化测试全绿。
- **`DerelictCorridor` 全场景实测（`A_Std_VT` vs `PlanA_VT`，Win64 Shipping）**：
  - 覆盖 215 `MI_*` / 718 槽位 / 300 唯一 VT 源图 → 126 套共享 `UNTCTextureSet`（0 失败）；
  - 未压缩 Cooked 净省 **-813.47 MiB (-33.4%)**、净包体净省 **-184.64 MiB (-14.1%)**；首帧切关 **1,054.6 ms**（快于原生 SVT 1,134.3 ms 与 v1 On-Load 5,536.1 ms）；P50 缺页延迟 **3.22 ms**，稳态 VRAM 仅比原生 SVT 多 **+515 MB**（物理池重构直降 3.02 GB）。

### Fixed

- 修复 UE 5.8 `FVirtualTextureSystem::BeginUpdate` 在 RDG 后台线程调用 `RequestPageData`/`ProducePageData` 引发的线程断言与竞态；
- 修复 `UNTCVirtualTextureLayer` 瓦片规格硬编码 128 与项目 `r.VT.TileSize=512` 冲突触发 `MaterialRenderProxy.cpp:428` 断言（改为 `bUseProjectVTTileSettings = true` 自动对齐）；
- 修复 `NumPhysicalGroups = 1` 导致多格式排列组合物理池显存暴涨 +3.02 GB（改为每层独立物理组 + `Finalizer` 同帧同页合并保持 1 次 MLP）；
- 修复 `CreateVirtualTextureLayersForSet` 默认绑定 `FallbackSourceVT` 导致源 VT 泄漏进 Shipping `.pak`；修复 `normal#N` 多法线后缀未走 `BC5`；移除 `NTCCompressJob` 对 L0 VT 源图的 v1 遗留拦截。

## [0.2.0] - 2026-11-27

首个面向 Unreal Engine 5.8（Win64）公开发布的 **NTC On-Load 纯插件**版本（由原 Godot 4.7 GDExtension `godot-ntc` 0.1.x 迁来并重写）。严格定位于**非 Virtual Texture（非 VT）PBR 贴图集**且**占比与预计净省包体达标**的场景，内置预检盈亏门控与共享贴图 Cook 保护。

### Added

- **预检分析器与盈亏平衡门控**（`UNTCEditorLibrary::AnalyzeFolder` / Content Browser 右键 *Analyze Folder for NTC (Preflight)*）：
  - 跨材质去重统计非 VT 像素面积占比、估算打包后 BCn 体积与 `.ntc` 体积，并扣除 `libntc.dll`（6.67 MB）固定开销；
  - 默认双门槛拦截：非 VT 像素面积占比 `< 50%` 或预计净省包体 `< 20 MB` 时阻止 `BindFolder`（所有阈值可在 *Project Settings → Plugins → NTC* 调整，也支持 `bIgnorePreflightGate` 显式覆盖）；
  - 单套反膨胀护栏：自动跳过 `< 3` 通道、`max(W, H) < 512` 或单套预计 `.ntc ≥ BCn` 的集合；超 16 通道材质整套跳过并报告；单资产 CUDA 压缩后追加体积膨胀告警。
- **共享贴图 Cook 保护**（`FNTCEditorModule::OnModifyCook` + `UNTCMaterialBinding::GetAssetRegistryTags`）：标记 `NeverCook` 前检查源贴图引用图，若仍被非 NTC 材质/UI/Decal/主材质默认节点引用则自动保留并打 Warning，防止破坏 Cook。
- **高性能 DX12 选卡**（`FNtcDx12::Init`）：优先通过 `IDXGIFactory6::EnumAdapterByGpuPreference(DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE)` 选用独显，避免双 GPU 设备误用核显。
- **社区发布基础设施**：
  - `Scripts/SetupLibNTC.ps1`：一键从官方 NVIDIA ZIP 与 `RTXNTC-Library` 头文件组装 DLL/头文件并自动生成 `libntc.lib`；
  - `Scripts/PackPluginRelease.ps1`：生成严守 NVIDIA 许可（零 SDK 二进制/头文件）的纯净插件发布包；
  - 英文主 `README.md` + 简体中文 `README.zh-CN.md`、`Plugins/NTC/Resources/Icon128.png`、GitHub Issue 模板。
- **完整 v1 On-Load 核心插件与实测文档**：
  - `Plugins/NTC/`：Runtime（`UNTCTextureSet`、`UNTCMaterialBinding`、`UNTCMaterialBindingComponent`、`UNTCSubsystem`、独立 DX12 解码、`NTCSemantic` 通用/ORM/多层材质兼容）+ Editor（后台分片 CUDA 训练、非破坏式剥离版 `MI_*_NTC`、整关多槽绑定 `BindLevelActors` 与 `ReplaceStaticMeshMaterialsWithNTC`）；
  - `docs/NTC-UE-OnLoad-VT-Benchmark.md`：官方 Fab 大场景 `DerelictCorridor`（99.4% VT）的 2×2 控制变量实测与工程判决；
  - `docs/NTC-UE-Spec.md`、`docs/NTC-UE-OnLoad.md`、`docs/NTC-UE-OnLoad-Build.md`、`docs/UE58-Bringup.md`、`docs/NTC-UE-Module-Reuse.md`、`docs/NTC-UE-Migration-Plan.md`；
  - `Host/`：最小对比工程（`L_Compare_NTC` / `L_Compare_Standard` + DXGI 显存/内存压测 HUD）。

### Fixed

- 修复 `NTCMaterialBinding.cpp` 在独立 `RunUAT BuildPlugin`（`UnrealGame` 非 Unity/IWYU 编译）下缺少 `#include "Engine/Texture2D.h"` 的编译错误；通过 UE 5.8 Win64（Editor + Game Development + Game Shipping）全目标 `BuildPlugin` 验收。
- 清理宿主工程 `Host/NTC.uproject` 与配置文件中的本机引擎 GUID、实验调试插件与本地未入库压测路径。

### Changed

- 移除实验期破坏性工具函数 `ConvertMaterialSamplersToNonVirtual` / `ClearMasterMaterialDefaultTextures`，聚焦原生非 VT 工作流。
- `NOTICE.md` 锁定 LibNTC 版本为 `v0.10.1-beta`（`RTXNTC-Library@a8dca62`），新增 Unreal Engine EULA 声明。
- `.gitignore` / `.gitattributes` 改为 UE 工程形态并排除 `ThirdParty/LibNTC` 下所有 NVIDIA SDK 文件。

### Removed

- `demo/`（Godot 示例工程、16 套对比材质、ambientCG 贴图、编辑器工具场景）。
- `tools/`（`export_and_compare.py`、`force_vram_import.py`、`pack_assetlib_zip.ps1`、
  `prepare_pbr_compare.py`、`run_release_tests.ps1`）。
- `media/`、`icon.png`、`CMakeLists.txt`、`extension_api.json`。
- `src/` 全部 14 个文件：`ntc_compress`、`ntc_decode`、`ntc_vk` 迁入 `reference/`；
  `ntc_material`、`ntc_texture_set`、`ntc_runtime`、`register_types` 因绑定 Godot
  `StandardMaterial3D` / `Resource` / 对象生命周期 / GDExtension 注册而删除，行为契约已迁入文档。
- `docs/NTC-Godot-Architecture.md`、`docs/NTC-Godot-Integration-Plan.md`、
  `docs/ASSET_LIBRARY.md`、`docs/community/`。

以上删除项可从迁移前 HEAD `59c6a0b` 取回：

```powershell
git ls-tree -r --name-only 59c6a0b
git show 59c6a0b:src/ntc_material.cpp
```

### Known gaps

- On-Sample（v2，改引擎源码省显存）尚未开始，待 v1 基线落地后启动 Phase 5。
- 当前性能实测基于单套 2K PBR（`MetalPlates013`）；多套 4K 压测与热启动解码耗时可按需补充。

## Godot 时代（已归档）

### [0.1.1] - 2026-09-21

Documentation and packaging only. The extension binaries are unchanged from 0.1.0.

#### Changed

- Rewrote the README: how the editor and runtime halves differ, scope and costs,
  channel packing and mip rules, export preset requirements, full API reference,
  and a troubleshooting table.
- The release ZIP now installs only `addons/ntc` and `bin`. Licence and notice
  files moved inside `addons/ntc`, so unzipping over a project can no longer
  overwrite a root `README.md`, `LICENSE`, or `NOTICE.md`.
- GitHub source archives exclude design docs, demo content, and repo-only files
  (~17 MB to ~0.2 MB). Building from an archive is unaffected.

### [0.1.0] - 2026-09-21

First public release. Scope is **inference on load only** (architecture L1 / A1).

#### Added

- `NTCTextureSet` resource that loads a `.ntc` file and decodes it on a dedicated Vulkan device.
- `NTCSMaterial3D`, a `StandardMaterial3D` subclass with `NONE` and `ON_LOAD` modes.
- Editor CUDA compression via `rebuild_ntc()`, default 5 bits/texel.
- Reuse of an existing `.ntc` when source textures and settings have not changed.
- Editor export plugin that strips source maps when the `ntc_strip_sources` custom feature is set.
- Demo project for Godot 4.7.2 (Vulkan Forward+) and a 16-material compare pair.

#### Limits

- Windows x86_64 only.
- NVIDIA GPU required. CUDA is required to compress in the editor.
- Inference on sample, same-device `Texture2DRD`, macOS, Linux, and Android are not included.
