# On-Load 插件编译记录

> 日期：2026-11-17
> 命令：`Build.bat NTCEditor Win64 Development -Project=Host\NTC.uproject -WaitMutex -DisableAdaptiveUnity`
> 结果：`Result: Succeeded`。当时 `Plugins/NTC/ThirdParty/LibNTC` 里没有头文件和 `libntc.lib`，所以 `NTC_WITH_LIBNTC=0`。

## SDK 不在时编过什么

编过的是 UObject 表面、编辑器训练准备、Cook 钩子，以及 LibNTC 调用的空实现。`NtcDecode.cpp` / `NtcCompress.cpp` 里 `#if NTC_WITH_LIBNTC` 的 DX12 和 CUDA 正文**没有进编译器**。放下 SDK 再编一次之前，不能把那段当已经通过类型检查。

## Cooperative Vector 关掉的原因

DX12 解码路径里 `enableCooperativeVector = false`。当前公开驱动上的 DX12 CoopVec 要 Agility SDK 预览，设备创建会失败。这是发行路径的取舍，不是忘了开。失效条件：NVIDIA 把 CoopVec 放进正式 Agility 之后再打开，并单独记一次设备能建起来的实测。

## 这次编译里撞上的，不是设计问题

- `FNTCChannelSlot::Source` 不能 `BlueprintReadWrite`。它是 `WITH_EDITORONLY_DATA`，UHT 报 `Blueprint exposed struct members cannot be editor only`。
- `FPaths::CreateTempFilename` 要 `const TCHAR*`。`*UserTempDir()` 解出来的是第一个字符。
- `GetAssetRegistryTags(FAssetRegistryTagsContext)` 需要包含 `UObject/AssetRegistryTagsContext.h`，`Object.h` 里只有前向声明。

---

## 2026-11-19：`NTC_WITH_LIBNTC=1` 实测编译（v0.10.1-beta）

> SDK 版本：`NVIDIA-RTX/RTXNTC` `v0.10.1-beta`（`RTXNTC_windows_x64_v0.10.1b.zip`），头文件取自子模块 `NVIDIA-RTX/RTXNTC-Library` commit `a8dca62`
> 命令：`Build.bat NTCEditor Win64 Development -Project=E:\work\NTC\Host\NTC.uproject -WaitMutex -DisableAdaptiveUnity`
> 结果：`Result: Succeeded`（`UnrealEditor-NTC.dll` 218 KB、`UnrealEditor-NTCEditor.dll` 215 KB）

### SDK 组装方式（踩过的三个事实）

1. **官方预编译包不含头文件和 `.lib`**：`RTXNTC_windows_x64_v0.10.1b.zip` 里只有 `bin/windows-x64/libntc.dll`（6.99 MB）。头文件需从子模块 `NVIDIA-RTX/RTXNTC-Library` 对应 commit 的 `include/libntc/` 取出；导入库 `libntc.lib` 用 MSVC `dumpbin /exports libntc.dll` 提取 23 个 C 导出符号写 `.def`，再 `lib /def:libntc.def /machine:x64 /out:libntc.lib` 生成。
2. **`libntc.dll` 不再需要单独带 `cudart64_12.dll`**：`dumpbin /dependents libntc.dll` 仅依赖 `KERNEL32.dll`（CUDA Runtime 与 fatbin 已静态打入 DLL）。
3. **放下 SDK 后 UBT 会报 `Target is up to date`**：`NTC.Build.cs` 用 `File.Exists` 动态判定 `bHasSdk`，外部文件从无到有不会让 UBT makefile 失效。需要刷新 `NTC.Build.cs` 时间戳（或改一次 `NTC.Build.cs`）触发重新生成 makefile。

### 开启 `NTC_WITH_LIBNTC=1` 后撞上的两个编译错误

- **`libntc/ntc.h(24)` 报 `C4668`**：UE 把未定义宏警告升格为错误，而 `ntc.h` 里写了 `#elif NTC_STATIC`。在 `NTC.Build.cs` 里显式加 `NTC_STATIC=0`（明确走动态库分支）。
- **`NtcDecode.cpp` 报 `C2872`（`GError` 不明确）**：Unity Build 下匿名命名空间里的 `std::string GError` 与 UE 全局 `CORE_API extern FOutputDeviceError* GError` 冲突，重命名为 `GRuntimeError`。

### 延迟加载验证

`dumpbin /dependents Host\Binaries\Win64\UnrealEditor-NTC.dll` 确认 `libntc.dll` 与 `d3d12.dll` 位于 `delay load dependencies`，且 UBT 已自动把 `libntc.dll` 拷到 `Host\Binaries\Win64\`。

---

## 2026-11-19：Phase 3 — Cook 剥离与 Win64 Shipping 构建实测

### 1. Cook 剥离源贴图（`bStripSourceTexturesWhenCooking=True`）

- **踩坑**：最初 `MB_TestPBR.ParentMaterial` 指向直接连着 5 张源贴图的独立 `UMaterial`，开启 `NeverCook` 后 UE 5.8 Cooker 报 10 条 `LogCook: Error: Content is missing from cook`。
- **解法（方案 1：Master + MI）**：主材质 `M_PBR_Master` 参数默认只连引擎内置占位图；Standard 对照组用 `MI_TestPBR` 覆盖源贴图；NTC 绑定 `ParentMaterial` 指向 `M_PBR_Master`（同步在 `NTCBindFolder.cpp` 里对 `UMaterialInstanceConstant` 自动取 `GetMaterial()`）。
- **结果**：`L_Compare_NTC` Cook 返回 `Success - 0 error(s)`，5 张 `T_MetalPlates013_*` 全部剥离。

### 2. Cooked 体积对比（单套 2K 5 通道 PBR `MetalPlates013`，`bUseZenStore=False` 散文件）

| 口径 | Standard（传统 BCn 含 Mip 链） | NTC On-Load（5.0 bpp + 剥离） | 压缩比 / 节省 |
| --- | --- | --- | --- |
| Cooked 原始资产 | 16.03 MB（16,807,503 B） | 2.71 MB（2,840,168 B） | 5.92×（省 83.1%） |
| Deflate Optimal 二次压缩 | 10.64 MB（11,154,418 B） | 2.68 MB（2,809,810 B） | 3.97×（省 74.8%） |
| 运行库固定开销 | 0 MB | 6.67 MB（`libntc.dll`） | 超过 1 套 2K 材质即净省包体 |

### 3. Win64 Shipping（Monolithic）编译踩过的两个坑

1. **`NTCModule.cpp` 报 `C2039: GetModuleFilename 不是 FModuleManager 的成员`**：Editor 是 Modular DLL 构建，Shipping 是 Monolithic 单体可执行文件，`GetModuleFilename` 被裁掉。按 `#if IS_MONOLITHIC` 分流，Shipping 下用 `FPlatformProcess::BaseDir()` 加载同目录的 `libntc.dll`。
2. **链接 `NTC-Win64-Shipping.exe` 报 6 个 `LNK2001`（`GInternalProjectName` / `FMemory_Free` 等）**：宿主工程原本没有主游戏模块，Monolithic 构建必须有且仅有一个 `IMPLEMENT_PRIMARY_GAME_MODULE`。在 `Host/Source/NTCHost/` 新增极简主模块并挂进 `Host/Source/NTC.Target.cs` 后链接通过。
3. **验证结果**：`NTC-Win64-Shipping.exe`（159.66 MB）`dumpbin /dependents` 确认 `libntc.dll` 位于 `delay load dependencies` 且无 CUDA 依赖；`RunUAT BuildCookRun -stage` 产出的独立目录 `Host/Saved/StagedBuilds/Windows` 中不含 5 张源贴图，且 `.exe` 启动稳定不崩溃。

---

## 2026-11-20：v1 On-Load 自动化验收实测（`UnrealEditor-Cmd` + Python）

通过 `UnrealEditor-Cmd.exe Host\NTC.uproject -run=pythonscript` 在真实 DX12 环境下对 `MB_TestPBR` / `TS_TestPBR`（2048×2048、5 通道 PBR、5.00 bpp）跑了一轮自动验证：

| 验证项 | 实测结果 |
| --- | --- |
| `ENTCInferenceMode` UI 隐藏（D6） | `OnSample` / `Mixed` 标记 `UMETA(Hidden)`，蓝图与 Python 反射均不可见 |
| `Mode = None` 跳过 | `EnsureDecoded()` 返回 `false`；`ApplyToMaterial()` 打印 `Phase=Apply skipped` 并返回 `true`，不触发解码 |
| 首次解码耗时（含冷启动） | `decode_ms = 2990.07 ms`（含独立 DX12 设备 + LibNTC Context + PSO 首次创建、5 张 2K 解压 + BCn 块压缩 + readback）；`upload_ms = 2.81 ms`（创建 5 张 `UTexture2D` + `UpdateResource`）；合计 `2992.88 ms` |
| 重复 Apply 缓存复用（3 轮） | 仅第 1 轮触发 `Phase=Decode`；第 2、3 轮直接命中缓存，复用的 MID（`MID_M_PBR_Master_0`）与 `UTexture2D`（`/Engine/Transient.Texture2D_0`）对象指针完全一致，无重复创建与纹理泄漏 |

---

## 2026-11-20：通用材质兼容扩展与 8 项鲁棒性实测

### 新增能力
1. **通用通道语义**（[NTCSemantic.h](file:///e:/work/NTC/Plugins/NTC/Source/NTC/Public/NTCSemantic.h)）：在保留原有 6 种 PBR 语义二进制兼容的前提下，追加 `LinearRGB`（ORM / ARM / MRAO，3 通道 BC7 Linear）、`LinearRGBA`（4 通道 BC7 Linear）、`ColorSRGB`（3/4 通道自动 Alpha BC7 sRGB）、`Grayscale`（Height / Opacity / Mask，1 通道 BC4 Linear），并新增 `NTCInferSemanticFromTexture()` 对任意自定义命名参数按贴图压缩设置与 `SRGB` 自动推断语义。
2. **多层材质与同语义多槽位**（[NTCTextureSet.h](file:///e:/work/NTC/Plugins/NTC/Source/NTC/Public/NTCTextureSet.h)、[NTCMaterialBinding.h](file:///e:/work/NTC/Plugins/NTC/Source/NTC/Public/NTCMaterialBinding.h)）：`FNTCChannelSlot` 与 `FNTCParameterRemap` 新增 `ParameterAssociation`、`ParameterLayerIndex` 与 `SlotIndex`，运行时统一走 `SetTextureParameterValueByInfo()`；重复语义槽位在 `.ntc` 中自动用 `<canonical>#<SlotIndex>` 消歧，单次出现语义保持原规范键，向后兼容既有资产。
3. **护栏与批处理入口**：显式拒绝 `VirtualTextureStreaming` 贴图与超 16 通道预算并给出明确错误；新增 `UNTCEditorLibrary`（`CompressTextureSetSync` / `BindFolder`）供 Python 与自动化测试调用。

### 8 项自动化鲁棒性测试结果（`UnrealEditor-Cmd` + 真实 CUDA / DX12）

| # | 测试项 | 实测结果 |
| --- | --- | --- |
| 1 | 旧资产向后兼容（`TS_TestPBR` / `MB_TestPBR`） | PASS；5 张 2K 解码 `decode_ms = 266.43 ms`（驱动 Shader Cache 已暖），`upload_ms = 1.69 ms` |
| 2 | ORM `LinearRGB` + `Grayscale` 真实 CUDA 压缩 + DX12 解码 | PASS；3 张 2K 压缩 `458 ms`，**热启动解码 `decode_ms = 25.31 ms` / `upload_ms = 1.02 ms`**；校验 `ORM` 与 `Height` 均为 `sRGB=False` |
| 3 | 同语义多槽（2× Albedo + 2× Normal，含 `LayerParameter`） | PASS；4 张 2K **热启动解码 `decode_ms = 37.68 ms` / `upload_ms = 1.58 ms`**；4 张 `UTexture2D` 对象互不相同 |
| 4 | `SlotIndex` + `FMaterialParameterInfo` 绑定写入 | PASS；`ApplyToMaterial` 写入 4 个参数成功 |
| 5 | 源签名未变跳过重训 | PASS；`150.3 ms` 命中签名跳过，不触发 CUDA |
| 6 | 超 16 通道预算护栏（5× `LinearRGBA` = 20 通道） | PASS；干净拒绝并报 `Channel count must be 1..16, got 20.` |
| 7 | Virtual Texture 护栏 | PASS；干净拒绝并报 `uses Virtual Texture Streaming` |
| 8 | 空贴图集 / 空 Payload 护栏 | PASS；`EnsureDecoded` 与 `Compress` 均干净返回 `false`，无崩溃 |
