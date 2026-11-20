# NTC × UE 模块复用评估（Godot 0.1.1 → ue-ntc）

> 评估对象：本仓库 Godot 4.7 GDExtension 0.1.1（迁移前 HEAD = `59c6a0b`）
> 目标形态：UE 5.8 插件 `Plugins/NTC`（[Spec](./NTC-UE-Spec.md) §5 / §6.1，[Plan](./NTC-UE-Migration-Plan.md) §4 / §5）
> 结论作用：决定哪些代码进 `Plugins/NTC`、哪些只留在 `reference/`、哪些删除

与 Spec / Plan 冲突时以 Spec 为准。本文只回答「旧代码怎么处置」，不定义 UE 架构。

---

## 1. 判定口径

三条硬指标：

1. **是否引用引擎类型**（`godot::`、`godot_cpp`、GDExtension ABI）。
2. **是否依赖引擎语义**（`Resource` 序列化、`BaseMaterial3D` 槽位、PCK / 导出钩子、`ClassDB` 注册）。
3. **UE 侧有没有等价消费者**（Spec §5 的 L0 `UNTCTextureSet` / L1 On-Load / L2 On-Sample）。

复用等级：

| 等级 | 含义 | 处置 |
| --- | --- | --- |
| **A** | 零引擎符号，只依赖 LibNTC + 平台 API / std | 直接复用 |
| **B** | 业务逻辑可搬，边界类型需换（String / 数组 / 像素格式枚举 / 提交 API） | 移植复用 |
| **C** | 代码与引擎对象深度绑定 | 只保留行为契约，代码删除 |
| **D** | Godot 工程、资产、构建期或发布期专属 | 删除 |

---

## 2. 判定总表

`godot` 计数为 `godot::` / `godot_cpp` 出现次数（含 `#include` 行）；`libntc` 计数为 LibNTC 符号出现次数，供对比参考。

| 旧文件 | 行数 | godot | libntc | 等级 | 结论 |
| --- | ---: | ---: | ---: | --- | --- |
| `src/ntc_compress.cpp` / `.h` | 308 | **0** | 81 | **A** | **保留** → `reference/godot-onload-0.1.1/`，首个移植项 |
| `src/ntc_decode.cpp` / `.h` | 817 | 2 | 81 | **B**（边界 2 处） | **保留** → 同上；按 §3.2 拆三层 |
| `src/ntc_vk.cpp` / `.h` | 595 | **0** | 26 | **A（仅 Vulkan 后端）** | **保留** → 同上；D1 钉 DX12 后降为参考 |
| `src/ntc_runtime.cpp` / `.h` | 213 | 2 | 47 | **C + D** | **删除**；仅 `libntc.dll` 延迟加载策略写进 §5.7 |
| `src/ntc_texture_set.cpp` / `.h` | 263 | 5 | 5 | **C** | **删除**；L0 契约改由 [Spec §7.1](./NTC-UE-Spec.md) 承担 |
| `src/ntc_material.cpp` / `.h` | 692 | 7 | 8 | **C** | **删除**；On-Load 消费者在 UE 重写（Spec §7.2） |
| `src/register_types.cpp` / `.h` | 50 | 4 | 9 | **D** | **删除**（→ `IMPLEMENT_MODULE` + `.uplugin`） |
| `CMakeLists.txt` | 69 | — | — | **D** | **删除**（→ UBT `*.Build.cs` + `ThirdParty/LibNTC`） |
| `demo/`（17 MB 贴图、`.gdextension`、`.tres`、对比场景） | — | — | — | **D** | **删除** |
| `tools/`（导出对比、AssetLib 打包、发布测试） | — | — | — | **D** | **删除** |
| `media/`、`icon.png` | — | — | — | **D** | **删除** |
| `docs/NTC-Godot-Architecture.md`、`docs/NTC-Godot-Integration-Plan.md`、`docs/ASSET_LIBRARY.md`、`docs/community/` | — | — | — | **D** | **删除**（设计契约已落在 Spec §5 与本文 §5） |

结论：**7 个原生源文件里只有 3 个（compress / decode / vk，共 1 720 行）值得留**，其余约 1 220 行 Godot 侧代码全部删除。这与 Spec §5 的分层判断一致——可复用的恰好是与引擎无关的压缩、解码与设备层；凡是绑在 `Resource` / `StandardMaterial3D` / 导出钩子上的都不值得搬。

---

## 3. 逐项结论

### 3.1 `ntc_compress` — 直接复用（A）

**为什么**：只 `#include "ntc_compress.h"` 与 `<libntc/ntc.h>`，其余全是 `std::`。`NtcCompressRequest` / `NtcCompressChannel` / 进度回调是纯数据结构，与 UE 无冲突。

**移植时唯一要动的**：

- `on_log` 回调接 `LogNTC`；`NtcCompressProgress` 直接喂进度 UI。
- 输入 `mip_rgba8` 由 UE 侧把 `FImage` 转成 RGBA8 缓冲后填入（LibNTC 的 `ChannelFormat::UNORM8` + `pixelStride = 4` 契约不变）。
- 文件 I/O：`request.output_path` 用原生绝对路径；`SaveToFile` 不接受 `/Game/...` 虚拟路径。

**不要改的**：`stepsPerIteration = 100`（防 Windows TDR）、`PickLatentShape` 的 bpp 对齐、通道总数 1..16 校验、`AbortCompression` 取消点。

### 3.2 `ntc_decode` — 移植复用（B），拆三层

文件里只有 2 处引擎边界（`NtcDecodedTexture` 的 `godot::String` / `godot::Image::Format` / `godot::PackedByteArray`），但整体是 Vulkan 端到端提交代码。按层拆：

| 层 | 内容 | UE 处置 |
| --- | --- | --- |
| LibNTC 交互层 | `CreateContext` → 解压 pass 描述 / 常量缓冲 / 权重类型 / latent 描述 / 块压缩 pass 取 SPIR-V | **逻辑原样保留**；SPIR-V 换成目标后端产物（Vulkan RHI 直接可用，DX12 需 DXIL） |
| 图形提交层 | descriptor set、image barrier、staging 上传、readback | 依 D1：DX12 需重写，**执行顺序与 barrier 语义不变**（上传 latent → 权重 buffer → 解压 pass → 块压缩 pass → readback） |
| 结果映射层 | `godot_format_for_bc()`、`PackedByteArray` 组装 | **换 2 处**：`FORMAT_BPTC_RGBA` / `FORMAT_RGTC_R` → `PF_BC7` / `PF_BC4` / `PF_BC5`；`PackedByteArray` → `TArray<uint8>` |

别丢的两个事实：解码先落 `R8G8B8A8_UNORM` / `R8_UNORM` 中间图像，再由 LibNTC 块压缩 pass 产出 BCn；4×4 dummy 权重图是 LibNTC 绑定要求，不是 bug。

### 3.3 `ntc_vk` — 保留，但默认不进 v1 主线

零引擎符号（动态加载 `vulkan-1.dll`、自建 instance/device、`PFN` 表）。**它只在「On-Load 走 Vulkan」时成立**。D1 倾向 DX12，因此：

- v1 钉 DX12 → `ntc_vk` 只作「独立设备 + 零拷贝上传」的参考实现，不要照搬成 DX12 骨架。
- v1 临时走 Vulkan（先用 UE Vulkan RHI 验证）→ 可直接复用，也是 Phase 4 同设备解码（A2）的起点。

### 3.4 On-Load 消费者（`ntc_material`）— 删代码，留契约

`NTCSMaterial3D` 是 `StandardMaterial3D` 子类：编辑期 debounce 重训 + 运行期回填槽位，全部绑死 Godot 对象生命周期与导出钩子。UE 侧按 Spec §7.2 用 `UNTCMaterialBinding` + MID 重写。**行为契约见 §5.1 / §5.3 / §5.5，必须继承，否则等于重新发明。**

### 3.5 L0（`ntc_texture_set`）— 删代码，留字段

`NTCTextureSet` 是 `Resource`：`file_path` / `embedded_bytes` / `semantic_map` 序列化进 `.tres`，解码结果缓存成 `ImageTexture`。UE 版是 `UNTCTextureSet`（UAsset + BulkData，D3），字段与职责见 Spec §7.1，代码无可复用价值。

### 3.6 `ntc_runtime` — 删代码，留加载策略

`NtcRuntime` 是 Godot 单例（`Object` + `ClassDB`）。唯一通用的是 `LoadLibrary` + 延迟绑定 `libntc.dll` 与建 context 前的 capability 探测。UE 侧改 `UNTCSubsystem`（Spec §10.1），策略见 §5.7。

---

## 4. 删除清单与恢复

被删内容全部仍在 git 历史，可逐文件取回：

```powershell
git ls-tree -r --name-only 59c6a0b      # 迁移前完整文件清单
git show 59c6a0b:src/ntc_material.cpp > ntc_material.cpp
```

`src/` 里保留下来的 6 个文件已复制到 `reference/godot-onload-0.1.1/`，**内容与 `59c6a0b` 逐字节一致**（未加注释、未改 include），便于用 `git diff 59c6a0b -- <path>` 对拍；移植时再复制到 `Plugins/NTC/Source/NTC/Private/` 后修改。

**不要因为「反正 git 里有」就把 Godot 依赖复活进 UE 分支**：A/B 级以外的代码只会增加编译面与维护面。

---

## 5. 需要迁移的行为契约（代码已删，规则必须留下）

### 5.1 槽位 / 通道 / 色彩空间 / 目标格式

| 槽位 | 语义键 | 通道 | 色彩空间 | 解码后 BCn |
| --- | --- | ---: | --- | --- |
| Albedo | `albedo` | 3（有真实 alpha 时 4） | sRGB | BC7 |
| Normal | `normal` | 3 | Linear | BC7 |
| Roughness | `roughness` | 1 | Linear | BC4 |
| Metallic | `metallic` | 1 | Linear | BC4 |
| Ambient Occlusion | `ao` | 1 | Linear | BC4 |
| Emission | `emission` | 3 | sRGB | BC7 |

总通道预算 16；标准 PBR 六槽全开 = 12（albedo 带 alpha 时 13），不是瓶颈。LibNTC 的 `bpp` → `PickLatentShape` 会对齐到最近支持的 latent 形状，对外应回报**实际** bpp。

### 5.2 几何与 mip

- 第一个被赋值的槽位决定整套分辨率，其余槽位缩放到该尺寸。
- 宽高向上取整到 4 的倍数，最小 4×4。
- 生成完整 mip 链（上限 16 级）；法线降采样时重新归一化。
- 源图必须 CPU 可读（Godot 侧 `get_image()` 有像素）：UE 等价约束是**源贴图不能是仅 GPU 可读的渲染目标或虚拟纹理**。

### 5.3 复用签名（省掉重复训练）

签名 = `bits_per_pixel | training_steps | 每个槽位的资源路径 + 尺寸`。加载时与 rebuild 时都重算：一致且 `.ntc` 存在 → 不重训。改 bpp / 步数 / 换图 → 签名变 → 重新排队（debounce 0.8 s，连续拖图只触发一次）。训练中再次请求 → 取消当前并重启。UE 侧建议：签名存 UAsset，触发点用 `PostEditChangeProperty`，重建走 `Invalidate` 后的延迟队列。

### 5.4 线程与 TDR

训练在 worker 线程按 100 step/次推进，主线程 0.25 s 轮询进度。存在的理由只有 Windows GPU watchdog（TDR）：长 4K 训练不能一次跑完 20 000 步。UE 侧保持同样切分（`AsyncTask(ENamedThreads::AnyBackgroundThreadNormalTask, …)` + Tick 轮询），**不要换成一次性阻塞调用**。

### 5.5 语义回退键顺序（apply 找图时的兜底）

`semantic_map` 命中优先，否则按小写名字回退：

- albedo：`ntcsem:albedo` → `albedo` → `diffuse` → `basecolor` / `base_color` → `color`
- normal：`ntcsem:normal` → `normal`
- roughness：`ntcsem:rough` → `rough`
- metallic：`ntcsem:metal` → `metal`
- ao：`ntcsem:occlusion` → `occlusion` → `ambient` → `ao`
- emission：`emiss`

UE 侧建议直接对齐引擎参数名（`BaseColor` / `Normal` / `Roughness` / `Metallic` / `AO` / `Emissive`），回退表照旧，避免旧 `.ntc` 的语义键失效。

### 5.6 导出 / Cook 剥离（不要照抄 Godot 版）

Godot 0.1.1 的 `ntc_strip_sources` 是粗暴规则：跳过工程内**所有** `.jpg` / `.png` / `.ctex`（真实项目会连 UI 贴图一起丢掉）。UE 侧必须按引用可达性判断（Spec §9 `bStripSourceTexturesWhenCooking`），只剥离显式标记的 NTC 资产的源贴图，**禁止**按扩展名全局剔除。

### 5.7 LibNTC 动态库加载

旧实现：`libntc.dll` 与扩展同目录、`/DELAYLOAD` 延迟绑定、`LoadLibrary` 失败时给干净的运行期错误而不是加载失败。UE 侧：`ThirdParty/LibNTC` 提供 `.lib`（延迟加载）+ `.dll`（随 Binaries 拷贝），`UNTCSubsystem::EnsureLibraryLoaded()` 报错走 `LogNTC`；DLL 缺失按 Spec §8.1「初始化失败不崩、后续 API 报错」处理。

---

## 6. 移植任务清单（对齐 Plan Phase）

| # | 任务 | 输入 | 对应 Plan |
| --- | --- | --- | --- |
| T1 | 压缩层进 `Source/NTC/Private/Core/`，`Build.cs` 挂 LibNTC；Editor 侧 AsyncTask + 进度 | `ntc_compress.*` | Phase 2 |
| T2 | 解码拆 core / 后端两层；后端按 D1 走 DX12（Vulkan 分支复用 `ntc_vk.*`） | `ntc_decode.*`、`ntc_vk.*` | Phase 1（兼 Phase 4 铺垫） |
| T3 | `UNTCTextureSet`（L0）UAsset + BulkData | Spec §7.1 | Phase 1 |
| T4 | `UNTCMaterialBinding`（L1）`EnsureDecoded` → MID 参数 | Spec §7.2 + 本文 §5.1 / §5.5 | Phase 1 |
| T5 | Cook 剥离源贴图（按引用，不按扩展名） | §5.6 | Phase 3 |

T1 可在无 UE 引擎的机器上先以独立静态库形态验证编译（只依赖 libntc + std），是唯一「不装 UE 也能推进」的一环。

---

## 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| v1 | 2026-11-01 | 首稿：逐文件复用判定、删除清单、行为契约迁移、5 项移植任务 |
