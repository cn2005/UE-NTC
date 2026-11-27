# Plugins/NTC — On-Load Plugin for UE 5.8

Standalone Unreal Engine 5.8 plugin (`NTC` Runtime + `NTCEditor` Editor) for **non-Virtual Texture (non-VT)** NVIDIA RTX Neural Texture Compression (On-Load mode).

**Key contract:** On-Load compresses packaged build size only — decoded textures are standard BCn (`BC4`/`BC7`) `UTexture2D` assets and **do not reduce VRAM**.

## Architecture

- **`UNTCTextureSet` (L0):** Holds source texture slots (editor-only), target bpp, training steps, semantic mapping, reuse signature, and the embedded `.ntc` payload (`FByteBulkData`). `EnsureDecoded()` decodes once on an independent D3D12 device (preferring `DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE` via `IDXGIFactory6`) and caches transient BCn `UTexture2D` objects.
- **`UNTCMaterialBinding` & `UNTCMaterialBindingComponent` (L1):** Non-destructive consumer that binds decoded textures into a standard `UMaterialInstanceDynamic` via `SetTextureParameterValueByInfo` (supporting global, layered, and custom-named parameters). `OnSample` / `Mixed` are hidden in UI and explicitly rejected in v0.2.
- **`NTCEditor`:**
  - **Preflight Analyzer & Breakeven Gate:** Content Browser right-click → *Analyze Folder for NTC (Preflight)* / *Create NTC Bindings for Folder*. Enforces configurable non-VT pixel ratio (`MinNonVTPixelRatio = 0.50`), net package savings after `libntc.dll` (`MinNetSavingsMB = 20.0`), anti-inflation guards (`MinChannelsPerSet = 3`, `MinTextureDimension = 512`, per-set `.ntc < BCn`), and clean skipping of >16-channel materials.
  - **CUDA Training Queue:** Background-thread training sliced in 100-step chunks to avoid Windows TDR, with reuse-signature deduplication and post-compression inflation warnings.
  - **Cook Stripping with Shared-Texture Protection:** `bStripSourceTexturesWhenCooking` (default `false` in *Project Settings → Plugins → NTC*) marks unshared NTC source textures as `NeverCook`, while automatically preserving any source texture still referenced by non-NTC assets.

## SDK Setup (Required for Real Compression & Decode)

Target SDK: `NVIDIA-RTX/RTXNTC` **`v0.10.1-beta`** (headers from `RTXNTC-Library` commit `a8dca62`). Binaries and headers are excluded by the NVIDIA RTX SDKs License.

Use the helper script after downloading the official NVIDIA files:

```powershell
.\Scripts\SetupLibNTC.ps1 -SdkZipOrDir <path-to-RTXNTC_windows_x64_v0.10.1b.zip> -HeadersDir <path-to-RTXNTC-Library>
```

Expected layout after setup:

```text
Plugins/NTC/ThirdParty/LibNTC/
├─ include/libntc/
├─ lib/Win64/libntc.lib
└─ bin/Win64/libntc.dll
```

Without the SDK, `NTC.Build.cs` compiles cleanly with `NTC_WITH_LIBNTC=0`; compress/decode calls fail gracefully with clear `LogNTC` errors.

## Standalone Build Verification

```powershell
<UE5.8>\Engine\Build\BatchFiles\RunUAT.bat BuildPlugin -Plugin=<Path>\Plugins\NTC\NTC.uplugin -Package=<OutDir> -TargetPlatforms=Win64 -Rocket
```
