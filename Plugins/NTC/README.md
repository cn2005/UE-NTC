# Plugins/NTC — On-Load

本目录是 [Spec §6.1](../../docs/NTC-UE-Spec.md) 的 `Plugins/NTC`。v1 只做 On-Load：省的是包体，解出来是普通 BCn，材质仍是标准采样，不省显存。

Spec 仍是 v0.2。D1 / D3 / D6 还没升进正文。这次实现按 Spec §14 的建议落地，不把建议写成已拍板：

| 建议 | 这次怎么做 |
| --- | --- |
| D1 DX12 | 插件自己建 D3D12 设备，不走 UE RHI |
| D3 BulkData | `.ntc` 字节在 `UNTCTextureSet` 的 `FByteBulkData` 里 |
| D6 拒绝 | `OnSample` / `Mixed` 打 `LogNTC` 错误并拒绝 `Apply`，不回退成 On-Load |

## 两层对象

`UNTCTextureSet` 是一套通道：源图、bpp、训练步数、语义、签名，加上那份 `.ntc`。`EnsureDecoded` 第一次成功后把 BCn 留在临时 `UTexture2D` 上，同一份 set 不再解。失败不占这个缓存。

`UNTCMaterialBinding` 是消费者。`Mode = OnLoad` 时 `ApplyToMaterial` 把解出来的图写进 MID 参数。默认参数名是 `BaseColor`、`Normal`、`Roughness`、`Metallic`、`AO`、`Emissive`。槽上的 `ParameterName` 和绑定上的 remap 可以盖掉默认名。

不新建材质类，不改 BasePass、材质编译器或全局 shader。

## 编辑器

改槽位后等 0.8 秒再训，连续改只训一次。`Compress` 立刻训，`CancelCompress` 在当前 100 步结束后停。签名没变且已有 payload 就跳过。签名只含布局、bpp、步数、LibNTC 版本、每个槽的键、路径和源尺寸，不含像素哈希。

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

没放 SDK 时 `NTC_WITH_LIBNTC=0`，插件能加载，解码和训练返回「SDK 不在」。LibNTC 的版本还没钉：二进制不在树里，不能把 Godot 侧的 0.10.0 写成 UE 已经锁死的 tag。放齐下面三样后重编，才会链上库：

```text
Plugins/NTC/ThirdParty/LibNTC/
├─ include/libntc/
├─ lib/Win64/libntc.lib
└─ bin/Win64/libntc.dll
```

`libntc.dll` 延迟加载，并从模块目录 `Host/Binaries/Win64` 加载，不从引擎 exe 目录找。编辑器训练如果旁边有 `cudart64_12.dll`，会一起拷过去。解码用独立 D3D12 设备，不需要 CUDA。

这次编译时 SDK 不在磁盘上，DX12 / CUDA 那段没有被编译器看过。

## 宿主

插件留在仓库根的 `Plugins/NTC`。宿主是 `Host/NTC.uproject`，`AdditionalPluginDirectories` 指回 `../Plugins`。`Host/Source/*.Target.cs` 里不要 `ExtraModuleNames.Add("NTC")`。

编译：

```text
Engine\Build\BatchFiles\Build.bat NTCEditor Win64 Development -Project=Host\NTC.uproject -WaitMutex
```
