# Changelog

本项目的所有重要变更记录在此。

格式参考 [Keep a Changelog](https://keepachangelog.com/en/1.1.0/)，版本号遵循
[Semantic Versioning](https://semver.org/spec/v2.0.0.html)。

Godot 时期的条目（0.1.0 / 0.1.1）以原文归档在文末，仅作历史记录，不再维护。

## [未发布] — ue-ntc v1 On-Load 闭环

项目目标由 Godot 4.7 GDExtension（`godot-ntc` 0.1.x）改为 **NTC for Unreal Engine**
（**ue-ntc**，Unreal Engine **5.8.4** 源码构建）。v1 On-Load 插件已完成全链路闭环（LibNTC `v0.10.1-beta`、DX12 解码、CUDA 训练、Cook 剥离、Win64 Shipping 打包与自动化验收）。

### Added

- `docs/NTC-UE-Spec.md`（v0.3）：UE 侧技术规格（产品定义、L0–L3 分层、API 表面、D1–D6 已拍板）。
- `docs/NTC-UE-Migration-Plan.md`：三模式（On-Load v1 / On-Sample v2 / Mixed）与 Phase 0–6、v1 验收清单已全勾。
- `docs/NTC-UE-OnLoad.md`：On-Load 产品形态拍板（不新建材质类、绑定 + 首次 Apply、编辑器训练贴图集、文件夹批量绑定、Cook 只剥离已有 set 的源贴图）。
- `docs/NTC-UE-OnLoad-Build.md`：LibNTC `v0.10.1-beta` 接入、`NTC_WITH_LIBNTC=1` 编译、Cook 体积对比（16.03 MB → 2.71 MB）、Win64 Shipping Monolithic 踩坑与解码耗时实测（冷启动 `decode_ms = 2990.07 ms` / `upload_ms = 2.81 ms`）。
- `docs/UE58-Bringup.md`：UE 5.8.4 源码拉取、分段并发依赖下载、编译与 `ShaderCompileWorker` bring-up 实录。
- `docs/NTC-UE-Module-Reuse.md`：旧模块逐一复用判定与必须继承的行为契约。
- `reference/godot-onload-0.1.1/`：从 Godot 0.1.1 抢救的引擎无关核心（`ntc_compress`、`ntc_decode`、`ntc_vk`），仅作参考，不参与 UE 构建。
- `Plugins/NTC/`：完整 v1 On-Load 插件（Runtime 模块 `NTC`：DX12 独立设备解码、`UNTCTextureSet`、`UNTCMaterialBinding`、`UNTCMaterialBindingComponent`、`UNTCSubsystem`；Editor 模块 `NTCEditor`：CUDA 异步训练与取消、文件夹批量绑定命令、Cook 源贴图剥离钩子）。
- `Host/`：宿主工程 `Host/NTC.uproject`（含最小主模块 `NTCHost` 与 `L_Compare_NTC` / `L_Compare_Standard` 对比关卡）。
- `LICENSES/NVIDIA-RTX-SDKs.txt` 在根目录文档中显式引用。

### Changed

- `README.md` 重写为 UE 视角：三模式对照、复用结论摘要、依赖与文档索引。
- `NOTICE.md` 重写：去掉 godot-cpp 与 demo 贴图声明，新增 Unreal Engine EULA 段；
  NVIDIA RTX SDKs License 摘录保留。
- `.gitignore` / `.gitattributes` 改为 UE 工程形态（`Binaries/`、`Intermediate/`、`Saved/`、
  `DerivedDataCache/`；`ThirdParty/LibNTC` 下二进制排除），移除 Godot/demo 条目与 export-ignore 规则。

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
