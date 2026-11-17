# ThirdParty/LibNTC — NVIDIA RTX NTC SDK 放置处

当前为空占位。SDK 二进制**不提交进仓库**（受 NVIDIA RTX SDKs License 约束，且体积大）；
`.gitignore` 已排除本目录下的 `*.dll` / `*.lib` / `*.pdb` / `*.exp`。

## 需要放进来什么

```text
Plugins/NTC/ThirdParty/LibNTC/
├─ include/libntc/          # SDK 的 libraries/RTXNTC-Library/include
├─ lib/Win64/libntc.lib     # 编译期链接（建议 /DELAYLOAD:libntc.dll）
└─ bin/Win64/libntc.dll     # 运行期，随 Binaries 拷贝
```

来源：`NVIDIA-RTX/RTXNTC`，版本按 [Spec §4.2](../../../../docs/NTC-UE-Spec.md) 钉死（Godot 侧对齐 **0.10.0**，
UE 落地时重锁并记录 tag）。获取时需接受 NVIDIA 许可，完整条款见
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
