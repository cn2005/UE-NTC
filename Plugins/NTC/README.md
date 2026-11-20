# Plugins/NTC — On-Load

本目录是 [Spec §6.1](../../docs/NTC-UE-Spec.md) 的 `Plugins/NTC`。v1 只做 On-Load：省的是包体，解出来是普通 BCn，材质仍是标准采样，不省显存。

[Spec v0.3](../../docs/NTC-UE-Spec.md) 已正式拍板 v1 全部决策（D1–D6）：

| 决策 | 已拍板方案 |
| --- | --- |
| D1 DX12 | 插件自己建 D3D12 设备（A1），不走 UE RHI |
| D3 BulkData | `.ntc` 字节存在 `UNTCTextureSet` 的 `FByteBulkData` 里 |
| D5 零引擎改动 | v1 纯插件闭环，不改引擎业务源码 |
| D6 拒绝非 OnLoad | `OnSample` / `Mixed` 在 UI 中隐藏（`UMETA(Hidden)`），调用 `EnsureDecoded` / `ApplyToMaterial` 打 `LogNTC` 错误并拒绝，不静默回退 |

## 两层对象

`UNTCTextureSet` 是一套通道：源图、bpp、训练步数、语义、签名，加上那份 `.ntc`。`EnsureDecoded` 第一次成功后把 BCn 留在临时 `UTexture2D` 上，同一份 set 不再解。失败不占这个缓存。

`UNTCMaterialBinding` 是消费者。`Mode = OnLoad` 时 `ApplyToMaterial` 把解出来的图写进 MID 参数。默认参数名是 `BaseColor`、`Normal`、`Roughness`、`Metallic`、`AO`、`Emissive`。槽上的 `ParameterName` 和绑定上的 remap 可以盖掉默认名。

不新建材质类，不改 BasePass、材质编译器或全局 shader。

## 编辑器

改槽位后等 0.8 秒再训，连续改只训一次。`Compress` 立刻训，`CancelCompress` 在当前 100 步结束后停。签名没变且已有 payload 就跳过。签名只含布局、bpp、步数、LibNTC 版本、每个槽的键、路径和源尺寸，不含像素哈希。

内容浏览器里对文件夹右键，「为文件夹建立 NTC 绑定」。子文件夹一起算。参数名对得上 `BaseColor`、`Normal`、`Roughness`、`Metallic`、`AO`、`Emissive` 的材质会得到一个绑定；贴图组合已经有贴图集的，直接沿用。新贴图集排成一队训练，不并行读进内存。生成的资产在该文件夹的 `NTC` 目录下，命令结束时还没保存。

训练在后台线程。进度写回贴图集是回到游戏线程做的。没有 CUDA 或没放 SDK 时，训练返回错误，编辑器不崩。

Cook 开关 `bStripSourceTexturesWhenCooking` 默认关，在 Project Settings → Plugins → NTC。打开后，只把「资产登记里有引用、并且标签 `NTC.SourcePackages` 列出」的源包标成 `NeverCook`。不按扩展名删图。

## 目录

```text
Plugins/NTC/
├─ NTC.uplugin
├─ Source/
│  ├─ NTC/                 # Runtime：贴图集、绑定、子系统、DX12 解码
│  └─ NTCEditor/           # 训练、工厂、Cook 钩子
└─ ThirdParty/LibNTC/      # SDK 放这里，二进制不入库
```

## SDK

当前锁定 `NVIDIA-RTX/RTXNTC` **`v0.10.1-beta`**（头文件取自 `RTXNTC-Library` commit `a8dca62`）。二进制与头文件按 NVIDIA 许可不入库；没放 SDK 时自动回退 `NTC_WITH_LIBNTC=0`，插件仍可编译加载，解码和训练返回「SDK 不在」。放齐下面三样后（刷新 `NTC.Build.cs` 时间戳触发 UBT 重建 makefile）才会以 `NTC_WITH_LIBNTC=1` 链接：

```text
Plugins/NTC/ThirdParty/LibNTC/
├─ include/libntc/
├─ lib/Win64/libntc.lib
└─ bin/Win64/libntc.dll
```

`libntc.dll` 延迟加载：Editor 下从模块目录加载，Shipping（Monolithic）下从 `FPlatformProcess::BaseDir()` 同目录加载。`v0.10.1-beta` 的 `libntc.dll` 已静态打入 CUDA Runtime，不再需要单独带 `cudart64_12.dll`。解码用独立 D3D12 设备，不需要 CUDA。

完整的 SDK 组装（含 `dumpbin` + `lib` 生成 `libntc.lib`）、Cook 剥离与 Shipping 实测见 [docs/NTC-UE-OnLoad-Build.md](../../docs/NTC-UE-OnLoad-Build.md)。

## 宿主

插件留在仓库根的 `Plugins/NTC`。宿主是 `Host/NTC.uproject`，`AdditionalPluginDirectories` 指回 `../Plugins`。`Host/Source/*.Target.cs` 里不要 `ExtraModuleNames.Add("NTC")`。

编译：

```text
Engine\Build\BatchFiles\Build.bat NTCEditor Win64 Development -Project=Host\NTC.uproject -WaitMutex
```
