# UE-NTC: NVIDIA RTX Neural Texture Compression for Unreal Engine 5.8

**English** | [简体中文](README.zh-CN.md)

An Unreal Engine 5.8 integration of [NVIDIA RTX Neural Texture Compression](https://github.com/NVIDIA-RTX/RTXNTC) (`LibNTC v0.10.1-beta`) built around **on-demand Virtual Texture page decompression**.

Instead of decoding entire textures into memory at level load or running a neural network inside every pixel shader, this project hooks directly into Unreal Engine's **Streaming Virtual Texture (SVT)** feedback loop. Missing texture tiles are reconstructed on the GPU via a single RDG Compute pass and block-compressed directly into UE's native BC7/BC5/BC4 physical pools. Once a page is resident, rendering uses **100% standard UE Virtual Texture hardware sampling**—zero per-frame neural shader overhead, zero material graph changes, and zero global shader permutation growth.

> This is an independent engineering project and is **not** affiliated with NVIDIA or Epic Games.

---

## 1. The Problem & Design Choice

NVIDIA NTC compresses an entire PBR material set (e.g., BaseColor, Normal, Roughness, Metallic, AO across all mip levels) into a compact 4-bit-per-channel latent feature grid plus a small INT8 MLP (~9.5 KB of weights). Integrating it into a modern UE5 renderer exposes a fundamental trade-off across three possible architectures:

| Integration Strategy | Disk / Package Size | Steady-State GPU Cost | Hardware Anisotropic Filtering | Material / Shader Impact | Runtime VRAM vs. Native SVT |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Load-Time Decode** *(On-Load)* | Smaller (for non-VT assets) | Native BCn | Preserved | Breaks VT streaming; forces full-texture decode stalls on load | Much higher (loses VT streaming) |
| **Per-Pixel Shader Inference** *(On-Sample)* | Smaller | High (MLP evaluated every frame per pixel) | Lost or requires stochastic filtering | Modifies global material shaders / BasePass | Lower (latent stored directly in VRAM) |
| **On-Miss VT Page Producer** *(This Project)* | **Smaller** | **Native BCn (0 MLP dispatches when pages are resident)** | **100% Preserved** | **Zero material or BasePass shader changes** | **Comparable + bounded latent overhead** *(does not reduce VRAM below native SVT)* |

**Why this project chooses the VT Page Producer architecture:**
Modern UE5 scenes rely heavily on Streaming Virtual Textures. Decoding NTC on load breaks SVT streaming and causes multi-second level-load stalls; running MLP inference per pixel breaks hardware texture filtering and taxes every rendered frame. By treating NTC as a custom `IVirtualTexture` producer, neural decompression runs **only on VT page misses**, amortizing compute cost over camera movement while keeping steady-state rendering identical to native UE5.

*(Be explicit about the boundary: because decoded tiles live as standard BC7/BC5/BC4 pages in UE's VT physical pool alongside the latent grids, this architecture targets **packaged build size reduction with native 60 FPS VT rendering**—it does **not** reduce VRAM below native SVT.)*

---

## 2. How It Works

```text
[Offline / Editor]
  Source PBR Virtual Textures ──► CUDA Compression (LibNTC) ──► UNTCTextureSet (.ntc BulkData)
                                                                  + lightweight UNTCVirtualTextureLayer proxies

[Runtime — Steady-State Frame]
  Standard UE Material VT Sample ──► Native UE VT Page Table & Physical Pool (BC7 / BC5 / BC4)
                                       │
                                       │  (Only when a requested tile is missing)
                                       ▼
[Runtime — VT Page Miss (RDG Compute on Main D3D12 Device)]
  UE VT Feedback ──► Shared FNTCVirtualTextureProducer (1 producer per PBR texture set)
    1. RequestPageData() : Ensure required neuralMip & neuralMip+1 latent levels are resident
                           (asynchronous CPU GDeflate decompression + render-thread upload if not)
    2. ProducePageData() : Queue (vLevel, vAddress, LayerMask, TargetPhysicalPoolSlots)
    3. Finalize(RDG)     : Coalesce same-frame requests for the same tile across physical pools
        ├─ Pass 1 [Compute]: Run NTC DP4a INT8 MLP once per tile (TileSize + 2×BorderSize)
        │                    ──► decode up to 8 PBR layers simultaneously into transient RDG textures
        └─ Pass 2 [Compute]: Run UE's FCopyCompressCS with UAV Format Aliasing
                             ──► write BC7 / BC5 / BC4 blocks directly into UE's VT physical pool
```

1. **Drop-in Material Compatibility**: Each PBR channel (BaseColor, Normal, Roughness, etc.) is represented in material instances by a lightweight `UNTCVirtualTextureLayer` (`UTexture` subclass returning `MCT_TextureVirtual`). Existing Master Materials, StaticMeshes, and Levels require **no edits**.
2. **One MLP Evaluation per Missing Tile**: All PBR channels of a texture set share a single `IVirtualTexture` producer. When UE requests multiple channels for the same tile in the same frame, the finalizer coalesces them so the MLP executes **once** for that tile (including the `TileBorderSize` border needed for seamless hardware filtering).
3. **Zero-Copy Pool Write**: When `GRHISupportsUAVFormatAliasing` is available (standard on D3D12), Pass 2 binds the destination BC7/BC5/BC4 physical pool texture as a `PF_R32G32B32A32_UINT` / `PF_R32G32_UINT` UAV and writes compressed blocks in place—zero intermediate GPU copies and zero CPU readbacks.
4. **Strict Threading & Budget Controls**: Background worker threads perform only CPU GDeflate decompression; all RHI uploads and dispatches stay on UE's main D3D12 device and Render Dependency Graph (RDG), throttled globally by `r.NTC.VT.MaxPagesPerFrame`.

---

## 3. Minimal Engine Modifications (UE 5.8.4 Fork)

This design keeps engine modifications strictly minimal—**13 files across 2 focused commits** on top of `UnrealEngine 5.8.4-release`, with **zero edits** to `MaterialTemplate.ush`, `HLSLMaterialTranslator`, BasePass shaders, or shader permutations:

- **Engine Fork Branch (Private under Epic Games EULA)**: [`cn2005/UnrealEngine@5.8.4-ntc-plan-a`](https://github.com/cn2005/UnrealEngine/tree/5.8.4-ntc-plan-a)
  - *Note*: GitHub forks of `EpicGames/UnrealEngine` are private by Epic Games policy and return 404 unless your GitHub account is linked to Epic Games. Anyone can review the exact 13-file diffs directly in this public repository:

| Patch | Scope | Why It Is Needed |
| :--- | :--- | :--- |
| [`P-A1-PF_B4G4R4A4.patch`](docs/On-Sample/patches/P-A1-PF_B4G4R4A4.patch) | 7 files (`Core`, `CoreUObject`, `RHI`, `RenderCore`, `D3D12RHI`, `Renderer`) | LibNTC stores latent grids in `DXGI_FORMAT_B4G4R4A4_UNORM`, which UE 5.8 lacks in `EPixelFormat`. Adding `PF_B4G4R4A4` keeps latent grids at 1× VRAM with free hardware bilinear filtering instead of software unpacking or 2× expansion. |
| [`P-A2-GetProducerLayerIndex.patch`](docs/On-Sample/patches/P-A2-GetProducerLayerIndex.patch) | 6 files (`Engine`, `Renderer/VT`) | UE 5.8 hardcodes `ProducerLayerIndex = 0` when building material VT stacks. This patch adds `FVirtualTexture2DResource::GetProducerLayerIndex()`, fixes physical layer lookup for subset VT stacks in `FAllocatedVirtualTexture` and `FVirtualTextureSystem`, and exports UE's built-in `FCopyCompressCS` (`ENGINE_API`) for reuse by the plugin. |

---

## 4. Benchmarks & Verification

### 4.1 Full-Scene Win64 Shipping Benchmark (`DerelictCorridor`)

Tested on Epic's Fab environment `DerelictCorridor` (311 Streaming Virtual Textures). An automated editor batch tool grouped 215 Material Instances (718 VT slots / 300 unique source VTs) into **126 shared `UNTCTextureSet` assets** (284.67 MiB offline) + 376 proxy layers (0.98 MiB), with 0 failures and zero edits to meshes or master materials.

**Environment**: UE 5.8.4 Win64 Shipping · Oodle Kraken Level 4 `.pak` compression · `r.VT.TileSize=512` · NVIDIA GeForce RTX 5090 D.

| Metric | Native UE SVT (311 VT) | NTC VT Page Producer (126 Sets) | Delta |
| :--- | ---: | ---: | :--- |
| **Uncompressed Cooked Content** | 2,433.68 MiB | **1,620.21 MiB** | **-813.47 MiB (-33.4%)** |
| **Net Packaged Size** (`.pak` + `libntc.dll`) | 1,311.02 MiB | **1,126.38 MiB** *(1,119.71 + 6.67)* | **-184.64 MiB (-14.1%)** |
| **Map Load Time** | 873.76 ms | **841.73 ms** | **-32.03 ms (-3.7%)** |
| **First-Frame Total Time** | 1,134.25 ms | **1,054.63 ms** | **-79.62 ms (-7.0%)** |
| **Max Frame Time in Capture Window** | 1,704.96 ms | **1,051.67 ms** | **-653.29 ms (-38.3%)** |
| **DXGI VRAM** (Base → Peak → Steady) | 2,538 → 4,847 → **4,847 MB** | 2,550 → 5,718 → **5,363 MB** | Steady **+515 MB** *(Latent 275.5 + Weights 1.1 MB)* |
| **Process RAM** (Base → Peak → Steady) | 1,731 → 2,206 → **2,198 MB** | 1,655 → 3,011 → **2,918 MB** | Steady **+720 MB** *(resident `.ntc` 273.9 MB)* |
| **Active Shared Producers / Produced Tiles** | 0 / 0 | **120 / 669** | Synchronous decode: `0.00 ms` |
| **Page Miss → Ready Latency** (P50 / P95 / P99) | — | **3.22 / 377.96 / 391.20 ms** | Burst tail shaped by `MaxPagesPerFrame=32` |

> **Why is `.pak` reduction (-14.1%) smaller than raw cooked reduction (-33.4%)?**
> 1. Both packages share ~1.04 GiB of non-texture fixed content (626.7 MiB uncompressed Nanite geometry + 416.2 MiB engine/shader/OIDN base), plus ~234.4 MiB of uncompressed source VTs retained by Cook protection because they remain referenced as default parameters on master materials.
> 2. Standard BCn textures compress heavily under Oodle Kraken (~50%), whereas `.ntc` payloads are already high-entropy compressed streams with minimal additional Oodle gain.

### 4.2 Single-Asset RenderDoc Capture (2K 5-Channel PBR, `Tile=128+4`, RTX 5090 D)

Captured immediately after `r.VT.Flush` (`T+1` page-miss burst of 5 tiles across BaseColor, Normal, Roughness, Metallic, AO):
- **Per-tile GPU cost**: **1×** `NTC.VT.PageDecompressMulti` (`0.0281 ms` warm avg; `0.0392 ms` cold first tile) + **5×** `NTC.VT.CompressBCn` (`BC7 + BC5 + 3×BC4`, `0.0148 ms` total avg) = **`0.0452 ms/tile`**.
- **Memory transfers**: **0** intermediate tile copies (`CopyCompressedTile`), **0** CPU readbacks.
- **Steady-state frame**: **0** NTC compute dispatches; BasePass binds only UE's native `VirtualTexture_PageTable` and `VirtualTexture_Physical` (`BC7`, `BC5`, `3×BC4`).

---

## 5. Key Engineering Problems Solved

Two real engine-level bugs surfaced during full-scene bring-up and shaped the final architecture:

1. **Eliminating a +3.02 GB Multi-Format VT Physical Pool Explosion**
   - Grouping all layers of a texture set into `NumPhysicalGroups = 1` meant every distinct format combination across 126 sets (e.g., `[BC7, BC5, BC4]`, `[BC7, BC5, BC4, BC4]`, `[BC7, BC7, BC5, BC4, BC4]`) forced UE to allocate a separate multi-layer physical pool, driving peak DXGI VRAM to **8,745 MB**.
   - **Fix**: Assign each layer its own `PhysicalGroup` (`NumPhysicalGroups = NumLayers`) so the entire scene converges onto UE's 3 standard single-layer pools (`BC7`, `BC5`, `BC4`). In `FNTCVirtualTextureFinalizer::Finalize`, coalesce same-frame `(vLevel, vAddress)` requests across physical groups before dispatching—preserving **1× MLP inference per tile** while dropping peak DXGI VRAM by **-3,024 MB** (8,745 → 5,718 MB).

2. **UE 5.8 Async RDG Setup Task Thread Safety**
   - In UE 5.8, `FVirtualTextureSystem::BeginUpdate` invokes `RequestPageData` and `ProducePageData` from background worker threads via `FRDGBuilder::AddCommandListSetupTask` (`IsInRenderingThread() == false`), triggering render-thread assertions and lock-ordering hazards.
   - **Fix**: Decoupled producer state gating, tile queueing, and global LRU/budget bookkeeping with non-nested mutexes and added worker-thread regression tests (14 D3D12 SM6 automation tests passing).

---

## 6. Known Implementation Limitations

This repository validates the **architectural path** end-to-end; the following implementation gaps are intentionally documented rather than concealed:

1. **Logical-Only Latent LRU Eviction**: `FNTCVTSharedProducerRegistry` allocates the full `Texture2DArray` mip chain upfront. LRU eviction currently marks fine neural mips non-resident in the state machine without releasing or shrinking underlying D3D12 allocations (e.g., via on-demand mip reallocation or D3D12 Reserved/Tiled Resources).
2. **RAM-Resident Compressed `.ntc` Payloads**: Active producers currently hold their compressed `.ntc` bytes in process RAM (`273.9 MB` across 120 sets) rather than streaming individual `neuralMip` byte ranges from disk via `FByteBulkData` / `IAsyncReadFileHandle`.
3. **Pending Quality & Mid-Range GPU Benchmarks**: Current timings were captured on an RTX 5090 D. Quantitative visual metrics (PSNR, SSIM, normal angular error comparing NTC + real-time `FCopyCompressCS` against offline BC7) and mid-range 8 GB GPU (RTX 3060/4060) 512-tile profiling are not yet recorded.
4. **Incomplete Runtime Fallback Binding**: When capability checks fail and `FallbackSourceVT` is present, `UNTCVirtualTextureLayer::CreateResource()` currently logs a diagnostic warning and returns `nullptr` rather than delegating to `FallbackSourceVT`'s resource.

---

## 7. Quick Start

### Prerequisites
- **Platform / RHI**: Windows x86_64 (`Win64`), D3D12, Shader Model 6.4+ (DP4a).
- **Engine**: UE 5.8.4 built from [`cn2005/UnrealEngine@5.8.4-ntc-plan-a`](https://github.com/cn2005/UnrealEngine/tree/5.8.4-ntc-plan-a) (or apply `P-A1` + `P-A2` patches manually to official `5.8.4-release`).
- **SDK**: [NVIDIA RTX NTC `v0.10.1-beta`](https://github.com/NVIDIA-RTX/RTXNTC) (CUDA-capable NVIDIA GPU required for offline compression in Editor).

### Setup & Workflow
1. **Build the patched UE 5.8.4 engine** (`5.8.4-ntc-plan-a` branch).
2. **Clone this repository** and copy `Plugins/NTC` into your project's `Plugins/` folder (or open the included comparison project `Host/NTC.uproject`).
3. **Stage LibNTC binaries and headers** (excluded from this repo per NVIDIA's license):
   ```powershell
   .\Scripts\SetupLibNTC.ps1 -NtcZipPath "<path-to-LibNTC-v0.10.1-beta.zip>" -HeadersDir "<path-to-RTXNTC-Library/include>"
   ```
4. **Convert a content folder in Editor**:
   - Run `UNTCEditorLibrary::ConvertFolderToPlanAVT` to automatically bucket compatible VT textures, train `.ntc` payloads, generate `UNTCVirtualTextureLayer` proxies, and rebind Material Instance slots non-destructively.
   - Roll back cleanly at any time via `UNTCEditorLibrary::RestorePlanAVTMaterialsInFolder`.
   - Inspect live runtime metrics in console via `NTC.VT.DumpStats` / `NTC.VT.ResetStats`, and tune via `r.NTC.VT.Enable`, `r.NTC.VT.MaxPagesPerFrame`, `r.NTC.VT.LatentCacheMB`, and `r.NTC.VT.UseBlockCompression`.

---

## 8. Secondary Option: Zero-Engine-Patch On-Load Mode

For projects that **cannot build UE from source** and use primarily **standard non-VT** PBR textures, the plugin retains its pure-plugin **On-Load** workflow (`NTC` + `NTCEditor`, shipped in `v0.2.0`):
- Decodes `.ntc` payloads on a dedicated D3D12 device into transient BCn `UTexture2D` assets at load time (**-55.6%** net package size on a 124-set non-VT scene), with built-in preflight breakeven gating and shared-texture Cook protection.
- **Not recommended for VT-heavy scenes** (causes multi-second load stalls and memory spikes; see [docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md](docs/On-Load/NTC-UE-OnLoad-VT-Benchmark.md)).

---

## 9. Documentation & Licensing

- **VT Page Producer Spec & Trade-Offs**: [NTC-UE-PlanA-Realtime-Spec.md](docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md) · [NTC-UE-VT-Routes-And-Tradeoffs.md](docs/On-Sample/NTC-UE-VT-Routes-And-Tradeoffs.md)
- **Zero-Patch On-Load Docs**: [NTC-UE-OnLoad.md](docs/On-Load/NTC-UE-OnLoad.md) · [NTC-UE-OnLoad-Build.md](docs/On-Load/NTC-UE-OnLoad-Build.md)
- **Changelog**: [CHANGELOG.md](CHANGELOG.md)
- **Licenses**:
  - Plugin C++ / HLSL source & documentation: [MIT License](LICENSE).
  - Engine patches (`P-A1`, `P-A2`) & UE 5.8.4 fork: Epic Games Unreal Engine EULA.
  - NVIDIA LibNTC (`libntc.dll` & headers): NVIDIA RTX SDKs License (not redistributed here; see [NOTICE.md](NOTICE.md)).
