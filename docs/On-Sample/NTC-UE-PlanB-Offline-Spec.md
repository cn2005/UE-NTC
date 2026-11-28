# 方案 B 技术规格：离线渲染标准基线（UE 5.8 Path Tracer Shader On-Sample）

> 状态：v0.1 规格草案（待开放决策 PB1–PB5 拍板后启动 M0 原型）  
> 日期：2026-11-27  
> 所属基线：**方案 B — 离线渲染标准基线（Offline Rendering Baseline）**  
> 关联文档：[双基线架构与权衡](./NTC-UE-VT-Routes-And-Tradeoffs.md) · [总规格](../NTC-UE-Spec.md) · [方案 A 规格（实时渲染）](./NTC-UE-PlanA-Realtime-Spec.md)  
> 目标环境：UE 5.8.4 源码构建、Windows x86_64（Win64）、D3D12 RHI（DXR Path Tracer + Movie Render Queue）、LibNTC `v0.10.1-beta`；目标硬件画像为工作站与渲染农场 NVIDIA RTX 显卡（如 RTX 4090/5090、L40S、RTX 6000 Ada）

---

## 0. 先给上下文：本规格涉及的新概念

| 术语 | 英文原名 | 一句话定义 |
| :--- | :--- | :--- |
| **着色器按采样推理** | Shader On-Sample | 显存只存紧凑的 Latent 网格（~5 bpp）与 MLP 权重（~9.5 KB），每次着色器采样或光线命中时现场计算 MLP 输出 PBR 通道。 |
| **最近命中着色器** | Closest Hit Shader (CHS) | DXR 硬件光追中，光线打到三角形表面时执行的着色器（UE Path Tracer 位于 `PathTracingMaterialHitShader.usf`），负责计算材质表面属性。 |
| **次级光线反馈盲区** | Secondary Ray VT Feedback Blind Spot | UE 5.8 Path Tracer 仅在主相机光线（`IsCameraRay()`）提交 VT Feedback，反射/折射/GI 次级光线无法触发 VT 缺页加载。 |
| **材质统一缓冲** | Material Uniform Buffer | UE 材质编译期自动生成的常量与资源绑定表（`MaterialUniformExpressions.cpp`），BasePass 与 Path Tracer 共用同一套绑定机制。 |
| **随机纹理滤波** | Stochastic Texture Filtering (STF) | 在采样 UV/Mip 上叠加单样本随机抖动（Jitter），使非线性 MLP 采样在 Path Tracer 多 SPP 积分下无偏收敛到三线性/各向异性过滤结果。 |
| **光线微分** | Ray Differentials | 随光线传播估算命中点处纹理 UV 的偏导数（`ddx`/`ddy`），用于光追下选择正确 Mip 层级，防止远景贴图闪烁与噪点。 |

---

## 1. 产品定位、目标与非目标

### 1.1 核心定位

方案 B 面向 **UE 5.8 影视 CG / 建筑可视化 / 虚拟制片离线渲染（Path Tracer + MRQ）**，精准打击该领域的两大硬痛点：

1. **显存硬死线（防 D3D12 OOM 崩溃）**：在 4K/8K 高密资产 + 大规模 BVH + 4K/8K EXR 帧缓冲的显存高压下，将占显存 70%–80% 的环境/建筑/道具 PBR 贴图以 **~5 bpp Latent 常驻显存**，相对传统 BCn（~20–28 bpp）释放 **70%–80% 贴图显存**，为英雄资产无损 EXR 与高精几何腾出空间；
2. **彻底绕开光追 VT 反馈盲区**：无需依赖屏幕空间 VT Feedback，反射、折射、漫反射 GI 等任意方向次级光线均可直接采样完整分辨率 PBR 通道；
3. **一套链路双通**：利用 UE 5.8 BasePass 与 Path Tracer 共享 `/Engine/Generated/Material.ush` 的架构红利，一套材质表达式实现即可同时支持 **Path Tracer 离线出片 + 实时视口预览**。

### 1.2 Must（必须达成）

| ID | 要求 |
| :--- | :--- |
| B-M1 | 显存只常驻 `UNTCTextureSet` 的 Latent `Texture2DArray`（`B4G4R4A4`）与 `Weights ByteAddressBuffer`，**绝不生成或常驻整套解码后 BCn 贴图**（降级模式除外）。 |
| B-M2 | 通过专用材质节点 `UMaterialExpressionNTCSample`（及参数化版本 `UMaterialExpressionNTCSampleParameter`）接入 UE 材质编译链路，**一套材质同时在 BasePass 与 Path Tracer（`lib_6_6` CHS）正确渲染**。 |
| B-M3 | **零全局着色器污染**：仅显式包含 NTC 节点的材质才注入 `Material` Uniform Buffer 成员并编译 NTC 推理代码；工程内其余原生材质 0 额外指令、0 额外变体。 |
| B-M4 | 首版（M0–M1）基于 UE 5.8.4 原生内置 DXC（`1.8(dev)` / `ps_6_6` / `lib_6_6`）走 **DP4a（`dot4add_i8packed`）路径**跑通闭环，**不把升级引擎 DXC / Agility SDK 作为前置阻塞项**。 |
| B-M5 | 支持 **STF（Stochastic Texture Filtering）** 与正确的 Mip 选择（BasePass 用硬件偏导，Path Tracer 接光线微分/纹理足迹 + 蓝噪/Path Tracer RNG），确保多 SPP 收敛无明显块状或摩尔纹伪影。 |
| B-M6 | 复用 L0 资产 `UNTCTextureSet`（与 v1 On-Load / 方案 A 共用同一份 `.ntc`）；支持分层资产工作流（编辑期可一键切换源图预览 vs NTC 推理，出片前按资产类别分层启用，不强迫置换图/近景主角皮肤进 NTC）。 |
| B-M7 | 产出可复现的 Path Tracer 对照评测：同场景、同 SPP、同相机下，实测原生贴图 vs 方案 B 的 **VRAM 占用、总渲染秒数增幅、以及 16-bit EXR 像素误差（PSNR / SSIM / 局部放大对比）**。 |

### 1.3 Non-Goals（首版非目标）

- 不承诺在主流 8 GB 消费卡（RTX 3060/4060）上全屏 60 FPS 实时光栅化跑满（实时游戏基线归属[方案 A](./NTC-UE-PlanA-Realtime-Spec.md)）。
- 首版不强行升级 UE 5.8 DXC 与 D3D12 Agility SDK 以启用 `InferenceCoopVec.hlsli`（留作 M2 按实测耗时占比决定的可选升级 ADR）。
- 不自动替换任意现有材质里的 `UTexture2D` `TextureSample` 节点（需显式使用 NTC 材质节点或由编辑器辅助转换工具生成）。
- 不处理 16-bit/32-bit HDR 置换高度图与 EXR HDRI（明确列入分层策略排除名单）。

---

## 2. 总体架构与数据流

```text
[离线/编辑期 - 复用 L0]
  环境/建筑/道具 PBR 贴图组 → Editor CUDA 训练 → UNTCTextureSet (.ntc FByteBulkData + 语义表)
  （英雄资产无损 EXR / 置换图保持原生 UE 路径）
                                        │
                                        ▼
[运行时 - 首次 PrepareForSample（轻量上传，零 BCn 解码）]
  FNTCOnSampleResource（挂载于 UNTCTextureSet 的 FRenderResource）
        ├─► 解析 .ntc 头 (CreateTextureSetMetadataFromStream)
        ├─► 按 GetLatentTextureFootprint 解压并上传 Latent Texture2DArray (PF_B4G4R4A4, 全部 neuralMips)
        ├─► 调用 GetInferenceWeights(GenericInt8) 上传 Weights ByteAddressBuffer (约 9.5 KB)
        └─► 调用 MakeInferenceData() 生成 NtcTextureSetConstants（打包为 21×FUintVector4）
                                        │
                                        ▼
[材质编译与绑定 - 仿 USparseVolumeTexture 范本]
  UMaterialExpressionNTCSampleParameter
        ├─► Material Uniform Buffer 注入（仅含该节点的材质）：
        │       · NTCPackedConstants[21 * N]   (UBMT_UINT32, uint4 数组)
        │       · NTCLatentTexture_i           (UBMT_TEXTURE, Texture2DArray)
        │       · NTCLatentTexture_iSampler    (UBMT_SAMPLER, Bilinear Wrap)
        │       · NTCWeightsBuffer_i           (UBMT_SRV, ByteAddressBuffer)
        └─► HLSLMaterialTranslator 生成单次 NtcEvaluateTextureSet(...) 调用
                └─► 输出多引脚（BaseColor / Normal / Roughness / Metallic / AO / Emissive）
                                        │
                         ┌──────────────┴──────────────┐
                         ▼                             ▼
             [BasePass 实时视口预览]         [Path Tracer DXR ClosestHit]
             ps_6_6 (硬件 ddx/ddy + STF)     lib_6_6 (Ray Differential + PathTracer RNG STF)
             TSR/DLSS 实时降噪预览            64–1024+ SPP 蒙特卡洛收敛 → 16-bit EXR 出片
```

---

## 3. 核心设计细化（基于 UE 5.8.4 与 LibNTC `v0.10.1-beta` 源码）

### 3.1 GPU 资源承载：`FNTCOnSampleResource`

为 `UNTCTextureSet` 增加并列的 L2 渲染资源（不影响 v1 On-Load 字段）：

1. **Latent `Texture2DArray`**：
   - 尺寸与层数来自 `ITextureSetMetadata::GetLatentTextureDesc()`（`width`, `height`, `arraySize`, `mipLevels`）；
   - 格式首选通过最小引擎补丁注册的 `PF_B4G4R4A4`（`DXGI_FORMAT_B4G4R4A4_UNORM`），保留 1× 显存与硬件双线性过滤；
   - 采样器固定为 `SF_Bilinear` + `AM_Wrap`（`ntc.h:521` 强制要求）。
2. **Weights `ByteAddressBuffer`**：
   - 调用 `ITextureSetMetadata::GetInferenceWeights(ntc::InferenceWeightType::GenericInt8, &Data, &Size, &ConvertedSize)` 获取 INT8 权重块（典型 ~9.5 KB），创建 `BUF_ByteAddressBuffer | BUF_ShaderResource` 的 RHI Buffer 与 SRV；
   - **重要校验**：若将来引入材质输出通道重排，须在调用 `GetInferenceWeights` 之前执行 `ShuffleInferenceOutputs`（`ntc.h:634` 注明 shuffle 会令旧 weights 失效）。
3. **常量打包（`NtcTextureSetConstants`）**：
   - 调用 `IContext::MakeInferenceData(Metadata, GenericInt8, 0, &InferenceData)`；
   - 审计 `InferenceConstants.h:50-78` 确认其总大小精确为 `16 + 3 + 2 = 21` 个 `int4`（336 字节），直接按 `FUintVector4[21]` 拷贝进 `Material` Uniform Buffer，与 `SparseVolumeTexture` 的 `SVTPackedUniform`（`MaterialUniformExpressions.cpp:631`）完全同构。

### 3.2 Material Uniform Buffer 与材质表达式设计

完全参照 UE 5.8.4 内建的 `USparseVolumeTexture`（`MaterialUniformExpressions.cpp:627-945`、`MaterialExpressionSparseVolumeTextureSample.h`）：

1. **新增参数类型**：在 `EMaterialTextureParameterType`（`MaterialShared.h:529-540`）新增 `NTCTextureSet`（或独立数组 `UniformNTCTextureSetParameters`），确保材质实例（MIC/MID）可直接覆盖 `UNTCTextureSet` 参数而无需重编主材质。
2. **Uniform Buffer 展开**（仅当 `NumNTCTextureSets > 0` 时写入布局，零污染非 NTC 材质）：
   - 标量/常量段：`NTCPackedUniform`（`21 * NumNTCTextureSets` 个 `FUintVector4`）；
   - 资源段（每个 slot `i`）：`NTCLatentTexture_i`（`Texture2DArray`）、`NTCLatentTexture_iSampler`（`SamplerState`）、`NTCWeightsBuffer_i`（`ByteAddressBuffer`，`UBMT_SRV`）。
3. **材质表达式节点 `UMaterialExpressionNTCSample` / `UMaterialExpressionNTCSampleParameter`**：
   - **输入引脚**：`UVs`（默认 TexCoord0）、`MipValue`（可选覆写）、`EnableSTF`（静态开关，默认开）；
   - **输出引脚**：`BaseColor (RGB)`、`Normal (RGB)`、`Roughness (R)`、`Metallic (R)`、`AO (R)`、`Emissive (RGB)`、`Alpha (R)`（全部来自**同一次** MLP 评估，由 `HLSLMaterialTranslator` 缓存单次调用的 `float Outputs[16]` 局部变量，防止连接 5 个输出引脚时把 MLP 跑 5 遍！）。
   - **通道映射策略**：通过 `UNTCTextureSet` 语义表在 `PrepareForSample` 阶段调用 `ITextureSetMetadata::ShuffleInferenceOutputs()`，把不同资产的通道统一重排到固定输出布局（如 `0..2=BaseColor, 3=Alpha, 4..6=Normal, 7=Roughness, 8=Metallic, 9=AO, 10..12=Emissive`），这样主材质 Shader 无需动态分支即可直接按固定下标拆包，且同一主材质可通配任意通道排列的 `UNTCTextureSet`！

### 3.3 HLSL 2018 兼容性与着色器实现

已实测 UE 5.8.4 内置 DXC 编 `Inference.hlsli`（DP4a）的结论：
- `-T ps_6_6 -HV 2021` 与 `-T lib_6_6 -HV 2021` 均通过（ExitCode = 0）；
- UE 默认 `-HV 2018` 会因 `Inference.hlsli:133` 的 `template<int IN, int OUT, bool OUTPUT_LAYER>` 报错。

**设计选择（详见开放决策 PB2）**：
- **推荐**：编写薄包装头 `NTCInferenceUE.ush`，将 4 个固定维度的 `NtcEvaluateLayerINT8`（`48→64`、`64→48`、`48→32`、`32→16`）展开为 4 个普通非模板 HLSL 函数（约 80 行），直接兼容 UE 默认 `-HV 2018`，**零改动全工程 ShaderCompiler 编译参数**，且仍严格保持与 `Inference.hlsli` 逐比特等价的 DP4a 数学。
- **注意寄存器与栈控制**：在 DXR `PathTracingMaterialHitShader.usf` 中，CHS 对局部变量栈与寄存器极为敏感；`NTCInferenceUE.ush` 中每层外循环保留 `[loop]`（避免完全展开导致寄存器爆炸，与 `Inference.hlsli:144` 一致），并在 M1 实测对比寄存器占用与 DXR 渲染时间增量。

### 3.4 STF（随机纹理滤波）与 Path Tracer / BasePass Mip 选择

MLP 不可线性插值，必须显式处理采样坐标与 Mip：

1. **Mip 计算**：
   - **BasePass**：通过 `ddx(UV)` / `ddy(UV)` 计算各向异性/各向同性 LOD，传入 `mipFloat`；
   - **Path Tracer**：直接复用 UE `MaterialParameters` 传入的光线微分导数（`MaterialParameters.TexCoords_DDX` / `DDY`）计算 `mipFloat`；若处于无微分回退分支，则按配置使用最低安全 bias（如 `mip = 0`）并记录诊断标记。
2. **STF 抖动实现**：
   - **Mip 随机取整**：`int mipLevel = clamp(int(floor(mipFloat + RandMip)), 0, imageMips - 1)`，用单次 MLP 评估期望等价于三线性插值；
   - **UV 随机抖动（Bilinear / Anisotropic 近似）**：在当前 `mipLevel` 的 texel 空间上叠加 `[-0.5, 0.5]` 抖动（`int2 texel = int2(floor(uv * imageSize - 0.5 + RandUV))`），单次采样期望等价于双线性过滤；
   - **随机数来源**：
     - **Path Tracer**：复用 Path Tracer 当前像素与当前 SPP / 弹射深度的低差异随机数（Sobol / RandomSequence），确保跨 SPP 快速无偏收敛；
     - **BasePass 视口预览**：使用屏幕像素坐标 + `View.StateFrameIndexMod8` 的时域蓝噪/IGN（Interleaved Gradient Noise），交由 TSR / DLSS 实时收敛。

---

## 4. 影视 CG 分层资产工作流与 Cook / MRQ 契约

1. **分层策略（编辑期工具支持）**：
   - 在 `NTCEditor` 提供资产分类标签/审计报告：自动标记「建议转 NTC（中远景环境/建筑/道具 4K/8K 8-bit PBR）」与「建议保持原生（16-bit/Float EXR 置换图、HDRI、标记为 Hero Close-Up 的近景角色皮肤）」；
   - 支持编辑期一键全局开关（`r.NTC.OnSample.UseSourcePreview`）：美术迭代期可无痛看源图，出片前一键切回 NTC 推理并在 Path Tracer 视口做 A/B 划屏对比。
2. **Cook / MRQ 独立进程**：
   - 确保含 `UMaterialExpressionNTCSample` 的材质在 Cook 时把 `ps_6_6` 与 `lib_6_6`（Path Tracer CHS）变体正确编入包体；
   - 沿用 v1 已验证的「共享贴图保护」Cook 剥离规则，仅剥离不再被任何原生资产引用的源贴图。

---

## 5. UE 5.8 源码补丁清单（严格受控）

所有引擎补丁由编译宏 `WITH_NTC_ONSAMPLE` 与运行期开关护栏保护：

| 补丁点 | 目标文件（UE 5.8.4） | 改动内容 | 备注 |
| :--- | :--- | :--- | :--- |
| **P-B1** | `Core/Public/PixelFormat.h`、`Core/Private/PixelFormat.cpp`、`D3D12RHI/Private/D3D12RHI.cpp` | 注册 `PF_B4G4R4A4` → `DXGI_FORMAT_B4G4R4A4_UNORM` | 与方案 A P-A1 完全共享，同一补丁 |
| **P-B2** | `Engine/Public/MaterialShared.h`、`Engine/Private/Materials/MaterialUniformExpressions.cpp`、`MaterialUniformExpressions.h` | 为 `Material` Uniform Buffer 增加 NTC 打包常量 + `Texture2DArray` + `ByteAddressBuffer` + `SamplerState` 槽位（仿 `SparseVolumeTexture`） | 仅含 NTC 节点的材质生效，非 NTC 材质零开销 |
| **P-B3** | `Engine/Private/Materials/HLSLMaterialTranslator.cpp`、`Engine/Shaders/Private/MaterialTemplate.ush` + 新增 `NTCInferenceUE.ush` | 生成单次 `NtcEvaluateTextureSet` 调用并缓存多通道输出局部变量 | BasePass 与 Path Tracer 自动共用 |
| **P-B4** | `Engine/Public/Materials/MaterialExpressionNTCSample.h`（或插件内注册表达式） | `UMaterialExpressionNTCSample` 与 `UMaterialExpressionNTCSampleParameter` | 需对接 `FMaterialCompiler` |

> **工具链免改动保证（M0–M1）**：不升级 DXC，不升级 Agility SDK，不改动 `ShaderFormatD3D` 的 Shader Model 列表。

---

## 6. 开放决策（需作者拍板）

| ID | 决策项 | 候选方案 | 权衡与推荐 |
| :--- | :--- | :--- | :--- |
| **PB1** | Latent 纹理像素格式 | 1. 注册 `PF_B4G4R4A4`（与方案 A 共享 P-A1）<br>2. `PF_R16_UINT` + Shader 手动 4-tap 解包 | **推荐 1**：Path Tracer CHS 对指令数与带宽敏感，免费硬件双线性过滤可省去每次推理 32 次 `Load` 与解包指令，且显存 1×。 |
| **PB2** | HLSL 2021 模板兼容方式 | 1. 编写展开 4 层的非模板 `NTCInferenceUE.ush`（兼容默认 `-HV 2018`）<br>2. 对含 NTC 节点的材质挂 `CFLAG_HLSL2021` 直接 `#include "Inference.hlsli"` | **推荐 1**：零侵入 UE 材质编译器默认 `-HV 2018` 标志，规避 UE 庞大既有 `.ush` 在 `-HV 2021` 下可能触发的隐式语法/重载警告；仅约 80 行展开代码，易审查。 |
| **PB3** | 通道语义到材质引脚的映射方式 | 1. 上传权重前调用 `ShuffleInferenceOutputs()` 统一重排到固定 PBR 槽位<br>2. 在 Shader 里传索引表动态索引 `outputs[idx]` | **推荐 1**：LibNTC 原生支持零运行时开销的权重输出重排，Shader 端零动态索引寄存器压力（避免 `outputs[]` 退化到局部栈内存！）。 |
| **PB4** | M2 是否升级 Cooperative Vector（SM 6.9） | 1. 先测 M1 DP4a 在 Path Tracer 里的实际渲染时间占比，超过阈值（如 >20%）再单开 ADR 升级 DXC + Agility SDK<br>2. 一开始就升级工具链直接做 CoopVec | **推荐 1**：先拿实测数字说话，避免在核心链路未验证前把时间耗在引擎第三方工具链升级上。 |
| **PB5** | 能力不足时的降级策略（对应总规格 D8） | 1. 保留源图时自动切原生材质预览，无源图则明确报错拒绝<br>2. 自动回退 On-Load | **推荐 1**：离线渲染显存敏感，静默回退 On-Load 会把 4K/8K 贴图全量展开成 BCn，直接触发原本要避免的 OOM。 |

---

## 7. 小步里程碑与作者可验证停点

| 里程碑 | 目标 | 作者可独立验证的停点 |
| :--- | :--- | :--- |
| **M0：材质 UB + BasePass 单材质闭环** | 完成 P-B1 + P-B2 + P-B3 + `NTCInferenceUE.ush` + `UMaterialExpressionNTCSampleParameter`；在测试球上以单套 2K PBR `.ntc` 跑通 BasePass 实时预览 | 视口实时显示 BaseColor / Normal / ORM；RenderDoc 确认显存中仅有 `B4G4R4A4` Latent + ~9.5 KB Weights，无 BCn 贴图；非 NTC 材质 Shader diff 为空 |
| **M1：Path Tracer + STF 纵向出片闭环** | 打通 Path Tracer CHS（`lib_6_6`）光线微分 Mip + STF 随机数接入；MRQ 导出 16-bit EXR；验证反射/折射次级光线全分辨率采样 | 在含镜面反射与 GI 的测试场景中，Path Tracer 64/256 SPP 出片成功；镜面反射内可见完整分辨率细节；对照原图输出 EXR PSNR / SSIM 与单帧秒数 |
| **M2：大场景显存压测 + CoopVec 决策点** | 在高贴图密度场景（含多套 4K PBR 环境资产）中，对比原生贴图 vs 方案 B 的总 VRAM、Path Tracer 渲染时间、MRQ 稳定性与 EXR 误差 | 产出完整实测报告，记录真实 VRAM 压缩比与渲染时间增幅；依据 DP4a 耗时占比决定是否立项升级 DXC/Agility SDK 接入 `InferenceCoopVec.hlsli` |

---

## 8. 验收门槛与评测指标

1. **正确性门槛**：
   - **双通一致性**：同一套 `.ntc` 在 BasePass 与 Path Tracer 下的基础反照率、法线朝向（DX/UE Y-down 约定）、粗糙度/金属度严格一致；
   - **光追次级光线验证**：在主相机不可见、仅通过镜面反射或玻璃折射可见的区域放置 NTC 材质，确认无糊化、无黑块、无 Feedback 依赖；
   - **STF 收敛性**：对比 16 / 64 / 256 / 1024 SPP 序列，确认 STF 引入的纹理滤波方差随 SPP 正常收敛，无偏色或高频摩尔纹；
   - **资源安全**：连续 PIE 进出、MRQ 多镜头批渲染、材质实例热切换无显存泄漏、无悬空 SRV。
2. **量化评测矩阵（固定场景 Win64，UE 5.8.4 Path Tracer + MRQ）**：
   - 对比组：**原生贴图（全常驻 / 高预算不降 Mip）** vs **方案 B（DP4a + STF）**；
   - 必须记录：**总 VRAM 峰值与稳态（拆出贴图/Latent/BVH/帧缓冲）**、**Cook/包体体积**、**固定 SPP（如 128 / 256 SPP）单帧渲染秒数与相对增幅（%）**、**16-bit EXR 误差（PSNR / SSIM / Flip 或局部 4× 放大肉眼检视）**、**首次 Shader 编译耗时**；
   - 明确标注是否排除近景英雄资产与置换图（分层统计）。

---

## 9. 许可证与合规声明

- 本仓库新增 C++ / HLSL 代码与文档遵循 MIT License；
- 引擎源码补丁（P-B1 至 P-B4）严格遵循 Epic Games Unreal Engine EULA 分发范围，仅以可审查 patch / 私有分支形式维护；
- LibNTC 头文件、着色器算法参考与 `libntc.dll` 受 NVIDIA RTX SDKs License 约束，不随本仓库再分发。
