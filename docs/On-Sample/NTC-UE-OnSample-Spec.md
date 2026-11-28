# NTC On-Sample 规格（历史总草稿 / 已拆分为方案 A 与方案 B）

> 状态：**已由双标准基线规格替代（Superseded on 2026-11-27）**。本文件保留作为早期研究记录；最新架构决策与具体实现规格请直接查阅：  
> - **架构与权衡总览**：[NTC-UE-VT-Routes-And-Tradeoffs.md](./NTC-UE-VT-Routes-And-Tradeoffs.md)（v1.0，方案 A vs 方案 B 双标准基线）  
> - **方案 A（实时渲染标准基线 — VT Page Producer）**：[NTC-UE-PlanA-Realtime-Spec.md](./NTC-UE-PlanA-Realtime-Spec.md)  
> - **方案 B（离线渲染标准基线 — Path Tracer Shader On-Sample）**：[NTC-UE-PlanB-Offline-Spec.md](./NTC-UE-PlanB-Offline-Spec.md)  
> 日期：2026-11-25（归档日期：2026-11-27）  
> 目标引擎：UE 5.8 源码构建；首个目标平台 Windows x86_64 + NVIDIA DX12。  
> 背景实测：[On-Load VT Benchmark](../On-Load/NTC-UE-OnLoad-VT-Benchmark.md)。总规格：[NTC-UE-Spec.md](../NTC-UE-Spec.md)。

## 1. 结论与术语

On-Load 纯插件路线在大规模 VT 场景中的实用价值已被实测否定。原因是 On-Load 产出全 Mip 常驻 BCn 纹理，不能接入 UE VT 的按页流送/physical pool 生命周期；保留 VT 时可转换的贴图覆盖率不足，关闭 VT 又丢失按页流送并造成启动和显存尖峰。此结论不等于 NTC 算法与 VT 数学上互斥。

本规格将 **On-Sample** 定义为“NTC 表示在运行时按需消费，且不常驻整套解码后 BCn Mip 链”。它不预先限定推理一定发生在每个屏幕像素：UE VT 下，首选让 VT 页请求驱动 NTC 页生成；非 VT 纹理可使用材质采样时的着色器推理路径。两者共用 NTC 资产和推理核心，但属于不同执行后端。

名词：**virtual page** 是 VT 请求/驻留的纹理页；**producer** 是响应页请求并提供页数据的生产者；**physical pool** 是复用存放已驻留页的 GPU 物理页池；**latent** 是 NTC 的紧凑潜在表示；**MLP** 是从 latent 重建通道值的多层感知机；**STF** 是缓解随机纹理采样伪影的随机纹理滤波。

## 2. 目标与非目标

### Must

- 对选用 NTC 的 Streaming Virtual Texture 保留 UE 页请求、反馈、mip 选择、物理页池预算及页淘汰行为。
- 只为当前请求页执行有界工作；不得因首次材质可见而解码整套纹理或全 Mip 链。
- 支持联合训练的多通道 PBR 数据及一致的语义、色彩空间、mip、边界处理。
- 复用 `UNTCTextureSet` / `.ntc`，共享压缩元数据；不得要求 On-Load 消费者依赖新引擎符号。
- 有可关闭的引擎补丁、清晰的平台能力检查、明确失败行为和可复现对照测试。
- 对不适用资产保持原生 UE 纹理路径；不要求全工程材质编译 NTC 变体。

### 非目标（首个原型）

- Runtime Virtual Texture（渲染材质输出的 RVT）自动转换为 NTC；其生产链另行评估。
- Mobile、非 NVIDIA GPU、非 DX12、运行时训练/压缩。
- Mixed 自动策略、跨帧质量调度及运行时往返切换。
- 声称在未测量前一定降低显存、改善帧时间或支持任意材质节点图。

## 3. 两条执行路径

### A. VT page producer（推荐主路径）

```text
VT feedback / 页请求
  → UE VT 请求指定 producer、layer、mip、virtual address
  → NTC page producer 取得对应压缩数据/latent 区域
  → GPU 推理生成该页所需通道与 border
  → 写入 UE 分配的 physical page targets
  → UE 原有 finalizer、page table 映射、采样与淘汰
```

推理必须发生在 VT producer 的请求页上下文中，而非像素 shader 内重建整张贴图。优先调查 UE 5.8 的 `IVirtualTexture::RequestPageData` / `ProducePageData` / finalizer 合约，以及 `VirtualTextureSystem` 对页 target 的分配、上传和同步。实现不得绕开 VT feedback 或私建第二套页表/物理池。

若 LibNTC 不能直接输出到 UE 提供的 RHI 页 target，原型允许一个有上限的 transient scratch/intermediate，但必须在同一设备、同一 GPU 队列上完成并及时回收；禁止 readback 到 CPU、独立 D3D12 设备和整 Mip 常驻输出。scratch 的峰值字节数和并发上限必须测量并受预算约束。

### B. 非 VT 材质采样 shader（次路径/独立阶段）

```text
材质专用 NTC binding
  → latent 与 weights GPU resource
  → 专用材质节点/表达式生成受限 NTC shader variant
  → shader 对采样坐标取 latent 邻域并运行 MLP（+ STF 可选）
  → 输出指定语义值
```

此路径适用于非 VT texture，不自动解决 VT physical page 写入问题。不得把 MLP 注入所有材质的全局模板。首版限定支持明确的 NTC 材质表达式/绑定，不承诺任意 `TextureSample` 自动替换。

### 主架构选择

首个 VT 纵向原型采用 A。B 不作为 A 的前置依赖，可在 VT 页生产闭环成立后单独评估。若 NVIDIA SDK 的硬件采样方案实测证明只能用 shader-side per-pixel inference，则将其作为备选原型，与 A 比较 page production 成本、采样成本、显存和 VT 接入复杂度；不得仅凭“On-Sample”名称将其默认视为 VT 兼容方案。

## 4. 资产与地址映射契约

`UNTCTextureSet` 保存联合通道描述、源尺寸、训练/布局版本、semantic map、LibNTC 版本、latent/weights BulkData 及可被页 producer 查询的 mip/块索引。具体 `.ntc` 内部块是否可随机访问、是否需要额外索引，由数据格式审计确认；若格式只能整包解码，需先解决随机访问，不能在每次 page miss 解整个 TextureSet。

页请求键至少包含：TextureSet 身份、VT producer generation、layer mask、mip、virtual address、目标格式/语义布局。由 UE VT 页坐标和 mip 明确映射到 NTC latent 坐标；边界页必须按 UE tile border 需求读取邻域，保证跨页过滤连续。所有 PBR 通道必须使用同一页请求与一致坐标变换，不能各自独立选 mip。

Mip 语义必须一致：页级 MLP 输出应对应请求 mip 的目标采样分布。首原型可采用 NTC 训练/存储的 mip-aware 表示；若需运行时从更高分辨率 latent 生成低 mip，必须验证抗混叠和随机访问成本。不得把普通双线性下采样结果默认当作等价。

输出到 VT physical page 的像素格式、通道打包、sRGB/linear、法线解码约定、tile size、border 和 page table layer 数由 producer description / UE pool 配置确定，不得硬编码独立于目标 pool 的假设。

## 5. 运行时生命周期与并发

- **Prepare**：加载 TextureSet 元数据和可索引的 NTC 数据；创建所需 GPU 表示。准备阶段不解码 BCn，也不强制把所有 latent/weights 全部锁驻 VRAM；驻留策略由预算和 SDK 可寻址性原型决定。
- **Request**：UE 页系统发起请求。request handle 与 generation 用于区分取消、重复、过期请求；同一页并发请求可合并。
- **Produce**：在 UE 指定的 render/RHI/RDG 同步契约内读取数据、提交推理并写目标页。禁止在任意 worker thread 直接调用不安全的 RHI 操作；异步任务只做 SDK/CPU 可并发准备，RHI 提交由合法线程/命令列表执行。
- **Finalize**：只在写入完成及资源状态转换/队列同步完成后，让 UE finalizer/page map 发布页。页未完成不得映射为有效页。
- **Evict/Release**：物理页由 UE pool 原有机制回收；NTC 页缓存、临时 scratch 与请求状态按 fence 完成后释放。纹理销毁、producer unregister、PIE 重启和设备丢失均需清理，不保留悬空 UObject/RHI 引用。
- **Cache**：可缓存已计算的 NTC 页，但缓存预算必须计入显存；cache key 包含 set revision、mip/address、输出布局和推理版本。物理页池仍是页驻留的最终权威，NTC cache 不得阻止 VT 淘汰。
- **Deduplication**：相同 set 被多个材质引用时共享 NTC GPU 表示；producer/page pool 生命周期不能因某一个绑定销毁而提前释放共享表示。

## 6. 材质与 Cook

新增并列的引擎侧消费者（暂名 `UNTCSampleBinding` 或等价材质表达式），不继承 `UNTCMaterialBinding` 的 On-Load 解码/填 MID 行为。VT 材质须在 cook/shader compile 阶段明确声明 NTC VT 路径，生成对应 producer 和 shader permutation；普通材质只为显式使用 NTC expression 的资产生成 B 路径变体。

Cook 保留 TextureSet、NTC 数据、必要随机访问索引、材质绑定和被引用 shader 变体。只有确认资产在所有 cooked 用途中均由 NTC 消费者替代后，才允许剥源图；未替代的引用、编辑器预览、fallback 或其他材质仍要求源图时必须保留。Cook 期间不得训练或生成全量解码纹理。

## 7. 能力、降级与错误

首个目标平台设为 Win64 + NVIDIA DX12；On-Sample capability 尚未在本仓库验证。启动时查询 RHI、GPU feature、NTC SDK backend、所需 Cooperative Vector/int8-dot 等 capability；实际所需 feature 以 LibNTC v0.10.1-beta 接口审计和运行时探测为准，不在此假定硬件支持矩阵。

降级决策 D8 尚未拍板。推荐三选一并由用户在 ADR 定案：

1. 自动 On-Load：兼容性最好，但需接受全纹理 BCn 显存和解码尖峰，不能作为大场景默认静默行为。
2. 源图/native UE texture：质量和 UE 行为最可预测，但 Cook 必须保留源图，失去 NTC 包体收益。
3. 明确报错并拒绝该材质：运行结果可诊断，但资产不可用。

建议首原型使用 2：仅当源图明确保留且绑定允许 fallback 才自动降级；否则报告错误。日志包含 set、材质、请求阶段、RHI、feature 和原因。GPU device lost / shader failure 不得死锁 VT 请求；应结束或拒绝请求并触发明确 fallback/错误路径。

## 8. UE 5.8 接触面与研究任务

源码初查确认 VT 系统具有 producer 请求/生成页的抽象，`VirtualTextureSystem` 经 `RequestPageData`、`ProducePageData` 与 finalizer 消费页；因此 producer 是本方案的主要调查入口。此处只是源码结构观察，不代表 NTC 可直接实现为普通插件 producer，也未证明其公开扩展性。

实施前必须完成：

1. 追踪 `IVirtualTexture`、`FVTProducerDescription`、`FVTProduceTargetLayer`、finalizer 的声明与调用时序，确定能否写入指定 RHI target，以及同步、取消、错误传播契约。
2. 追踪 streaming VT 上传路径和现有 transcode/cache 实现，确认最小补丁应落在 Engine/Renderer、Engine VT producer 还是专用 renderer module；勿仅凭符号名选接触面。
3. 审计 LibNTC On-Sample API：latent 地址范围、块随机访问、mip 语义、输出纹理/队列互操作、设备兼容、CoopVec/int8 要求、dispatch 粒度及许可证限制。
4. 建立最小 RHI spike：一页输入、一页物理 target、fence/barrier 正确、无 CPU readback；先验证正确性再做性能优化。
5. 记录每个 Engine 补丁文件、原因、关闭开关、与 UE 5.8 基线的应用/重建步骤。引擎源码不在普通插件接口允许范围时，采用可审查 patch，不把私有 Engine header 依赖伪装成稳定插件 API。

相关源码观察入口：`Engine/Source/Runtime/Renderer/Private/VT/VirtualTextureSystem.cpp`；`Engine/Source/Runtime/Engine/Private/VT/UploadingVirtualTexture.cpp`；实际接口声明需继续定位至本树对应头文件并记录行号/契约。

## 9. 验收与实验矩阵

### 正确性门槛

- 单页与全 mip 层级对照原始 UE texture/离线 NTC reference；报告每语义误差、色彩空间、法线角误差和页边界接缝。
- 相机移动、快速 mip 变化、遮挡后重现、页请求重复/取消、异步完成乱序、GC/PIE 退出及设备重置均无错误映射、死锁、泄漏或崩溃。
- 页反馈和请求量与非 NTC VT 基线一致；缺页期间遵循 UE 原有 fallback behavior。
- 多个 VT layer/材质、材质实例、cook-stripped 与保留源图两类资产均通过。

### 性能记录

同一 UE 5.8.4 Shipping 场景和 GPU 下比较原生 VT 与 NTC VT，记录：Cook/pak 大小、首次可见和相机移动 hitch、page miss→page ready 延迟 P50/P95/P99、每页 GPU/CPU 时间、吞吐、丢帧、总 VRAM 与峰值 scratch、latent/weights 驻留、physical pool 占用、CPU/RAM、页边界及画质误差。分别测冷缓存/暖缓存、静止/快速运动、低/高竞争；说明 shader/PSO 冷启动是否计入。

不可用“包体压缩率”单独判成功。必须同时证明 VT streaming 未回退、瞬时显存有界、页生产没有不可接受 hitch，并以 benchmark 预先登记项目目标阈值；阈值由目标项目/硬件基线决定，本研究版不虚构数字。

## 10. 开放决策

| ID | 决策 | 候选/当前建议 | 状态 |
| --- | --- | --- | --- |
| OS1 | VT 主执行位置 | producer 页生成（推荐）；逐像素 shader + VT 专用 latent pages；组合 | 原型前验证 |
| OS2 | Cook 输入数据是否随机可寻址 | `.ntc` 原生随机读取；Cook 生成索引/分块 sidecar | 格式审计 |
| OS3 | LibNTC 输出如何进入 UE page target | 直接 RHI target；同设备 scratch + copy | RHI spike |
| OS4 | D7 载体及补丁位置 | Engine/Renderer 专用 producer；受控 Engine plugin + 最小 patch | ADR，实施前拍板 |
| OS5 | D8 不支持时降级 | 保留源图并 native fallback（推荐）；On-Load；拒绝 | 用户/项目拍板 |
| OS6 | 首版是否支持非 VT per-pixel On-Sample | 支持独立 B 路径；仅 VT producer | VT 闭环后决定 |
| OS7 | Mip 生成语义 | NTC mip-aware 输出；从高 mip latent 重建并抗混叠 | SDK/画质实验 |

开放决策不是本研究版已批准的实现细节；不得在代码中默默固定而不更新本表。

## 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| v0.1 | 2026-11-25 | 根据 On-Load/VT 实测启动研究；提出 producer 页生成主路径，列出 shader 路径、验证任务与开放决策 |
