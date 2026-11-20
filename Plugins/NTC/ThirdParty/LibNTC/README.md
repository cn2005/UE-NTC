# ThirdParty/LibNTC — NVIDIA RTX NTC SDK 放置处

SDK 二进制与头文件**不提交进仓库**（受 NVIDIA RTX SDKs License 约束）；
`.gitignore` 已排除本目录下的 `include/` 以及 `*.dll` / `*.lib` / `*.pdb` / `*.exp`。

## 需要放进来什么

```text
Plugins/NTC/ThirdParty/LibNTC/
├─ include/libntc/          # SDK 子模块 NVIDIA-RTX/RTXNTC-Library @ a8dca62 的 include/libntc/
├─ lib/Win64/libntc.lib     # 用 dumpbin /exports + lib /def 从 libntc.dll 生成的导入库
└─ bin/Win64/libntc.dll     # 取自 RTXNTC_windows_x64_v0.10.1b.zip 的 bin/windows-x64/libntc.dll
```

来源：`NVIDIA-RTX/RTXNTC`，当前锁定 **`v0.10.1-beta`**（组装步骤详见 [docs/NTC-UE-OnLoad-Build.md](../../../../docs/NTC-UE-OnLoad-Build.md)）。获取时需接受 NVIDIA 许可，完整条款见
[LICENSES/NVIDIA-RTX-SDKs.txt](../../../../LICENSES/NVIDIA-RTX-SDKs.txt)。

## 接线约定（Phase 0/2 落地时）

- `NTC.Build.cs` / `NTCEditor.Build.cs` 里用 `PublicIncludePaths`（仅头）+ `PublicAdditionalLibraries`（`.lib`），
  RuntimeDependencies 里拷 `.dll` 到 `Binaries`。
- 延迟加载：`/DELAYLOAD:libntc.dll`，让插件在缺 DLL 时能给出干净错误而不是加载失败
  （策略见 [模块复用评估 §5.7](../../../../docs/NTC-UE-Module-Reuse.md)）。
- CUDA 只在 Editor 压缩路径需要；Runtime On-Load 解码不需要 CUDA。

## 不要做

- 不要把 SDK 整体提交进 Git（包括 `bin/` 里的其它 DLL）。
- 不要把 `libntc.dll` 作为独立 SDK 再分发（许可证禁止）。
