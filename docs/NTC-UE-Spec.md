# NTC × Unreal Engine 5.8 技术规格（Spec）

> 状态：v0.3（v1 On-Load 决策 D1–D6 均已拍板；v2 On-Sample 的 D7–D8 实施前再定）  
> 引擎：Unreal Engine **5.8**（Epic GitHub 源码构建）  
> 能力基线：本仓库 Godot **0.1.x On-Load** + UE 侧扩展为三模式  
> 计划：[NTC-UE-Migration-Plan.md](./NTC-UE-Migration-Plan.md)

与 Plan 冲突时，先改 Spec 再改代码。

---

## 1. 产品定义

### 1.1 问题

多通道 PBR 贴图进包体积大；显存上 BCn 仍贵。NVIDIA NTC 将一套相关贴图压成 `.ntc`（典型约 **5 bpp**）。引擎侧可选用：

- 加载时解压成 BCn（省包体），或  
- 采样时推理（省包体 + 省显存）。

### 1.2 产品陈述

在 UE5.8 提供 **三种模式**（实现接触面不同）：

| 模式 | 运行时行为 | 接触面 | 版本 |
| --- | --- | --- | --- |
| **On-Load** | `.ntc` → GPU 解压 → BCn → 标准材质采样 | **仅插件** | **v1 Must** |
| **On-Sample** | latent + MLP 在着色器内按像素推理（建议 + STF） | **改引擎源码** | **v2 Must** |
| **Mixed** | 按策略在 On-Load / On-Sample 间选择或切换 | 策略层（两条路径都就绪后） | **未来** |

共享：Editor CUDA 压缩、`.ntc` / `UNTCTextureSet`、Cook 可选剥源贴图。

### 1.3 收益矩阵

| 模式 | 包体 | 显存 | 加载成本 | 采样成本 |
| --- | --- | --- | --- | --- |
| On-Load | ↓ | ≈ BCn | ↑（解码） | 标准采样 |
| On-Sample | ↓ | ↓（latent+权重） | 较低（上传表示） | ↑（MLP） |
| Mixed | ↓ | 视策略 | 视策略 | 视策略 |

---

## 2. 模式规格

### 2.1 公共枚举

```text
ENTCInferenceMode
  None      = 0   // 不使用 NTC，走源贴图或普通 MI
  OnLoad    = 1   // v1
  OnSample  = 2   // v2；v1 UI 隐藏或 Disabled
  Mixed     = 3   // 未来；v1/v2 均不实现行为
```

规则：

- 枚举可出现在绑定/设置资产上，便于以后不改序列化。  
- **v1**：只执行 `None` / `OnLoad`；选 `OnSample`/`Mixed` → 打 `LogNTC` 错误并拒绝 `EnsureDecoded` / `ApplyToMaterial`（不静默回退，D6 已拍板）。  
- **v2**：实现 `OnSample`；`Mixed` 仍拒绝。  
- **未来**：实现 `Mixed`。

### 2.2 On-Load（v1，纯插件）

**必须**

- 插件模块 `NTC` + `NTCEditor` 内闭环。  
- **零**引擎 BasePass / 材质编译器 / 全局 shader 模板修改。  
- 解码产出普通 `UTexture2D`（BCn），写入约定材质参数。  
- Windows + NVIDIA；Shipping 可运行。

**允许（仍算 On-Load 产品线）**

- 插件自建 D3D12/Vulkan 设备（A1）。  
- 后期可选源码 **仅** 开 RHI feature 做同设备解码（A2）——不改变「标准采样」语义，**不是** On-Sample。

**禁止**

- 在 On-Load 绑定类里实现 MLP 采样。  
- 要求用户必须打 On-Sample 引擎补丁才能用 On-Load。

### 2.3 On-Sample（v2，改源码）

**必须**

- 修改 UE 5.8 源码（RHI feature、材质/着色器绑定、专用采样路径）。  
- 与 On-Load **并列消费者**（新材质类型 / Expression / Domain），共享 `UNTCTextureSet`。  
- 仅 **选用该路径的材质** 编译 NTC 相关变体。  
- 文档化补丁清单与复现构建步骤。  
- 插件在 **未打补丁** 的引擎上仍可仅用 On-Load。

**建议**

- Cooperative Vector / int8 dot 等按 LibNTC 与硬件能力开关。  
- STF（Stochastic Texture Filtering）按 NVIDIA 推荐接入。

**禁止**

- 把 NTC MLP include 进所有材质默认模板。  
- 用「给 On-Load 类加模式枚举 + 巨大 if」冒充架构分层。

### 2.4 Mixed（未来）

**意图**

- 同一项目中按材质标记、质量档、距离或内存预算，在 On-Load 与 On-Sample 间选择或切换。  
- 不新增第三种解码数学；只调度前两种消费者。

**本期**

- Spec 只保留枚举与本节；**无 API 行为、无验收、无人日**。  
- 启动前另写 `NTC-UE-Mixed-Appendix.md`。

**非 Mixed**

- Inference on Feedback（稀疏/Sampler Feedback）是独立模式，不叫 Mixed。

---

## 3. 目标与非目标

### 3.1 v1 Must（On-Load 插件）

| ID | 目标 |
| --- | --- |
| G1 | Runtime On-Load：`.ntc` → BCn → 材质参数 |
| G2 | Editor CUDA 压缩；bpp / steps 可配；可取消 |
| G3 | 源签名未变不重训 |
| G4 | `UNTCTextureSet` 与模式消费者分离 |
| G5 | Windows x86_64 + NVIDIA；Shipping |
| G6 | Cook 可选剥离源贴图 |
| G7 | UE 5.8 源码引擎上可复现；**On-Load 不依赖业务引擎补丁** |
| G8 | `ENTCInferenceMode` 落地；OnSample/Mixed 未实现行为明确 |

### 3.2 v2 Must（On-Sample 源码）

| ID | 目标 |
| --- | --- |
| O1 | 源码路径可 On-Sample 渲染 |
| O2 | 与 On-Load 共用 `.ntc` / TextureSet |
| O3 | 显存对比数据（相对 On-Load BCn） |
| O4 | 不支持时有文档化降级（回退 On-Load 或源图，钉一种） |
| O5 | 补丁最小化、可开关、可复查 |

### 3.3 未来（Mixed）

| ID | 目标 |
| --- | --- |
| M1 | 策略驱动模式选择（设计待定） |

### 3.4 Won’t（v1/v2）

| ID | 非目标 |
| --- | --- |
| N1 | v1 实现 On-Sample 或 Mixed |
| N2 | 宣称 On-Load 省显存 |
| N3 | Feedback / 非 NVIDIA / 移动主机等 |
| N4 | 运行时压缩 |
| N5 | 污染默认全局材质变体 |
| N6 | 与 Godot 二进制 ABI 兼容（只要求 `.ntc` 数据兼容） |

---

## 4. 环境与依赖

### 4.1 引擎

- `EpicGames/UnrealEngine`，**5.8** 发布 tag/branch。  
- v1：源码构建，但 On-Load **不改业务代码**。  
- v2：同树或 topic branch 合入 On-Sample 补丁。

### 4.2 NTC SDK

- `NVIDIA-RTX/RTXNTC` / LibNTC；版本钉死并写入 README。  
- 部署：`libntc.dll` + 所需 CUDA runtime（Editor 压缩；Runtime 按 SDK 要求）。

### 4.3 图形 API

| 用途 | v1 | v2 |
| --- | --- | --- |
| On-Load 解码 | **D3D12** 优先（插件设备 A1） | 同左；可选 A2 同设备 |
| On-Sample | — | 引擎 RHI（D3D12 优先）+ 所需 feature |
| 压缩 | CUDA | CUDA |

---

## 5. 架构分层

```
L0  UNTCTextureSet + 压缩/序列化
    与呈现模式无关

L1  On-Load 消费者（插件）
    解压 → BCn → 标准采样
    可选 L1b：同设备解码（源码仅 RHI feature）

L2  On-Sample 消费者（引擎源码 + 薄插件胶水）
    latent/weights → 着色器 MLP

L3  Mixed 策略（未来）
    只调度 L1 / L2
```

依赖：L1/L2 → L0；L3 → L1+L2。  
**L1 不得链接 L2 引擎符号作为硬依赖。**

```
        Editor CUDA 压缩
              ↓ .ntc
        UNTCTextureSet (L0)
         ┌────┴────┐
         ▼         ▼
     On-Load    On-Sample
      (L1)        (L2)
     插件         改源码
         \         /
          \       /
           Mixed (L3 未来)
```

---

## 6. 模块与目录

### 6.1 插件（v1 全部 + v2 胶水）

```
Plugins/NTC/
  NTC.uplugin
  Source/NTC/           # Runtime：TextureSet、On-Load 解码、Apply
  Source/NTCEditor/     # 压缩、UI、Cook 钩子
  ThirdParty/LibNTC/
  Content/
```

### 6.2 引擎（v2）

候选（实施时 ADR 选定一种）：

- `Engine/Source/Runtime/NTCRendering/`（或类似）+ 最小 Material/RHI diff，或  
- `Engine/Plugins/NTCShader/` 需引擎改动才能挂上的模块 + patch 列表。

要求：补丁文件/分支可审查；与 `Plugins/NTC` 版本号对照表。

---

## 7. 资产与数据模型

### 7.1 `UNTCTextureSet`（L0，三模式共用）

**职责**：`.ntc` 存储、语义映射、元数据、On-Load 解码缓存（BCn 纹理）、（v2）On-Sample 用 GPU 表示的准备 API。

**非职责**：不决定最终用 On-Load 还是 On-Sample（由消费者 / Mixed 策略决定）。

| 字段（示意） | 说明 |
| --- | --- |
| Ntc BulkData / 文件 | `.ntc` |
| SemanticMap | 语义 |
| BitsPerPixel | 记录 |
| SourceSignature | 跳过重训 |
| DecodedTextures | On-Load 缓存（可 Cook 不序列化） |

### 7.2 On-Load 消费者（L1）

- 已拍板见 [NTC-UE-OnLoad.md](./NTC-UE-OnLoad.md)：不新建材质类；消费者是 `UNTCMaterialBinding`，`EnsureDecoded` 后写 MID 参数。  
- 默认参数名可 remap（BaseColor / Normal / Roughness / Metallic / AO / Emissive）。

### 7.3 On-Sample 消费者（L2，v2）

- 并列类型（名称待定）：引擎材质路径绑定同一 `UNTCTextureSet`。  
- 不继承「靠 set_texture 冒充」的 On-Load 类来塞 MLP。

### 7.4 Mixed（未来）

- 策略资产引用 TextureSet + 规则；输出「当前应用 L1 还是 L2」。

### 7.5 通道 / mip / 签名

- 一套 `.ntc` = 多通道联合训练；默认含 mip 链。  
- On-Load 转码表（BC7/BC4/BC5）实现时钉死。  
- 源签名含：槽位资产指纹、bpp、steps、布局版本、LibNTC 版本。

---

## 8. Runtime 行为

### 8.1 On-Load 管线（A1）

```
读 .ntc → Context + 设备 → Decompress → BlockCompress
  → UTexture2D → 缓存 → Apply 到材质参数
```

初始化失败：不崩；后续 API 报错。  
线程：v1 至少同步 API + 文档；Should 异步回调。

### 8.2 On-Sample 管线（v2）

```
读 .ntc → 上传 latent / weights → 材质绑定
  → 像素着色器 ntc_sample（+ STF）→ 不产出常驻 BCn 全套（除非降级）
```

设备 feature 缺失：走 O4 降级。

### 8.3 Mixed（未来）

切换时需定义：BCn 缓存与 latent 表示的创建/释放、是否允许运行时来回切、是否仅启动时选定。

---

## 9. Editor / Cook

- 压缩入口与 Godot 对等：槽位、bpp、steps、签名、取消。  
- 压缩产物不绑定模式；模式是材质/策略上的选择。  
- Cook：`bStripSourceTexturesWhenCooking` 只剥离已有 TextureSet 的源贴图；不在打包时训练全部材质。详见 [NTC-UE-OnLoad.md](./NTC-UE-OnLoad.md)。保留 TextureSet + `.ntc`。  
- v2 Cook：确保 On-Sample 所需 shader 变体进入包体（仅对使用该路径的材质）。

---

## 10. API 表面

### 10.1 公共

| API | 说明 |
| --- | --- |
| `UNTCTextureSet` 装载 / 元数据 | L0 |
| `UNTCSubsystem::IsAvailable` | 库/设备 |
| `GetSupportedModes()` | 位标志：OnLoad / OnSample |

### 10.2 On-Load

| API | 说明 |
| --- | --- |
| `EnsureDecoded` / `GetTextureBySemantic` / `ApplyToMaterial` | L1 |

### 10.3 On-Sample（v2）

| API | 说明 |
| --- | --- |
| `PrepareForSample` / 引擎材质绑定接口 | L2；头文件可放引擎模块，插件只弱引用 |

### 10.4 Mixed

无 v1/v2 API。

### 10.5 日志

- `LogNTC`；消息含模式、资产、API（DX12/VK）、失败阶段。

---

## 11. 与引擎源码的接触面

| 阶段 | 允许 |
| --- | --- |
| v1 On-Load | **无**业务源码改动 |
| On-Load A2 同设备 | 仅 RHI 设备 feature/extensions |
| v2 On-Sample | RHI + 材质/着色器/描述符；最小专用路径 |
| Mixed | 待定；预期主要在插件策略 + 已有 L1/L2 |

---

## 12. 质量与验收

### 12.1 v1

- Plan §9.1 全勾。  
- 选 OnSample/Mixed 有明确拒绝行为。  
- 重复 PIE 无设备/纹理泄漏。

### 12.2 v2

- Plan §9.2 全勾。  
- 同 `.ntc` On-Load vs On-Sample 抽检。  
- 补丁 diff 可审查。

### 12.3 性能记录（不设死线）

- On-Load：2K/4K 解码耗时、包体。  
- On-Sample：显存、帧开销（固定场景）。

---

## 13. 许可证与声明

- 插件：MIT（NOTICE 同步）。  
- 引擎补丁：遵从 Epic EULA 分发范围。  
- LibNTC：NVIDIA 许可。  
- **非** NVIDIA / Epic 官方产品。

---

## 14. 开放决策

| # | 问题 | 候选 | 状态 / 结论 |
| --- | --- | --- | --- |
| D1 | On-Load 图形 API | DX12 / Vulkan | **已拍板：DX12 独立设备 A1**（2026-11-20；Vulkan 仅作 `reference/` 参考） |
| D2 | On-Load 绑定形态 | Binding / MIC / UserData | **已拍板：Binding + MID**（2026-11-17，见 [NTC-UE-OnLoad.md](./NTC-UE-OnLoad.md)） |
| D3 | `.ntc` 存储 | 文件 / BulkData | **已拍板：`FByteBulkData` 内嵌于 `UNTCTextureSet`**（2026-11-20） |
| D4 | On-Load 解码时机 | 加载时 / 首次 Apply | **已拍板：首次 `EnsureDecoded` / `Apply`**（2026-11-17，见 [NTC-UE-OnLoad.md](./NTC-UE-OnLoad.md)） |
| D5 | v1 引擎改动 | 无 / 预打 RHI | **已拍板：无**（2026-11-20；v1 纯插件闭环） |
| D6 | v1 选中 OnSample/Mixed | 回退 None / 拒绝 | **已拍板：打 `LogNTC` 错误并拒绝 `EnsureDecoded` / `Apply`**（2026-11-20） |
| D7 | v2 On-Sample 载体 | 引擎模块 / Engine Plugin + patch | 待定（v2 实施前 ADR） |
| D8 | v2 降级 | 自动 On-Load / 源图 | 待定（v2 实施前钉死） |
| D9 | Mixed 触发维度 | 距离 / 质量档 / 材质标 | **未来再定** |

---

## 15. 参考

- `README.md`、[NTC-UE-Module-Reuse.md](./NTC-UE-Module-Reuse.md)、[NTC-UE-Migration-Plan.md](./NTC-UE-Migration-Plan.md)  
  （旧 Godot 设计文档已删除，可从迁移前 HEAD `59c6a0b` 取回）  
- NVIDIA RTXNTC：On Load / On Sample / Context / Installation  
- Epic：UE on GitHub、5.8 文档、源码构建

---

## 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| v0.1 | 2026-11-01 | 首稿：On-Load 迁 UE5.8 |
| v0.2 | 2026-11-01 | 三模式：On-Load=插件，On-Sample=改源码，Mixed=未来 |
| v0.2.1 | 2026-11-17 | D2 / D4 与 Cook 范围改指向 [NTC-UE-OnLoad.md](./NTC-UE-OnLoad.md)。D1 / D3 / D6 仍是建议，本文不升 v0.3 |
| v0.3 | 2026-11-20 | D1（DX12 独立设备）、D3（`FByteBulkData`）、D5（v1 零引擎改动）、D6（拒绝 OnSample/Mixed）正式拍板写入正文 |
