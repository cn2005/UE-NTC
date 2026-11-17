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
