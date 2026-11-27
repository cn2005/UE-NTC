# Changelog

本项目的所有重要变更记录在此。

格式参考 [Keep a Changelog](https://keepachangelog.com/en/1.1.0/)，版本号遵循
[Semantic Versioning](https://semver.org/spec/v2.0.0.html)。

Godot 时期的条目（0.1.0 / 0.1.1）以原文归档在文末，仅作历史记录，不再维护。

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
