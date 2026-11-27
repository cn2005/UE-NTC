# 第三方声明 / Third-party notices

本仓库**不是** NVIDIA 或 Epic Games 的官方产品，也未经其赞助或背书。

This repository is **not** an official NVIDIA or Epic Games product and is not
sponsored or endorsed by either company.

## 本仓库自带代码（NTC for Unreal Engine / UE-NTC）

本仓库自带的 C++ 源码与文档（含 `reference/` 下从 Godot 0.1.1 抢救出的引擎无关代码）采用
**MIT License**，见 [LICENSE](LICENSE)。

既有 MIT 代码与文档（`reference/godot-onload-0.1.1/`）：MIT。
此前 Godot 0.1.x 时期的 GDScript 编辑器插件已随迁移删除，仍可从 Git 历史 `59c6a0b` 取回，
其许可同样为 MIT。

## NVIDIA RTX Neural Texture Compression

运行期解码与编辑器压缩调用 [NVIDIA RTX NTC SDK](https://github.com/NVIDIA-RTX/RTXNTC) 中的
**LibNTC**（当前锁定 **`v0.10.1-beta`**，`RTXNTC-Library` 头文件 commit `a8dca62`）。
LibNTC 与 `.ntc` 文件格式受 **NVIDIA RTX SDKs License** 约束，**不受 MIT 覆盖**。

你必须自行获取 SDK、接受 NVIDIA 条款，并在把 `libntc.dll` 等 SDK 二进制作为应用组成部分再分发时，
保持这些条款至少同等严格。**不得**把 NVIDIA SDK 作为独立产品再分发。

LibNTC 随附的 NVIDIA RTX SDKs License 全文抄录在 [LICENSES/NVIDIA-RTX-SDKs.txt](LICENSES/NVIDIA-RTX-SDKs.txt)；
以下为便于查阅的摘录。**以你本地 SDK 安装中的副本为准。**

---

NVIDIA RTX SDKs LICENSE

This license is a legal agreement between you and NVIDIA Corporation ("NVIDIA") and governs the use of the NVIDIA RTX
software development kits, including the DLSS SDK, NGX SDK, RTXGI SDK, RTXDI SDK, RTX Video SDK and/or NRD SDK, if and
when made available to you under this license (in each case, the "SDK").
This license can be accepted only by an adult of legal age of majority in the country in which the SDK is used. If you are
under the legal age of majority, you must ask your parent or legal guardian to consent to this license. If you are entering this
license on behalf of a company or other legal entity, you represent that you have legal authority and "you" will mean the
entity you represent.
By using the SDK, you affirm that you have reached the legal age of majority, you accept the terms of this license, and you
take legal and financial responsibility for the actions of your permitted users.

The full license text is in the RTX NTC SDK at `libraries/RTXNTC-Library/LICENSE.txt`.
Read it before redistributing LibNTC binaries.

---

## Unreal Engine

插件面向 **Unreal Engine 5.8**（Epic Games 源码构建），引擎本身受
[Unreal Engine EULA](https://www.unrealengine.com/eula) 约束，**不受 MIT 覆盖**。

- 本仓库**不提交**引擎源码。
- On-Sample（v2）模式需要改动引擎源码，改动部分属于 EULA 意义上的 Engine Code，
  只能按 EULA 分发，不得以 MIT 重新授权。
- `Plugins/NTC` 中链接引擎的代码在打包分发时按 EULA 的 Engine Code / 插件条款处理。
- 引擎中已有的第三方组件按其原始许可处理，与本仓库的 MIT 无关。

## 资源与示例

迁移删除了 Godot 时期的 `demo/` 示例及其 ambientCG（CC0 1.0）贴图，不再随仓库分发。
`Plugins/NTC` 不包含任何第三方贴图或模型资源。
