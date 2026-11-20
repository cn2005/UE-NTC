# NTC for Unreal Engine（ue-ntc）

把 [NVIDIA RTX Neural Texture Compression](https://github.com/NVIDIA-RTX/RTXNTC)（LibNTC）接到 **Unreal Engine 5.8 源码构建**上。

> **仓库状态：v1 On-Load 已闭环（UE 5.8.4 源码编辑器 + Win64 Shipping）。** 本仓库由原 Godot 4.7 GDExtension（`godot-ntc` 0.1.x）迁来，
> Godot 依赖已全部移除。当前已完成 LibNTC `v0.10.1-beta` 接入、Editor CUDA 训练与批量文件夹绑定、DX12 独立设备 On-Load 解码、Cook 源贴图剥离以及 Win64 Shipping 打包验证；下一步为 v2 On-Sample（改引擎源码）。

## 三种模式（实现接触面不同）

| 模式 | 运行时行为 | 接触面 | 版本 |
| --- | --- | --- | --- |
| **On-Load** | `.ntc` → GPU 解压 → BCn → 标准材质采样 | **仅插件** | **v1（已完成）** |
| **On-Sample** | latent + MLP 在像素着色器内推理（建议 + STF） | **改引擎源码** | **v2（下一步）** |
| **Mixed** | 按策略在前两者间选择 / 切换 | 策略层 | 未来 |

**省的是包体，不是显存。** On-Load 解码完就是普通 BCn 贴图，显存开销与 BCn 相同。

### v1 On-Load 实测摘要（单套 2K 5 通道 PBR `MetalPlates013`，5.00 bpp）

| 指标 | Standard（BCn 含 Mip 链） | NTC On-Load（剥离源贴图） | 备注 |
| --- | --- | --- | --- |
| Cooked 原始资产 | 16.03 MB | 2.71 MB | 省 83.1%（5.92×） |
| Deflate Optimal 二次压缩 | 10.64 MB | 2.68 MB | 省 74.8%（3.97×） |
| 运行库固定开销 | 0 MB | 6.67 MB（`libntc.dll`） | 超过 1 套 2K 材质即净省包体 |
| 首次解码耗时（含冷启动） | — | `decode_ms = 2990.07 ms` / `upload_ms = 2.81 ms` | 含独立 DX12 设备 + PSO 首次创建；后续 Apply 命中缓存 |

详细编译、Cook、Shipping 与实测记录见 [docs/NTC-UE-OnLoad-Build.md](docs/NTC-UE-OnLoad-Build.md)。

本仓库**不是** NVIDIA 或 Epic 官方产品。

## 仓库结构

```text
/
├─ README.md              本文件
├─ LICENSE                MIT（本仓库自带代码与文档）
├─ NOTICE.md              第三方声明（NVIDIA SDK 许可、非官方声明）
├─ LICENSES/              第三方许可证原文
├─ docs/                  规格与计划
│  ├─ NTC-UE-Spec.md          技术规格（产品定义、L0–L3 分层、API 表面、开放决策）
│  ├─ NTC-UE-Migration-Plan.md 迁移计划（三模式、Phase 0–6、验收清单）
│  └─ NTC-UE-Module-Reuse.md  模块复用评估（旧代码保留/删除判定与行为契约迁移）
├─ Host/
│  └─ NTC.uproject        宿主工程（含最小主模块 NTCHost 与对比关卡，插件目录指向 ../Plugins）
├─ Plugins/
│  └─ NTC/                UE 插件（v1 On-Load Runtime + Editor；ThirdParty/LibNTC 二进制与头文件按许可不入库）
└─ reference/             从 Godot 实现抢救的引擎无关核心（移植参考，不参与 UE 构建）
```

## 模块复用结论（摘要）

旧 `src/` 共 7 个原生源文件，只有 3 个（1 720 行）值得留，其余全部删除：

| 旧模块 | 结论 | 原因 |
| --- | --- | --- |
| `ntc_compress` | **直接复用** | 零引擎引用，只依赖 LibNTC + std；CUDA 训练链路可原样搬进 UE 插件 |
| `ntc_decode` | **移植复用** | LibNTC 解压 / BCn 块压缩逻辑保留；仅 2 处引擎类型边界与图形提交层需按 DX12 重写 |
| `ntc_vk` | **保留（Vulkan 后端）** | 零引擎引用；On-Load 钉 DX12 时降为参考，仍是 Phase 4 同设备解码的起点 |
| `ntc_material` / `ntc_texture_set` / `ntc_runtime` / `register_types` | **删除** | 绑死 Godot `StandardMaterial3D` / `Resource` / `Object` 单例与 GDExtension 注册；行为契约已迁到文档 |
| `demo/`、`tools/`、`media/`、`icon.png`、`CMakeLists.txt`、Godot 文档 | **删除** | Godot 工程、资产、构建期与发布期专属 |

完整判定、风向与必须继承的行为契约（通道打包、mip 规则、复用签名、线程与 TDR、语义回退键、Cook 剥离）
见 [docs/NTC-UE-Module-Reuse.md](docs/NTC-UE-Module-Reuse.md)。

被删内容仍可从 Git 历史取回：`git ls-tree -r --name-only 59c6a0b`。

## 依赖

| 项 | 版本 / 要求 |
| --- | --- |
| 引擎 | Unreal Engine **5.8.4**，Epic GitHub 源码构建（Launcher 预编译版做不了 v2 On-Sample） |
| NTC SDK | `NVIDIA-RTX/RTXNTC` **`v0.10.1-beta`**（头文件取自 `RTXNTC-Library` commit `a8dca62`）；需接受 NVIDIA 许可 |
| 平台 | Windows x86_64 + NVIDIA GPU；Editor 压缩另需 CUDA（`libntc.dll` 已内置 CUDA Runtime，不再需要单独带 `cudart64_12.dll`） |
| 图形 API | On-Load 已拍板 D3D12 独立设备；On-Sample 走引擎 RHI |

## 从哪读起

| 想了解 | 读 |
| --- | --- |
| 产品定义、模式边界、API 表面、已拍板决策（v0.3） | [docs/NTC-UE-Spec.md](docs/NTC-UE-Spec.md) |
| 阶段划分、人日、验收清单、风险 | [docs/NTC-UE-Migration-Plan.md](docs/NTC-UE-Migration-Plan.md) |
| 旧代码怎么处置、哪些规则必须继承 | [docs/NTC-UE-Module-Reuse.md](docs/NTC-UE-Module-Reuse.md) |
| On-Load 已拍板的产品形态 | [docs/NTC-UE-OnLoad.md](docs/NTC-UE-OnLoad.md) |
| On-Load 编译、Cook、Shipping 与实测数据 | [docs/NTC-UE-OnLoad-Build.md](docs/NTC-UE-OnLoad-Build.md) |
| UE 5.8.4 源码构建 bring-up 实录 | [docs/UE58-Bringup.md](docs/UE58-Bringup.md) |
| 插件目录与模块边界 | [Plugins/NTC/README.md](Plugins/NTC/README.md) |

## 许可

- 本仓库自带的 C++ 与文档：[MIT](LICENSE)，Copyright (c) 2026 cn2005。
- **LibNTC 与 `.ntc` 格式：[NVIDIA RTX SDKs License](LICENSES/NVIDIA-RTX-SDKs.txt)**，不是 MIT。
  只能作为应用的一部分分发 `libntc.dll`，不能作为独立 SDK 再发布；需自行获取 SDK 并接受 NVIDIA 条款。
- 引擎侧改动遵从 Epic EULA 的分发范围（详见 [NOTICE.md](NOTICE.md)）。
