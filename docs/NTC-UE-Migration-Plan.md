# NTC × Unreal Engine 5.8 迁移计划

> 来源：本仓库 Godot 4.7 GDExtension（Inference on Load / 架构 L0–L1）  
> 目标：UE **5.8**，从 [EpicGames/UnrealEngine](https://github.com/EpicGames/UnrealEngine) **源码构建**  
> SDK：NVIDIA RTX NTC（LibNTC，当前 Godot 侧对齐 **0.10.0**；UE 落地时再锁定具体 tag）  
> 配套规格：[NTC-UE-Spec.md](./NTC-UE-Spec.md)  
> 既有 Godot 决策已归档在 Git 历史（`59c6a0b` 的 `docs/NTC-Godot-Architecture.md`、`docs/NTC-Godot-Integration-Plan.md`）；行为契约整理见 [NTC-UE-Module-Reuse.md](./NTC-UE-Module-Reuse.md)

---

## 0. 一句话目标

在 UE5.8 上交付 **三种 NTC 模式**，接触面按模式切开：

| 模式 | 收益 | 实现接触面 | 排期 |
| --- | --- | --- | --- |
| **On-Load** | 包体 / 分发体积 | **仅插件**（不改引擎着色器 / BasePass） | **v1** |
| **On-Sample** | 包体 + **显存**（latent + MLP 常驻） | **改引擎源码**（材质/着色器/RHI feature） | **v2** |
| **Mixed** | 按材质/距离/预算在两种路径间切换 | 插件策略 + 引擎双路径就绪后 | **未来目标** |

共享前提：编辑器 CUDA 训练 → 分发 `.ntc`；`.ntc` 是独立资源，三种模式共用同一套压缩产物。

---

## 1. 三模式定义（计划层）

### 1.1 On-Load（v1，纯插件）

- 加载时 GPU 解压 `.ntc`，转码 BC7/BC4(/BC5)，得到普通 `UTexture2D`。  
- 材质走引擎标准采样；**不改** BasePass / 材质编译器。  
- **不省显存**；成本在加载时间（及 v1 可能的独立设备 + readback）。

### 1.2 On-Sample（v2，改源码）

- `.ntc` 的 latent / weights 常驻 GPU；像素着色器内做 MLP 推理（建议配合 STF）。  
- **必须**改 UE 源码：RHI 设备 feature、材质描述符/参数绑定、着色器变体或专用 Material 路径。  
- 与 On-Load **并列**，不是给 On-Load 材质类加第三档枚举了事。  
- **禁止**把 NTC MLP `#include` 进所有材质共用的全局模板。

### 1.3 Mixed（未来）

- 同一工程内按规则混用 On-Load 与 On-Sample（例如近景 On-Sample、远景/低配 On-Load，或按材质标记）。  
- 依赖：On-Load 与 On-Sample 两条路径均稳定、同一 `UNTCTextureSet` 可被两种消费者引用、有明确降级与预算策略。  
- **本期只定接口方向，不实现、不排人日。**

---

## 2. 为什么要源码构建（5.8）

| 能力 | Launcher 预编译 | GitHub 源码 |
| --- | --- | --- |
| On-Load（独立图形设备 + 插件上传纹理） | 可行 | 可行 |
| On-Load 同设备加速（开 NTC 所需 RHI feature） | 难 | **可改**（On-Load 增强，仍属插件主路径） |
| On-Sample（材质内 MLP / CoopVec / 自定义绑定） | 不够 | **必需** |
| Mixed 策略挂钩渲染/流送 | 有限 | 更完整 |

**决策**：

- 工程始终基于 **5.8 源码引擎**（为 v2 On-Sample 准备）。  
- **v1 On-Load 零引擎业务补丁**（最多文档化「将来要改的 RHI 点」）。  
- **v2** 以受控引擎 diff / 引擎模块形式合入 On-Sample。

---

## 3. 范围

### 3.1 In Scope — v1（On-Load 插件）

1. Windows x86_64 + NVIDIA GPU。  
2. On-Load：`.ntc` → 解压 → BCn → 材质参数。  
3. Editor CUDA 压缩；源签名未变则复用。  
4. `UNTCTextureSet` 与 On-Load 绑定分离。  
5. Cook 可选剥离源贴图。  
6. Demo：源 BCn vs On-Load。  
7. 模式枚举与资产字段预留 **OnSample / Mixed 为未实现**（见 Spec），避免以后拆资产。

### 3.2 In Scope — v2（On-Sample 源码）

1. 引擎侧：RHI feature、NTC 采样着色器路径、材质绑定 latent/weights。  
2. 专用 On-Sample 材质/表达式路径（与 On-Load 绑定类并列）。  
3. Demo：同资产 On-Load vs On-Sample 画质/显存对比。  
4. 不支持设备时降级策略（回退 On-Load 或源贴图——实现时钉死一种）。

### 3.3 Future — Mixed

1. 运行时/编辑器可选 `Mixed` 策略对象（距离、质量档、材质标签）。  
2. 不在 v1/v2 验收清单内。

### 3.4 Out of Scope（v1/v2 共同）

- Inference on Feedback（稀疏瓦片 / Sampler Feedback）：另立路线，不叫 Mixed。  
- 非 NVIDIA、macOS、Linux Runtime、移动、主机。  
- 运行时压缩。  
- 把 NTC 焊进默认所有材质变体。

---

## 4. 从 Godot 到 UE 的映射

| Godot | UE 5.8 |
| --- | --- |
| `ntc_godot` GDExtension | `Plugins/NTC`：`NTC` + `NTCEditor`（**On-Load 全部在此**） |
| `NTCTextureSet` | `UNTCTextureSet`（三种模式共用数据） |
| `NTCSMaterial3D` On-Load | On-Load 绑定 / MID 设纹理（**插件**） |
| （Godot 未做）On-Sample | 引擎模块 / 补丁 + 并列材质路径（**改源码**） |
| （无）Mixed | 未来策略层 |
| 私有 `VkDevice` | v1：插件内 DX12（优先）或 Vulkan 设备；可选后期同设备 |
| CMake + godot-cpp | UBT + ThirdParty LibNTC；v2 另含 Engine 模块或 patch |

**架构原则**：

1. `.ntc` 独立；模式是 **消费者** 的选择，不是 TextureSet 的灵魂分叉。  
2. On-Load = 标准采样 + BCn 纹理。  
3. On-Sample = 新源码路径 + 新材质消费者；**禁止**给 On-Load 类堆 On-Sample 实现。  
4. Mixed 只组合前两者，不引入第三条解码后端。  
5. 公开 On-Load API 不强制链接 On-Sample 引擎符号（插件在未打引擎补丁时仍可单独用 On-Load）。

---

## 5. 工作区与仓库布局（建议）

```
E:\work\
  UnrealEngine\                 # EpicGames/UnrealEngine @ 5.8（v2 在此打 On-Sample 补丁）
  RTXNTC\                       # NVIDIA-RTX/RTXNTC
  godotNTC\                     # 本仓库（UE 迁移中，待改名 ue-ntc）
  NTCUE\                        # UE 工程
    Plugins\
      NTC\                      # On-Load + 共享资产/压缩（纯插件）
        Source\NTC\
        Source\NTCEditor\
        ThirdParty\LibNTC\
    Docs\                       # 可同步本仓 docs
```

v2 引擎改动建议单独维护：

- `UnrealEngine` 上的 topic branch，或  
- `Engine/Plugins/NTCShader` / `Engine/Source/Runtime/NTC*` 模块 + 最小 RHI/Material 补丁清单。

---

## 6. 阶段划分

### Phase 0 — 引擎与 SDK 地基（约 3–5 人日）

1. 授权并 clone UE **5.8** 发布 tag/branch。  
2. `Setup.bat` → `GenerateProjectFiles.bat` → 编 `UnrealEditor`。  
3. 锁定 LibNTC；空 `NTC` 插件可加载。  

**完成**：源码编辑器 + 空插件 + DLL 加载策略文档化。

---

### Phase 1 — On-Load Runtime 闭环（纯插件，约 8–12 人日）

1. 解码后端（独立 DX12/VK 设备 + Decompress + BCn）。  
2. `UNTCTextureSet` + 解码缓存。  
3. On-Load 应用到 MID/约定参数。  
4. Demo：源 vs On-Load。  

**完成**：PIE 能显示已有 `.ntc`；失败可观测；同 set 只解一次。  
**不做**：Editor 训练 UI、Cook、On-Sample、Mixed。

---

### Phase 2 — Editor 压缩（纯插件，约 8–12 人日）

1. CUDA 压缩、签名复用、异步取消。  
2. 详情面板 / Asset Action。  
3. 产出的 `.ntc` 必须能被 Phase 1 与未来 On-Sample 共用。  

**完成**：编辑器生成 → Runtime On-Load 解码通过。

---

### Phase 3 — Cook / 包体（纯插件，约 5–8 人日）→ **v1 候选**

1. 可选剥离源贴图；pak/IoStore 读 `.ntc`。  
2. 多套 4K 包体对比表。  

**完成**：Shipping On-Load 可跑；体积数据入库。  
**v1 交付物 = On-Load 插件完整链路。**

---

### Phase 4 — On-Load 同设备增强（可选，约 8–15 人日）

仍属 On-Load 产品线：源码仅开 RHI feature，解码结果少/零 readback。  
失败回退 Phase 1 独立设备。  
**不**引入 On-Sample 着色器。

---

### Phase 5 — On-Sample 源码集成（v2，约 20–40 人日，粗估）

1. 审计并修改 UE5.8 RHI，满足 LibNTC / CoopVec / int8 dot 等需求。  
2. 引擎内 NTC 采样路径（Material Expression 或专用 Material + shader 变体）。  
3. 上传/绑定 latent Texture2DArray + weight buffer；STF 按 SDK 建议接入。  
4. 并列消费者（如 `UNTCSampleMaterial` 或引擎侧等价物），**不**塞进 On-Load 绑定类。  
5. Demo：显存与画质对比；不支持时降级。  

**完成**：源码引擎 + 插件数据层；Shipping On-Sample 可演示。  
**禁止**：全局污染所有材质的默认 shader 路径。

---

### Phase 6 — Mixed（未来，不排期）

1. 策略资产：按材质 / 质量档 / 距离选择 On-Load 或 On-Sample。  
2. 同一 `UNTCTextureSet` 双消费者切换与资源释放规则。  
3. 仅当 Phase 3 与 Phase 5 均验收后启动设计评审。

---

## 7. 里程碑与依赖

```
Phase 0 源码引擎 + 空插件
    │
    ▼
Phase 1 On-Load Runtime ──┐
    │                     │ 共用 .ntc / UNTCTextureSet
Phase 2 Editor 压缩 ──────┤
    │                     │
Phase 3 Cook / 包体  ═══► v1（On-Load 插件）
    │
    ├─► Phase 4 同设备（可选，仍 On-Load）
    │
    ▼
Phase 5 On-Sample 改源码 ═══► v2
    │
    ▼
Phase 6 Mixed（未来）
```

并行：Phase 0 ∥ 准备测试 `.ntc`；Phase 1 不依赖 Phase 2；Phase 5 可在 v1 后与 Phase 4 并行评估，但 **Mixed 不得早于两条路径稳定**。

---

## 8. 风险与对策

| 风险 | 影响 | 对策 |
| --- | --- | --- |
| 过早把三模式塞进同一材质类 | 架构腐化 | On-Load / On-Sample **并列消费者**；Mixed 只做策略 |
| On-Sample 工期低估 | v2 延期 | v1 只验收 On-Load；v2 单独里程碑 |
| 引擎补丁与插件版本漂移 | 编不过 / 运行崩 | 钉 UE 5.8 tag + 补丁清单 + 插件兼容表 |
| RHI feature 不齐 | On-Sample / 同设备失败 | Phase 4/5 专改；On-Load A1 独立设备兜底 |
| DX12 vs Vulkan 双栈 | 翻倍 | v1 On-Load 先 **DX12** |
| Mixed 需求不清 | 无效抽象 | 未来再写 Mixed Spec 附录，现在只留枚举与文档钩子 |
| 许可证 | 合规 | UE EULA + NVIDIA + 本仓 MIT；声明非官方产品 |

---

## 9. 验收清单

### 9.1 v1 — On-Load（插件）

- [x] 编辑器可生成 `.ntc`；签名未变不重训。  
- [x] Runtime / Shipping On-Load 解码并赋 PBR 参数（已通过 `UnrealEditor-Cmd` 自动验证 + Win64 Shipping 打包验证）。  
- [x] 可选剥离源贴图；包体对比数据（单套 2K 5 通道 PBR：16.03 MB → 2.71 MB，省 83.1%，见 [NTC-UE-OnLoad-Build.md](./NTC-UE-OnLoad-Build.md)）。  
- [x] **不改**引擎业务源码即可使用 On-Load。  
- [x] 资产/API 上 On-Sample、Mixed 标记为未实现并隐藏（`UMETA(Hidden)` + 拒绝 `EnsureDecoded`/`ApplyToMaterial`）。  
- [x] 文档写明：On-Load **不省显存**。

### 9.2 v2 — On-Sample（源码）

- [ ] 基于 5.8 源码补丁可复现构建。  
- [ ] On-Sample 材质路径可渲染；显存低于同等 BCn On-Load 有测量。  
- [ ] 与 On-Load 共用同一 `.ntc` / `UNTCTextureSet`。  
- [ ] 未打补丁的引擎上，插件 On-Load 仍可用。  
- [ ] 无「默认所有材质都编译 NTC 变体」。

### 9.3 Mixed（未来）

- [ ] （启动 Phase 6 时再列）策略切换正确、无泄漏、有降级。

---

## 10. 建议执行顺序

1. 更新本 Plan + Spec（三模式分工已定）。  
2. Phase 0 → 1 → 2 → 3，发布 **v1 On-Load 插件**。  
3. 开引擎 topic branch，做 Phase 5 **v2 On-Sample**。  
4. Phase 4 按需插入。  
5. Mixed 仅在 v1+v2 稳定后单独立项。

下一份必读：[NTC-UE-Spec.md](./NTC-UE-Spec.md)。
