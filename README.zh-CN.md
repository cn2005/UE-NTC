# NTC for Unreal Engine（`ue-ntc`）

[English](README.md) | **简体中文**

面向 **Unreal Engine 5.8** 的 [NVIDIA RTX Neural Texture Compression](https://github.com/NVIDIA-RTX/RTXNTC)（`LibNTC v0.10.1-beta`）**On-Load 纯插件**，专为**非 Virtual Texture（非 VT）PBR 贴图集**设计，内置**盈亏平衡预检门控**与**共享贴图 Cook 保护**。

> **重要定位边界（使用前必读）**
> - **只省包体，不省显存。** On-Load 在运行时将 `.ntc` 解码为标准 BCn `UTexture2D`（`BC4`/`BC7`），再通过标准 MID 参数赋给材质。
> - **仅适用于非 VT 贴图占主导、且净省包体覆盖开销的场景。** 我们在 Epic Fab 官方大场景 `DerelictCorridor`（99.4% VT）上做的 [2×2 控制变量实测](docs/NTC-UE-OnLoad-VT-Benchmark.md) 证实：纯插件 On-Load 在 VT 主导场景中会导致包体膨胀与加载恶化。
> - **内置预检门控（Preflight Gate）：** 批量绑定前自动审计目标文件夹，默认要求**非 VT 像素面积占比 ≥ 50%** 且 **扣除 `libntc.dll`（6.67 MB）后预计净省包体 ≥ 20 MB**，同时自动跳过单/双通道 BC4 与小分辨率贴图，避免出现负优化。

本仓库**不是** NVIDIA 或 Epic Games 官方产品。

---

## 实测数据（Win64 Shipping，UE 5.8.4）

### 1. 单套 2K 5 通道非 VT PBR（`MetalPlates013`，5.0 bpp）

| 指标 | Standard BCn（含 Mip 链） | NTC On-Load（剥离源贴图） | 对比 |
| :--- | ---: | ---: | :--- |
| Cooked 原始资产 | 16.03 MB | 2.71 MB | **-83.1%**（5.92×） |
| 打包二次压缩（Deflate / Oodle） | 10.64 MB | 2.68 MB | **-74.8%**（3.97×） |
| 运行库固定开销 | 0 MB | 6.67 MB（`libntc.dll`） | 超过 1 套净正收益；建议 ≥ 4–5 套起用 |
| 首次冷启动解码 | — | `2,990 ms` 解码 / `2.81 ms` 上传 | 含独立 D3D12 设备 + 首次 Compute PSO 编译 |
| 热启动解码（后续 2K 套） | — | `25–38 ms` 解码 / `1–2 ms` 上传 | 按 `UNTCTextureSet` 缓存，重复 `Apply` 瞬时命中 |

### 2. 为什么限定非 VT？（Fab 大场景 `DerelictCorridor` 2×2 对照实测，99.4% VT）

| 组别 | 配置 | 压缩 `.pak` + DLL | 预暖后首帧加载 | RAM 峰值增量 | VRAM 峰值增量 | 结论 |
| :--- | :--- | ---: | ---: | ---: | ---: | :--- |
| **A** | 原版 Standard + VT（311 VT） | 751.34 MB | 733.6 ms | +343 MB | +653 MB | 官方基线 |
| **B** | 保留 VT + 仅 2 张非 VT 转 NTC | **762.38 MB（+1.5%）** | **4,178.6 ms（5.70×）** | +562 MB | +722 MB | **全面负优化** — 现已由预检门控自动拦截 |
| **C** | 关闭 VT（纯 BCn） | 714.95 MB（-4.8%） | 898.0 ms | +378 MB | +392 MB | 纯 BCn 基线 |
| **D** | 关闭 VT + 全量 NTC（124 套） | **317.75 MB（-57.7%）** | **5,536.1 ms（7.55×）** | **+1,922 MB（5.60×）** | **+1,813 MB（含 +779 MB 毛刺）** | 省包体但加载与瞬时内存代价过高 |

完整实验方法与排坑记录见 [docs/NTC-UE-OnLoad-VT-Benchmark.md](docs/NTC-UE-OnLoad-VT-Benchmark.md)。

---

## 核心能力

- **零引擎源码改动**：纯插件（`NTC` Runtime + `NTCEditor` Editor），已通过 `RunUAT BuildPlugin` 在 UE 5.8 Win64（Editor + Game Development + Game Shipping）独立构建验证。
- **内置预检分析与双门槛门控（`Analyze Folder for NTC (Preflight)`）**：
  - 跨材质贴图去重，统计非 VT 像素面积占比、估算打包后 BCn 体积与 `.ntc` 体积，扣除 6.67 MB 运行库开销；
  - 反膨胀护栏自动跳过少于 3 通道的 BC4 贴图集、小于 512px 的小图以及单套 `.ntc ≥ BCn` 的集合；
  - 超出 LibNTC 16 通道硬上限的材质整套跳过并报告，不静默丢槽；
  - 所有阈值可在 **Project Settings → Plugins → NTC** 中调整。
- **非破坏式材质接入**：不修改原材质/材质实例；为 MIC 自动生成剥离版 `MI_*_NTC`，完整保留标量、向量、静态开关与未接管辅助贴图，同时断开对源贴图的 Cook 硬引用。
- **通用材质兼容**：支持标准 PBR、压缩通道 ORM/ARM/MRAO、任意自定义参数名自动语义推断，以及多层材质 / Material Function 参数（`SetTextureParameterValueByInfo`）。
- **Cook 源贴图剥离 + 共享贴图保护**：开启 `bStripSourceTexturesWhenCooking` 后，仅对已被 NTC 引用且**不再被其他非 NTC 资产（未转换材质/UI/Decal/主材质默认节点）引用**的源贴图标 `NeverCook`，防止误删共享贴图导致 Cook 报错。
- **高性能 DX12 选卡与延迟加载**：独立 D3D12 设备通过 `IDXGIFactory6` 优先选择 `DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE` 独显；`libntc.dll` 延迟加载，缺 SDK 时给出清晰日志不崩编辑器。

---

## 环境要求

| 项 | 要求 |
| :--- | :--- |
| **Unreal Engine** | **UE 5.8**（Launcher 预编译版或源码构建），Windows x86_64（`Win64`） |
| **NVIDIA RTX NTC SDK** | **`v0.10.1-beta`**（`RTXNTC_windows_x64_v0.10.1b.zip` + `RTXNTC-Library@a8dca62` 头文件），需按 NVIDIA 许可自行下载 |
| **编辑器压缩硬件** | 支持 CUDA 的 NVIDIA GPU（`v0.10.1-beta` 的 `libntc.dll` 已内置 CUDA Runtime，无需单独带 `cudart64_12.dll`） |
| **运行时解码硬件** | Direct3D 12 GPU（已实测 Windows 11 x64 + NVIDIA；使用标准 DX12 Compute 路径，已关闭 Cooperative Vector 以兼容公开驱动） |
| **编译工具** | Visual Studio 2022/2026 C++ x64 工具链（含 `dumpbin.exe` 与 `lib.exe`） |

---

## 5 分钟快速上手

### 1. 安装插件
将 `Plugins/NTC`（或 GitHub Release 发布的源码包）复制到你项目的 `Plugins/NTC/` 目录下。

### 2. 一键组装 NVIDIA LibNTC SDK
受 **NVIDIA RTX SDKs License** 限制，本仓库不携带 SDK 头文件与二进制。请先从 [NVIDIA-RTX/RTXNTC](https://github.com/NVIDIA-RTX/RTXNTC) 下载 `v0.10.1-beta` 发行包与 `RTXNTC-Library`（commit `a8dca62`）头文件，再执行：

```powershell
.\Scripts\SetupLibNTC.ps1 `
    -SdkZipOrDir "D:\Downloads\RTXNTC_windows_x64_v0.10.1b.zip" `
    -HeadersDir  "D:\Src\RTXNTC-Library"
```

脚本会自动拷贝 `libntc.dll` 与头文件、从 DLL 导出表生成 `libntc.lib`，并刷新 `NTC.Build.cs` 时间戳使 UBT 自动切换为 `NTC_WITH_LIBNTC=1`。未配置 SDK 时插件仍可正常编译加载（`NTC_WITH_LIBNTC=0`），调用压缩/解码会干净返回错误。

### 3. 运行只读预检
在 Content Browser 对 `/Game/` 下的材质目录右键 → **NTC → Analyze Folder for NTC (Preflight)**：
- `RECOMMENDED` / `MARGINAL`：非 VT 占比与预计净省包体均达标，可以继续；
- `BLOCKED`：VT 占比过高或净省包体不足，建议该目录保持原生 UE 贴图 / VT。

### 4. 建立绑定、训练并挂载到关卡
1. 对目录右键 → **NTC → Create NTC Bindings for Folder**（相同贴图组合自动去重共用一份 `UNTCTextureSet`，生成资产位于 `<Folder>/NTC/` 并自动排队后台 CUDA 训练）。
2. 训练完成后保存资产。
3. 通过 Python 或编辑器蓝图将绑定应用到关卡与 StaticMesh：
   ```python
   import unreal
   world = unreal.EditorLevelLibrary.get_editor_world()
   unreal.NTCEditorLibrary.bind_level_actors(world, "/Game/YourFolder/NTC")
   unreal.NTCEditorLibrary.replace_static_mesh_materials_with_ntc("/Game/YourFolder", "/Game/YourFolder/NTC")
   ```
4. （可选）在 Loading 界面提前调用 `UNTCSubsystem::WarmupDevice` 预热 DX12 设备。

### 5. 开启 Cook 剥离并打包
打开 **Project Settings → Plugins → NTC**，勾选 **Strip Source Textures When Cooking**，执行 Win64 打包。在 Cook 日志中检索 `LogNTC` 即可核对已剥离贴图（`Phase=Cook NeverCook`）与被自动保护的共享贴图（`kept shared source texture`）。

---

## 许可

- 本仓库自带的 C++ 源码、脚本与文档：**[MIT License](LICENSE)**，Copyright (c) 2026 cn2005。
- **LibNTC 与 `.ntc` 格式**：受 **[NVIDIA RTX SDKs License](LICENSES/NVIDIA-RTX-SDKs.txt)** 约束，**不受 MIT 覆盖**；严禁将 `libntc.dll` 作为独立 SDK 再分发。
- **Unreal Engine 相关部分**：遵从 Epic Games Unreal Engine EULA，详见 [NOTICE.md](NOTICE.md)。
