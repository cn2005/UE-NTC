# v1 On-Load 在 UE 5.8 大范围 Virtual Texture 场景中的四组对照实测与结论

> 日期：2026-11-24  
> 环境：UE 5.8.4 源码构建（Win64 Shipping，Oodle Kraken level 4）、AMD Ryzen 7 9800X3D、NVIDIA GPU（DXGI Local VRAM Budget 31,419 MB）、LibNTC `v0.10.1-beta`  
> 测试场景：官方 Fab 大场景 `DerelictCorridor`（898 资产、3,775 外置 Actor、313 张 `Texture2D`，其中 **311 张启用 Virtual Texture Streaming，占 99.4% / 像素面积 97.9%**，仅 2 张非 VT）

---

## 1. 实验目的与判据

验证在 **纯插件、不改引擎源码的 v1 On-Load 模式** 下，NTC 作用于 UE5 大范围使用 Virtual Texture（VT）的现代场景是否仍具备生产价值。

**预设判据**：若在保留 VT 的混合接入（组 B）或关闭 VT 的全量接入（组 D）中，相对于官方原版带 VT 场景（组 A）综合收益微弱或出现明显负提升，则**否定 On-Load 纯插件路线在 UE5 VT 场景中的实用价值**，作为立项推进 v2 On-Sample（改引擎源码）的实证依据。

---

## 2. 2×2 控制变量实验设计

由于开启 VT 会同时改变磁盘压缩形态、流送方式与着色器采样器类型，仅做「原版 vs 全 NTC」会混淆 VT 与 NTC 两个变量。因此拆分为 4 组独立构建的 Win64 Shipping 包：

| 组别 | 代号 | Virtual Texture | NTC On-Load | 对比意义 |
| :--- | :--- | :--- | :--- | :--- |
| **A** | `A_Std_VT` | 保留（311 张 VT） | 无 | 官方原版生产基线 |
| **B** | `B_Hybrid_VT_NTC` | 保留（311 张 VT） | 仅 2 张非 VT 贴图 | **A vs B**：不改 VT 架构下，现插件直接接入的增量效果 |
| **C** | `C_Std_NoVT` | 全部关闭（0 VT） | 无 | **A vs C**：剥离 VT 变量后的纯 BCn 对照基线 |
| **D** | `D_Full_NTC` | 全部关闭（0 VT） | 全部转 NTC（124 套） | **C vs D**：纯 NTC vs 纯 BCn；**A vs D**：端到端替代方案对比 |

**统一运行时测量协议**（4 个独立 Shipping 进程，消除跨关残留碎片与缓存污染）：  
启动默认进入空过渡关 `L_Empty` → 按 `[W]` 预暖独立 DX12 设备 → 按 `[G]` 强制 GC 归零基线 → 按 `[1]` 加载目标场景，由跨关存活的 `UNTCBenchmarkGameInstance` 采集端到端切关耗时、帧级进程物理内存（`FPlatformMemory::GetStats`）与本地显存（DXGI `IDXGIAdapter3::QueryVideoMemoryInfo`），稳态 2 秒后自动落盘 CSV。

---

## 3. 实测数据汇总

### 3.1 包体比对（Win64 Shipping，Oodle Kraken 压缩）

| 组别 | 压缩 `.pak` | `libntc.dll` | **净内容体积（`.pak` + 运行库）** | 相对 A (`Std_VT`) | 相对 C (`Std_NoVT`) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| **A (`A_Std_VT`)** | 751.34 MB | 0.00 MB | **751.34 MB** | 基线 | +5.1% |
| **B (`B_Hybrid_VT_NTC`)** | 755.72 MB | 6.67 MB | **762.38 MB** | **+11.04 MB (+1.5%，负提升)** | +6.6% |
| **C (`C_Std_NoVT`)** | 714.95 MB | 0.00 MB | **714.95 MB** | -36.39 MB (-4.8%) | 基线 |
| **D (`D_Full_NTC`)** | 311.09 MB | 6.67 MB | **317.75 MB** | **-433.59 MB (-57.7%)** | **-397.20 MB (-55.6%)** |

### 3.2 预暖后加载时间与瞬时硬件开销（Win64 Shipping 实测）

原始记录位于 `%LOCALAPPDATA%\NTC\Saved\NTCBenchmark\benchmark_results.csv`：

| 指标 | A (`Std_VT`) | B (`Hybrid_VT_NTC`) | C (`Std_NoVT`) | D (`Full_NTC`) | D 相对 A |
| :--- | ---: | ---: | ---: | ---: | ---: |
| **DX12 预暖耗时 (`WarmupMs`)** | 46.39 ms | 34.92 ms | 34.61 ms | 37.91 ms | — |
| **实际解码套数 / 贴图数** | 0 / 0 | 2 / 2 | 0 / 0 | 40 / 135 | — |
| **地图加载耗时 (`MapLoadMs`)** | 532.79 ms | 3,979.25 ms | 682.72 ms | 5,340.89 ms | **10.02×** |
| **首帧总耗时 (`FirstFrameTotalMs`)** | **733.63 ms** | **4,178.61 ms** | **898.03 ms** | **5,536.10 ms** | **7.55× (+4.80s)** |
| **其中 NTC 解码 / 上传耗时** | 0 / 0 ms | 3,246.12 / 4.28 ms | 0 / 0 ms | 4,395.73 / 141.01 ms | — |
| **RAM 基线 → 瞬时峰值 (Δ)** | 1,100 → **1,443 MB** (+343) | 1,033 → **1,595 MB** (+562) | 1,071 → **1,449 MB** (+378) | 1,055 → **2,977 MB** (**+1,922**) | **Δ 5.60×** |
| **RAM 稳态占用** | 1,440.9 MB | 1,594.8 MB | 1,442.0 MB | **2,499.2 MB** | **+1,058.3 MB** |
| **VRAM 基线 → 瞬时峰值 (Δ)** | 848 → **1,502 MB** (+653) | 842 → **1,564 MB** (+722) | 841 → **1,233 MB** (+392) | 842 → **2,655 MB** (**+1,813**) | **Δ 2.78×** |
| **VRAM 稳态占用** | 1,498.7 MB | 1,555.2 MB | 1,230.2 MB | **1,876.3 MB** | **+377.6 MB** |
| **VRAM 瞬时回落毛刺 (`Peak - Steady`)** | +2.8 MB | +8.3 MB | +2.7 MB | **+778.6 MB** | 独立 DX12 双设备尖峰 |

---

## 4. 关键现象分析

1. **组 B（保留 VT + 非 VT 转 NTC）全面负提升**
   - 场景 99.4% 的贴图均为 VT，v1 On-Load 只能处理剩余 2 张单通道非 VT 贴图（Mask/Height）。
   - 单通道贴图原 BC4 + Oodle Kraken 体积很小；按 5.0 bpp 压成高熵 `.ntc` 后反而膨胀，叠加 `libntc.dll`（6.67 MB）总包体净增 **+11.04 MB**。
   - 仅解码 2 张图就因 LibNTC 首次创建 Compute Pipeline / PSO 吃掉 **3,246 ms**，使切关时间从 0.73s 恶化至 4.18s（5.70×）。

2. **组 D（全关 VT + 全量 NTC）的极端权衡**
   - **唯一优势在包体**：净内容体积从 751.34 MB 压到 **317.75 MB（省 433.59 MB，-57.7%）**。
   - **加载时间不可接受**：即使已预暖 DX12 设备，出生点触发的 40 套（135 张）贴图同步解码仍造成 **5.54 秒**卡顿（7.55×），且场景内剩余 84 套贴图在玩家漫游触发时还会继续产生额外卡顿。
   - **瞬时硬件尖峰剧烈**：
     - 独立 DX12 解码设备 + UE 主设备并存导致 **+778.6 MB 的 VRAM 瞬时毛刺**（峰值 2,655 MB vs 稳态 1,876 MB），总 VRAM 增量是原版 A 的 **2.78×**、纯 BCn C 的 **4.63×**；
     - 进程 RAM 增量高达 **+1,922 MB**（原版 A 的 **5.60×**），稳态仍多占 **+1.06 GB**（On-Load 生成的 `Transient UTexture2D` 全 Mip 链常驻，丧失引擎流送卸载能力）。

3. **A vs C（纯 VT vs 纯 BCn）的意外副产品**
   - 磁盘包体上，关闭 VT 后 `.pak` 反而小了 36.39 MB（-4.8%），这是因为 VT 瓦片边界填充（Tile Border Padding）与页表结构本身有额外存储开销。
   - 但 VT 换来了极快的加载（0.73s）与平缓的瞬时显存曲线（毛刺仅 2.8 MB），且随着大场景贴图继续增多，VT 的固定 Physical Pool 上限优势会越来越大。

---

## 5. 实验过程中踩到的工程坑（均已验证与记录）

1. **OFPA / World Partition 地图复制陷阱**：`EditorAssetLibrary.duplicate_asset` 只复制 `.umap` 空壳，不复制 `__ExternalActors__/` 下的 3,775 个外置 Actor；且 `save_map` 另存副本后若立即调用 `save_dirty_packages`，会把内存中脏掉的原地图外置 Actor 一起回写。正确做法是内存中修改 → `save_map` 另存 → 立即 `new_blank_map` 丢弃脏内存。
2. **35 个 `PackedLevelActor` 蓝图硬引用泄漏**：跨目录复制 `DerelictCorridor_NoVT` 时，582 个 `ASY_*` 蓝图实例仍指向原目录蓝图模板，导致 `C_Std_NoVT` 初次打包时泄漏了 1,012 MB 原资产。最终通过冷备份 + 原路径依次纯净打包 A/B/C/D + 还原解决。
3. **引擎内置占位图误入 Cook 剥离**：`NTCBindFolder` 与 `NTCEditorModule::OnModifyCook` 最初未过滤 `/Engine/` 路径，把 `TilingNoise05` / `T_NoiseErosion` 标成 `NeverCook` 导致 Cook 报 38 条 missing error；现已增加 `/Game/` 专属护栏。
4. **LibNTC 16 通道硬上限**：复杂多层混合材质 `M_Walls`（22 纹理参数）中某组合达到 18 通道，被 CUDA 压缩护栏拒绝（`Channel count must be 1..16, got 18`），说明生产级大场景接入需要更细粒度的自动拆分策略。

---

## 6. 最终工程判决

**正式否定「v1 On-Load 纯插件模式」在 UE5 大范围使用 Virtual Texture 场景中的实用价值：**

- **保留 VT（组 B）**：包体负优化（+1.5%）、加载变慢 5.7×，毫无价值；
- **放弃 VT 换全量 NTC（组 D）**：虽可省 57.7% 包体（-433.6 MB），但以 **7.55× 加载卡顿、5.60× 瞬时 RAM 尖峰、2.78× 瞬时 VRAM 尖峰（含 +779 MB 双设备毛刺）及完全丧失 VT 流送能力**为代价，在主流 8–12 GB 显存游戏场景中不可接受。

**路线结论**：On-Load 仅适合「非 VT、贴图集中、包体极度敏感且可接受秒级加载黑屏」的特定小体量场景；若要让 NTC 在现代 UE5（广泛使用 VT / Nanite / Lumen）项目中真正成立，**必须推进 v2 On-Sample（修改引擎源码，在着色器/RHI 侧直接采样神经潜在表示，同时省包体与省显存）**。
