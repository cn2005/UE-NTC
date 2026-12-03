# NTC for Unreal Engine 5.8 (`UE-NTC`)

**English** | [简体中文](README.zh-CN.md)

**Real-Time Neural Texture Compression (Plan A — UE 5.8 Virtual Texture Page Producer)** integrating [NVIDIA RTX Neural Texture Compression](https://github.com/NVIDIA-RTX/RTXNTC) (`LibNTC v0.10.1-beta`) into Unreal Engine 5.8's native Streaming Virtual Texture (SVT) pipeline via **two minimal engine patches (13 files)** and a modular runtime/editor plugin (`NTC` / `NTCVTProducer` / `NTCEditor`).

> **Scope & Honest Positioning**
> - **Primary Mode — Plan A (Real-Time VT Page Producer, `v0.3.0`)**: Runs bounded, page-level GPU MLP inference **only on UE VT Page Miss**, then block-compresses directly into UE's native BC7/BC5/BC4 physical pools via RDG Compute + UAV Format Aliasing. Steady-state frames incur **zero BasePass MLP cost**, **zero shader permutation bloat**, and retain **100% native hardware VT anisotropic filtering**.
> - **Does NOT reduce VRAM below native SVT**: Plan A trades a bounded VRAM/RAM footprint (Latent grid + Weights + compressed `.ntc` payload) for packaged build size reduction and native 60 FPS VT rendering.
> - **Secondary Mode — On-Load (Zero Engine Patch)**: Retained for **non-VT** PBR assets only; see [Secondary Mode: On-Load](#secondary-mode-on-load-zero-engine-patch) and [docs/On-Load/](docs/On-Load/NTC-UE-OnLoad.md).

This repository is **not** an official NVIDIA or Epic Games product.

---

## UE 5.8.4 Engine Fork (Plan A)

Plan A requires two minimal, reviewable engine patches (`P-A1` + `P-A2`, 13 files total) on top of `UnrealEngine 5.8.4-release`:

- **Private UE 5.8.4 Fork Branch**: [`cn2005/UnrealEngine@5.8.4-ntc-plan-a`](https://github.com/cn2005/UnrealEngine/tree/5.8.4-ntc-plan-a)
  - *Epic Games EULA Notice*: Per the Unreal Engine EULA, forks of `EpicGames/UnrealEngine` are private and accessible only to GitHub accounts linked to Epic Games. If you do not have Epic GitHub access (404 on the link above), you can directly inspect the exact engine diffs in this public repository:
    - [`docs/On-Sample/patches/P-A1-PF_B4G4R4A4.patch`](docs/On-Sample/patches/P-A1-PF_B4G4R4A4.patch) — Registers `PF_B4G4R4A4` mapped to `DXGI_FORMAT_B4G4R4A4_UNORM` (7 files) for 1× Latent VRAM + hardware bilinear filtering.
    - [`docs/On-Sample/patches/P-A2-GetProducerLayerIndex.patch`](docs/On-Sample/patches/P-A2-GetProducerLayerIndex.patch) — Propagates `GetProducerLayerIndex()` for multi-layer shared producers, fixes physical layer indexing in `FAllocatedVirtualTexture`, allows subset physical groups in `FVirtualTextureSystem`, and exports `FCopyCompressCS` (6 files).
  - **Zero modifications** to `MaterialTemplate.ush`, `HLSLMaterialTranslator`, BasePass shaders, or global shader permutations.

---

## Plan A Architecture & Data Flow

```text
[Offline / Editor]
  Source PBR VT Sets ──► CUDA Training (LibNTC) ──► UNTCTextureSet (.ntc BulkData)
                                                      + lightweight UNTCVirtualTextureLayer proxies

[Runtime — Steady-State Frame (Zero NTC Shader Cost)]
  Standard Material VT TextureSample ──► UE Native VT Page Table & Physical Pool (BC7 / BC5 / BC4)
                                              │ (on VT Page Miss)
                                              ▼
  FVirtualTextureSystem Feedback ──► FNTCVirtualTextureProducer (1 shared producer per UNTCTextureSet)
    ├─ 1. RequestPageData(): Check neuralMip & neuralMip+1 residency; async CPU GDeflate if missing
    ├─ 2. ProducePageData(): Queue (vLevel, vAddress, LayerMask, TargetLayers[])
    └─ 3. FNTCVirtualTextureFinalizer::Finalize(FRDGBuilder&)
            ├─ Coalesce same-frame (vLevel, vAddress) requests across per-layer PhysicalGroups
            ├─ Pass 1 (RDG Compute): FNTCPageDecompressCS (DP4a INT8 MLP, 1× per tile → up to 8 layers)
            └─ Pass 2 (RDG Compute): UE FCopyCompressCS + GRHISupportsUAVFormatAliasing → BC7/BC5/BC4 Pool
```

### Key Engineering Highlights
- **3.02 GB VRAM Peak Reduction via Physical Pool Redesign**: Putting all layers in `NumPhysicalGroups = 1` caused UE to allocate separate multi-layer physical pools for every format permutation across 126 texture sets (8,745 MB peak VRAM). Splitting into per-layer `PhysicalGroup`s converged the entire scene onto UE's 3 single-layer pools (BC7 / BC5 / BC4), while `FNTCVirtualTextureFinalizer::Finalize` coalesces same-frame `(vLevel, vAddress)` misses to preserve **1× MLP inference per tile**, cutting DXGI peak VRAM by **-3,024 MB** (8,745 → 5,718 MB).
- **UE 5.8 Async RDG Setup Task Safety**: Resolved thread assertions and lock-order races caused by `FVirtualTextureSystem::BeginUpdate` invoking `RequestPageData` / `ProducePageData` on background worker threads via `AddCommandListSetupTask`.
- **Non-Destructive Whole-Scene Tooling**: `UNTCEditorLibrary::ConvertFolderToPlanAVT` (with same-resolution bucketing, 16-channel / 8-slot auto-splitting, and cross-material deduplication) + `RestorePlanAVTMaterialsInFolder` for one-click lossless rollback, with zero edits to StaticMeshes, PackedLevelActors, Levels, or Master Materials.

---

## Measured Benchmarks (Win64 Shipping, UE 5.8.4)

### 1. Full Scene: `DerelictCorridor` (311 SVT, 215 `MI_*`, 718 VT Slots → 126 Shared `UNTCTextureSet`)

Same-machine, same-config Win64 Shipping comparison (`Oodle Kraken Level 4`, `r.VT.TileSize=512`, NVIDIA GeForce RTX 5090 D):

| Metric | `A_Std_VT` (Native 311 SVT) | `PlanA_VT` (126 NTC Sets) | Delta (`PlanA_VT` vs `A_Std_VT`) |
| :--- | ---: | ---: | ---: |
| **Uncompressed Cooked Content** | 2,433.68 MiB | **1,620.21 MiB** | **-813.47 MiB (-33.4%)** |
| **Net Packaged Content (`.pak` + `libntc.dll`)** | 1,311.02 MiB | **1,126.38 MiB** | **-184.64 MiB (-14.1%)** |
| **Map Load Time (`MapLoadMs`)** | 873.76 ms | **841.73 ms** | **-32.03 ms (-3.7%)** |
| **First-Frame Total (`FirstFrameTotalMs`)** | 1,134.25 ms | **1,054.63 ms** | **-79.62 ms (-7.0%)** |
| **Window Max Frame Time (`MaxFrameTimeMs`)** | 1,704.96 ms | **1,051.67 ms** | **-653.29 ms (-38.3%)** |
| **DXGI VRAM (Base → Peak → Steady)** | 2,538 → 4,847 → **4,847 MB** | 2,550 → 5,718 → **5,363 MB** | Steady **+515 MB** (Latent 275.5 + Weights 1.1 MB) |
| **Process RAM (Base → Peak → Steady)** | 1,731 → 2,206 → **2,198 MB** | 1,655 → 3,011 → **2,918 MB** | Steady **+720 MB** (`.ntc` resident 273.9 MB) |
| **Active Shared Producers / Pages Produced** | 0 / 0 | **120 / 669** | Zero sync decode (`DecodeMs = 0.00`) |
| **Page Miss → Ready (P50 / P95 / P99)** | — | **3.22 / 377.96 / 391.20 ms** | P50 3.22 ms; burst tail shaped by `MaxPagesPerFrame=32` |

> *Context*: Both builds include 626.7 MiB uncompressed Nanite geometry and 416.2 MiB fixed engine/shader/OIDN base. ~234.4 MiB of uncompressed source VTs remain protected by `OnModifyCook` because they are still referenced as default parameters on master materials (`M_Walls`, etc.).

### 2. Single-Asset RenderDoc Verification (2K 5-Channel PBR, `Tile=128+4`, RTX 5090 D)

- **Page-Miss Frame (`r.VT.Flush`, `T+1`, 5 tiles)**:
  - Exactly **1× `NTC.VT.PageDecompressMulti(Mask=0x1F)`** per tile (`0.0281 ms` warm avg) + **5× `NTC.VT.CompressBCn`** (`BC7 + BC5 + 3×BC4`, `0.0148 ms` total avg) = **`0.0452 ms/tile`**.
  - **0× `CopyCompressedTile`** (100% `GRHISupportsUAVFormatAliasing` direct pool write), **0× CPU Readback**.
- **Steady-State Frame**: BasePass binds native `VirtualTexture_PageTable` + `VirtualTexture_Physical` (`BC7` + `BC5` + `3×BC4`), **0× NTC Compute Dispatches**.

Full specification, RenderDoc logs, and postmortems: [docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md](docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md) · [docs/On-Sample/NTC-UE-VT-Routes-And-Tradeoffs.md](docs/On-Sample/NTC-UE-VT-Routes-And-Tradeoffs.md).

---

## Known Engineering Limitations

This project is an engineering showcase focused on validating the **Plan A architectural path** end-to-end. The following known implementation gaps are intentionally documented rather than hidden:

1. **Logical-Only Latent LRU Eviction (VRAM Not Yet Reclaimed)**: `FNTCVTSharedProducerRegistry` allocates the full `Texture2DArray` mip chain upfront; LRU eviction currently marks mips non-resident in the state machine without shrinking/reclaiming underlying D3D12 allocations (e.g., via on-demand mip reallocation or Reserved/Tiled Resources).
2. **Compressed `.ntc` Payloads Resident in Process RAM**: Each active producer retains its compressed `.ntc` payload in RAM (`+273.9 MB` across 120 sets) rather than streaming individual `neuralMip` ranges from disk via `FByteBulkData` / `IAsyncReadFileHandle`.
3. **Hardware & Image Quality Benchmarks Pending**: Current measurements were captured on an RTX 5090 D; quantitative image quality metrics (PSNR/SSIM/normal angular error comparing NTC + `FCopyCompressCS` against native offline BC7) and 8 GB mid-range GPU (RTX 3060/4060) 512-tile profiling are not yet recorded.
4. **Runtime Fallback Stub**: When `FNTCVTCapabilityPolicy` evaluates `FallbackToSourceSVT`, `UNTCVirtualTextureLayer::CreateResource()` currently logs a warning and returns `nullptr` rather than binding `FallbackSourceVT`'s resource.

---

## Quick Start (Plan A)

### Requirements
- **OS & RHI**: Windows x86_64 (Win64), D3D12, Shader Model 6.4+ (DP4a).
- **Engine**: UE 5.8.4 source build from [`cn2005/UnrealEngine@5.8.4-ntc-plan-a`](https://github.com/cn2005/UnrealEngine/tree/5.8.4-ntc-plan-a) (or apply `P-A1` + `P-A2` patches manually to official `5.8.4-release`).
- **SDK**: [NVIDIA RTX NTC `v0.10.1-beta`](https://github.com/NVIDIA-RTX/RTXNTC) (CUDA-capable NVIDIA GPU required for offline compression in Editor).

### Setup Steps
1. **Build the patched UE 5.8.4 fork** (branch `5.8.4-ntc-plan-a`).
2. **Clone this repository** and place `Plugins/NTC` into your project's `Plugins/` directory (or open `Host/NTC.uproject`).
3. **Assemble LibNTC binaries/headers** (not redistributed per NVIDIA license):
   ```powershell
   .\Scripts\SetupLibNTC.ps1 -NtcZipPath "<path-to-LibNTC-v0.10.1-beta.zip>" -HeadersDir "<path-to-RTXNTC-Library/include>"
   ```
4. **Convert a folder of VT Material Instances in Editor**:
   - Call `UNTCEditorLibrary::ConvertFolderToPlanAVT` (or right-click an existing `UNTCTextureSet` to generate `UNTCVirtualTextureLayer` assets).
   - Inspect runtime stats via console commands: `NTC.VT.DumpStats`, `NTC.VT.ResetStats`, and CVars `r.NTC.VT.Enable`, `r.NTC.VT.MaxPagesPerFrame`, `r.NTC.VT.LatentCacheMB`, `r.NTC.VT.UseBlockCompression`.
   - Roll back losslessly at any time via `UNTCEditorLibrary::RestorePlanAVTMaterialsInFolder`.

---

## Secondary Mode: On-Load (Zero Engine Patch)

For projects that **cannot modify UE engine source** and use primarily **non-Virtual Texture** PBR assets, this plugin retains the `v0.2.0` **On-Load** path (`NTC` + `NTCEditor` modules):
- Decodes `.ntc` payloads on a dedicated DX12 device into transient `UTexture2D` BCn textures at load time (`-55.6%` net package size on a 124-set non-VT scene, with built-in preflight breakeven gating and shared-texture Cook protection).
- **Not suitable for VT-dominated scenes** (causes load-time stalls and memory spikes; see [docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md](docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md)).
- Full On-Load documentation: [docs/On-Load/NTC-UE-OnLoad.md](docs/On-Load/NTC-UE-OnLoad.md) · [docs/On-Load/NTC-UE-OnLoad-Build.md](docs/On-Load/NTC-UE-OnLoad-Build.md).

---

## License & Compliance

- **Plugin C++ / HLSL & Documentation**: [MIT License](LICENSE).
- **Engine Patches (`P-A1`, `P-A2`) & Private UE Fork**: Governed by the Epic Games Unreal Engine EULA; distributed strictly as reviewable patches or via Epic-linked private GitHub forks.
- **NVIDIA LibNTC (`libntc.dll` & headers)**: Governed by the NVIDIA RTX SDKs License and excluded from this repository. See [NOTICE.md](NOTICE.md).
