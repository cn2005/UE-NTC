# NTC for Unreal Engine (`UE-NTC`)

**English** | [简体中文](README.zh-CN.md)

An **On-Load** Unreal Engine 5.8 plugin integrating [NVIDIA RTX Neural Texture Compression](https://github.com/NVIDIA-RTX/RTXNTC) (`LibNTC v0.10.1-beta`) for **non-Virtual Texture (non-VT) PBR texture sets**, with built-in **preflight breakeven gating** and **shared-texture Cook protection**.

> **Important Scope Notice (Read First)**
> - **Reduces packaged build size only — does NOT reduce VRAM.** On-Load decodes `.ntc` payloads to standard BCn `UTexture2D` textures (`BC4`/`BC7`) at runtime and binds them through standard UE Material Instance Dynamic (MID) parameters.
> - **Strictly for non-Virtual Texture (non-VT) assets where net savings outweigh overhead.** Virtual Texture Streaming assets are not supported by pure-plugin On-Load; converting only a small fraction of non-VT textures in a VT-dominated project can cause net package bloat and load regression.
> - **Built-in Preflight Gate:** Before creating any assets, the plugin audits your target folder and blocks conversion unless **non-VT pixel area ratio ≥ 50%** and **estimated net package savings ≥ 20 MB** (after deducting `libntc.dll`'s 6.67 MB footprint), while automatically skipping low-channel/small textures that would inflate under NTC.

This repository is **not** an official NVIDIA or Epic Games product.

---

## Measured Benchmarks (Win64 Shipping, UE 5.8.4)

### 1. Large Environment Scene (898 Assets, 124 Standard PBR Texture Sets, Oodle Kraken Level 4)

| Configuration | Compressed `.pak` | `libntc.dll` | Net Packaged Content | Delta vs. Standard BCn |
| :--- | ---: | ---: | ---: | :--- |
| Standard BCn | 714.95 MB | 0.00 MB | **714.95 MB** | Baseline |
| NTC On-Load (124 sets) | 311.09 MB | 6.67 MB | **317.75 MB** | **-397.20 MB (-55.6%)** |

### 2. Single 2K 5-Channel PBR Material (5.0 bpp)

| Metric | Standard BCn (Mip Chain) | NTC On-Load (Source Stripped) | Delta |
| :--- | ---: | ---: | :--- |
| Cooked raw assets | 16.03 MB | 2.71 MB | **-83.1%** (5.92×) |
| Post-pak compressed (Deflate Optimal) | 10.64 MB | 2.68 MB | **-74.8%** (3.97×) |
| Fixed runtime DLL overhead | 0.00 MB | 6.67 MB (`libntc.dll`) | Fixed per build |
| Warm decode (subsequent 2K sets) | — | 25–38 ms decode / 1–2 ms upload | Cached per `UNTCTextureSet` |
| Cold-start first decode | — | 2,990.07 ms decode / 2.81 ms upload | Includes D3D12 init + first PSO compile |

### 3. Virtual Texture & Runtime Constraints

- **Virtual Texture exclusion:** On-Load decodes transient `NeverStream = true` `UTexture2D` assets and cannot feed UE's Virtual Texture physical pool. In VT-dominated projects, converting only a small number of remaining non-VT textures can increase net build size (due to `libntc.dll`'s 6.67 MB footprint and single-channel BC4 expansion) and add initial PSO compile latency; the built-in Preflight Gate blocks such folders by default.
- **Runtime trade-offs:** Decoding 40 sets (135 textures) synchronously on level load in the 124-set test increased post-warmup first-frame load from 0.90 s to 5.54 s, with transient decode-time memory spikes (+1,922 MB RAM Δ / +1,813 MB VRAM Δ, including a +778.6 MB dual-device spike).

Detailed benchmark methodology and reproduction logs are available in [docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md](docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md).

---

## Features

- **Zero Engine Source Modifications:** Pure plugin (`NTC` Runtime + `NTCEditor` Editor), verified standalone with `RunUAT BuildPlugin` on UE 5.8 (Editor + Game Development + Game Shipping).
- **Preflight & Breakeven Gate (`Analyze Folder for NTC`):**
  - Deduplicates textures across materials, measures non-VT pixel area ratio, estimates post-Oodle BCn size vs `.ntc` size, and subtracts `libntc.dll` (6.67 MB).
  - Anti-inflation guards automatically skip single/dual-channel BC4 sets (`MinChannelsPerSet = 3`), small textures (`MinTextureDimension = 512`), and any set whose estimated `.ntc` ≥ packaged BCn.
  - Rejects materials exceeding LibNTC's 16-channel limit cleanly instead of silently dropping slots.
  - All thresholds are configurable under **Project Settings → Plugins → NTC**.
- **Non-Destructive Material Workflow:** Keeps your existing `UMaterial` / Material Instances untouched; generates stripped `MI_*_NTC` parents that preserve all scalar, vector, static-switch, and auxiliary non-NTC texture overrides while severing hard Cook references to compressed source maps.
- **Broad Material Compatibility:** Supports standard PBR (`BaseColor`, `Normal`, `Roughness`, `Metallic`, `AO`, `Emissive`), packed `ORM`/`ARM`/`MRAO` (`LinearRGB`/`LinearRGBA`), arbitrary custom parameter names (inferred from compression/sRGB), and Layered Material / Material Function parameters (`SetTextureParameterValueByInfo`).
- **Safe Cook Stripping with Shared-Texture Protection:** `bStripSourceTexturesWhenCooking` (off by default) marks only referenced NTC source textures as `NeverCook`, and automatically **protects** any source texture still referenced by non-NTC materials, UI widgets, decals, or master material defaults.
- **High-Performance DX12 Decode + Editor CUDA Compression:** Independent D3D12 device prefers `DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE` via `IDXGIFactory6`; delay-loaded `libntc.dll` fails cleanly if absent without crashing the editor.

---

## Requirements

| Component | Requirement |
| :--- | :--- |
| **Unreal Engine** | **UE 5.8** (Launcher binary or source build), Windows x86_64 (`Win64`) |
| **NVIDIA RTX NTC SDK** | **`v0.10.1-beta`** (`RTXNTC_windows_x64_v0.10.1b.zip` + headers from `RTXNTC-Library@a8dca62`); must be downloaded separately under NVIDIA's license |
| **Hardware (Editor Training)** | NVIDIA GPU with CUDA support (`libntc.dll` v0.10.1-beta statically bundles CUDA runtime; no separate `cudart64_12.dll` needed) |
| **Hardware (Runtime Decode)** | Direct3D 12 GPU (validated on NVIDIA Windows 11 x64; standard DX12 Compute path with Cooperative Vectors disabled for public driver compatibility) |
| **Build Tools** | Visual Studio 2022/2026 C++ x64 toolset (`dumpbin.exe` & `lib.exe` for import library generation) |

---

## 5-Minute Quick Start

### 1. Install the Plugin
Copy `Plugins/NTC` (or extract the GitHub Release archive) into your project's `Plugins/NTC/` folder.

### 2. Assemble NVIDIA LibNTC SDK (One Command)
Because the **NVIDIA RTX SDKs License** prohibits redistributing SDK headers or binaries in this repo, download them from [NVIDIA-RTX/RTXNTC](https://github.com/NVIDIA-RTX/RTXNTC) (`v0.10.1-beta` release ZIP + `RTXNTC-Library` submodule headers at commit `a8dca62`), then run:

```powershell
.\Scripts\SetupLibNTC.ps1 `
    -SdkZipOrDir "D:\Downloads\RTXNTC_windows_x64_v0.10.1b.zip" `
    -HeadersDir  "D:\Src\RTXNTC-Library"
```

The script copies `libntc.dll` and headers, generates `libntc.lib` from DLL exports, and touches `NTC.Build.cs` so UBT automatically switches to `NTC_WITH_LIBNTC=1`. Without the SDK, the plugin still compiles and loads cleanly (`NTC_WITH_LIBNTC=0`) and returns clear errors on compress/decode calls.

### 3. Run Preflight Analysis
In the Content Browser, right-click a material folder under `/Game/` → **NTC → Analyze Folder for NTC (Preflight)**.
Check the report:
- `RECOMMENDED` / `MARGINAL`: non-VT ratio and net savings pass the breakeven gate.
- `BLOCKED`: VT dominates, or net savings don't justify runtime overhead — keep standard UE textures/VT for this folder.

### 4. Create Bindings, Train, and Hook Up Your Level
1. Right-click the folder → **NTC → Create NTC Bindings for Folder** (deduplicates identical texture combinations, generates `TS_*` / `NB_*` / stripped `MI_*_NTC` under `<Folder>/NTC/`, and queues background CUDA compression).
2. Save the generated assets once training completes.
3. Attach bindings to your level / static meshes via Python or Editor Utility Blueprint:
   ```python
   import unreal
   world = unreal.EditorLevelLibrary.get_editor_world()
   unreal.NTCEditorLibrary.bind_level_actors(world, "/Game/YourFolder/NTC")
   unreal.NTCEditorLibrary.replace_static_mesh_materials_with_ntc("/Game/YourFolder", "/Game/YourFolder/NTC")
   ```
4. (Optional) Call `UNTCSubsystem::WarmupDevice` on your loading screen to initialize the DX12 decode device ahead of gameplay.

### 5. Enable Cook Stripping & Package
Open **Project Settings → Plugins → NTC**, enable **Strip Source Textures When Cooking**, and package for `Win64`. Check `LogNTC` in the Cook log to verify stripped textures (`Phase=Cook NeverCook`) and any protected shared textures (`kept shared source texture`).

---

## Project Settings (`Project Settings → Plugins → NTC`)

| Setting | Default | Purpose |
| :--- | :---: | :--- |
| `bStripSourceTexturesWhenCooking` | `false` | Marks unshared NTC source textures as `NeverCook` during packaging |
| `bEnablePreflightGate` | `true` | Blocks `BindFolder` if preflight verdict is `Blocked` |
| `MinNonVTPixelRatio` | `0.50` | Minimum non-VT texture pixel area ratio (0.0–1.0) |
| `MinNetSavingsMB` | `20.0` | Minimum estimated net savings (MB) after `libntc.dll` overhead |
| `RuntimeOverheadMB` | `6.67` | Fixed packaged footprint of `libntc.dll` |
| `MinChannelsPerSet` | `3` | Skips 1–2 channel BC4 sets that typically inflate at 5 bpp |
| `MinTextureDimension` | `512` | Skips small textures (`max(W, H) < 512`) |
| `DefaultBitsPerPixel` | `5.0` | Target bpp for estimation and newly created `UNTCTextureSet` assets |
| `EstimatedBcnPackagedRatio` | `0.66` | Empirical post-pak compression ratio for BCn mip chains |

---

## Known Limitations & Trade-Offs

- **Not for Virtual Textures:** On-Load decodes transient `NeverStream = true` `UTexture2D` assets and cannot feed UE's VT physical pool.
- **No VRAM Savings (Temporary Decode Spike):** Decoded textures reside in VRAM as standard BCn mip chains; because decode runs on an independent D3D12 device with CPU readback, expect a transient VRAM/RAM spike during decode.
- **First-Decode Cold-Start Stall (~3 s):** First decode triggers LibNTC Compute PSO compilation on the game thread. Best suited for loading-screen transitions or scenes with concentrated non-VT textures where build size is the primary bottleneck.
- **16-Channel Limit per Set:** Enforced by LibNTC (`NTC_MAX_CHANNELS = 16`); materials exceeding 16 non-VT channels are cleanly skipped and reported.
- **Win64 Only:** Linux, macOS, mobile, and consoles are not supported in v0.2.0.

---

## Repository Layout

```text
/
├─ Plugins/NTC/          Standalone UE 5.8 plugin (NTC Runtime + NTCEditor + ThirdParty/LibNTC placeholder)
├─ Host/                 Minimal UE 5.8 comparison project (L_Compare_NTC vs L_Compare_Standard + telemetry HUD)
├─ Scripts/
│  ├─ SetupLibNTC.ps1    One-command NVIDIA LibNTC SDK assembler (DLL + headers + import .lib)
│  └─ PackPluginRelease.ps1  Builds a clean, license-compliant plugin-only ZIP for GitHub Releases
├─ docs/                 Technical spec, build logs, and 2×2 VT benchmark report (Chinese)
├─ reference/            Archived engine-agnostic core from the legacy Godot 0.1.1 implementation (reference only)
├─ LICENSE               MIT License (repository code & docs)
├─ NOTICE.md             Third-party notices (NVIDIA RTX SDKs License, Unreal Engine EULA)
└─ LICENSES/             Full third-party license text
```

---

## Documentation

- [Plugin Internals & Module Guide](Plugins/NTC/README.md)
- [2×2 Virtual Texture Benchmark & Engineering Conclusions (ZH)](docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md)
- [On-Load Design Decisions & Scope (ZH)](docs/On-Load/NTC-UE-OnLoad.md)
- [Build, Cook, Shipping & Robustness Test Log (ZH)](docs/On-Load/NTC-UE-OnLoad-Build.md)
- [Overall Technical Spec v0.3 (ZH)](docs/NTC-UE-Spec.md)
- [Virtual Texture Dual-Baseline Routes & Trade-Offs (ZH)](docs/On-Sample/NTC-UE-VT-Routes-And-Tradeoffs.md)
- [Plan A: Real-Time VT Page Producer Spec (ZH)](docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md)
- [Plan B: Offline / Path Tracer Spec (ZH)](docs/On-Sample/NTC-UE-PlanB-Offline-Spec.md)

---

## License

- Repository C++ source, scripts, and documentation: **[MIT License](LICENSE)**, Copyright (c) 2026 cn2005.
- **NVIDIA LibNTC & `.ntc` format:** Governed by the **[NVIDIA RTX SDKs License](LICENSES/NVIDIA-RTX-SDKs.txt)** — **NOT MIT**. You must obtain the SDK directly from NVIDIA and comply with its redistribution terms (you may not redistribute `libntc.dll` as a standalone SDK).
- **Unreal Engine integration:** Subject to the Epic Games Unreal Engine EULA. See [NOTICE.md](NOTICE.md) for full details.
