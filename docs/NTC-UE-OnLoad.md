# NTC On-Load 决策记录

> 日期：2026-11-17
> 范围：v1 On-Load 的产品形态（压缩对象、材质怎么接、Cook 做什么）
> 总规格仍是 [NTC-UE-Spec.md](./NTC-UE-Spec.md)。本文写明的条目视为已拍板；没写进来的 Spec §14 条目仍是建议，不因本文升格。

On-Load 省的是包体。解完是普通 BCn，着色器仍是标准采样，不省显存。

---

## 1. 这次拍板的

### 1.1 不新建材质类

不造 `NTCMaterial`，也不复制一份材质编辑器。

UE 的材质是着色器图，像素在单独的 `UTexture2D` 上。NTC 训练的是若干张图拼成的一套通道，不是材质资产本身。再做一个「交互和 Material 一样」的类，等于把着色模型、节点和实例重做一遍，并把模式焊进材质类。On-Sample 以后必须是并列消费者，不能从这种子类里长出来。

失效条件：只有在 On-Sample 需要专用着色器路径时才新增材质侧类型。那是 v2，而且不得继承 On-Load 绑定类来塞 MLP。

### 1.2 运行时用绑定，不改原材质

保留现有 `UMaterial` / Material Instance。On-Load 消费者是 `UNTCMaterialBinding`（Spec D2 的建议，此处采纳）：`Mode = OnLoad` 时 `EnsureDecoded`，把 BCn 写入 MID 参数。参数名可 remap，默认识 `BaseColor` / `Normal` / `Roughness` / `Metallic` / `AO` / `Emissive`，语义回退键仍按 [模块复用评估 §5.5](./NTC-UE-Module-Reuse.md)。

解码时机采纳 Spec D4：某一份 set 第一次 `EnsureDecoded` / `Apply` 时才解，结果进该 set 的 `DecodedTextures`。同一份 set 只解一次。没有 On-Load 绑定指到的 set 不解码。

失效条件：若以后实测 MID 填参盖不住材质里写死的纹理采样，再评估 MIC 或 Asset User Data。在那之前不并行做三套绑定。

### 1.3 压缩单位是贴图集，训练在编辑器里

`UNTCTextureSet` 显式记录：这一套源图、bpp、训练步数、语义映射、复用签名。编辑器里用 CUDA 训练。签名未变不重训。训练步长按 100 步切开，避免 Windows TDR。

预览发生在打包之前。Cook 不负责训练。

失效条件：没有 NVIDIA GPU / CUDA 的机器不能在编辑器里压新的 set，只能使用已经压好的 `.ntc`。这不是把训练挪进 Cook 的理由。

### 1.4 Cook 只剥离已经存在的 set 的源贴图

打包选项是 `bStripSourceTexturesWhenCooking`。它只丢掉「已标成 NTC、并且被引用到」的源贴图，包里留下 TextureSet 和 `.ntc`。

不做的两件事：

- 打包时把工程里所有材质拿去训练。训练是 CUDA 迭代，打包机将被要求有 NVIDIA GPU，一次打包从拷贝资源变成全工程重训，bpp / 步数 / 分套也没有地方配。
- 按扩展名全局丢图片。Godot 0.1.1 的 `ntc_strip_sources` 会把 UI 贴图一起删掉，UE 侧禁止照抄。

内容浏览器里对文件夹右键，「为文件夹建立 NTC 绑定」。包含子文件夹。认 `BaseColor` / `Normal` / `Roughness` / `Metallic` / `AO` / `Emissive`。贴图组合相同的材质共用一份已有贴图集，没有才新建，并排成一队训练。原材质不改。这是编辑器里的批量建资产，不是 Cook 上的全局开关。

---

## 2. 沿用、本文不重新打开

这些在 Spec / 复用评估里已经写死，On-Load 继续遵守：

| 条目 | 内容 |
| --- | --- |
| 接触面 | v1 只在插件内。不改 BasePass、材质编译器、全局 shader 模板（Spec G7 / D5） |
| 收益 | 省包体，不省显存 |
| 模式 | v1 只执行 `None` / `OnLoad`。`OnSample` / `Mixed` 不在 On-Load 绑定里实现 |
| 图形提交 | 插件自建设备。上传 latent → 权重 → 解压 → 块压缩 → readback，再交回 `UTexture2D`。barrier 顺序不能为了换 API 而改 |
| 平台 | Windows x86_64 + NVIDIA。编辑器压缩另需 CUDA |
| 失败 | 初始化失败不崩编辑器；后续 API 报错，日志走 `LogNTC` |

---

## 3. 决策状态

v1 相关的 D1–D6 已全部拍板并写入 [NTC-UE-Spec.md v0.3](./NTC-UE-Spec.md)：

| Spec | 问题 | 结论 |
| --- | --- | --- |
| D1 | On-Load 用 DX12 还是 Vulkan | **已拍板：DX12 独立设备 A1**（2026-11-20） |
| D3 | `.ntc` 放文件还是 BulkData | **已拍板：`FByteBulkData` 内嵌在 `UNTCTextureSet`**（2026-11-20） |
| D5 | v1 是否改引擎源码 | **已拍板：否，纯插件闭环**（2026-11-20） |
| D6 | v1 选中 OnSample / Mixed 的行为 | **已拍板：打 `LogNTC` 错误并拒绝 `EnsureDecoded` / `Apply`**（2026-11-20） |
| D7 / D8 | On-Sample 放哪、硬件不够时降到哪 | 仍待定，v2 实施前 ADR 拍板 |

---

## 修订记录

| 版本 | 日期 | 说明 |
| --- | --- | --- |
| v1 | 2026-11-17 | 记录 On-Load 产品形态：不新建材质类、绑定 + 首次 Apply、编辑器训练贴图集、Cook 只剥离已有 set 的源贴图 |
| v1.1 | 2026-11-18 | 文件夹命令：子目录里的材质批量建绑定，同一组贴图只建一份贴图集 |
| v1.2 | 2026-11-20 | 同步 Spec v0.3：D1 / D3 / D5 / D6 正式拍板 |
