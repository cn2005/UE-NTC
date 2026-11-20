# reference/ — 旧实现的引擎无关部分（移植输入）

这里是 Godot 0.1.1（`59c6a0b`）原生源码里**与引擎无关、可直接复用到 UE**的部分。
**它们不是 UE 构建输入**：没有 `.Build.cs`、没有 UE 类型、没有编译验证，只作为 T1/T2 的移植底稿。

| 文件 | 等级 | 依赖 | 进 UE 的去向 |
| --- | --- | --- | --- |
| [ntc_compress.h](./godot-onload-0.1.1/ntc_compress.h) / [.cpp](./godot-onload-0.1.1/ntc_compress.cpp) | A（直接复用） | `libntc/ntc.h` + std | `Plugins/NTC/Source/NTC/Private/Core/`（Phase 2） |
| [ntc_decode.h](./godot-onload-0.1.1/ntc_decode.h) / [.cpp](./godot-onload-0.1.1/ntc_decode.cpp) | B（移植复用） | LibNTC + Vulkan + 2 处 `godot::` 边界 | `Core/` + 图形后端（Phase 1，DX12 重写提交层） |
| [ntc_vk.h](./godot-onload-0.1.1/ntc_vk.h) / [.cpp](./godot-onload-0.1.1/ntc_vk.cpp) | A（Vulkan 后端） | `vulkan-1.dll` + std | 仅当 On-Load 走 Vulkan；DX12 时作参考（Phase 1 / 4） |

判定依据、移植清单与必须继承的行为契约见
[docs/NTC-UE-Module-Reuse.md](../docs/NTC-UE-Module-Reuse.md)。

## 规则

1. **保持逐字节原样**：不加注释、不改 include、不重排。可以
   `git diff 59c6a0b -- reference/godot-onload-0.1.1/ntc_compress.cpp` 对拍（应是空 diff）。
2. **移植 = 复制，不是就地改**：复制到 `Plugins/NTC/Source/NTC/Private/` 后在那里改 UE 类型；
   `reference/` 只留「旧版本长什么样」。
3. **不要在这里新增文件**。新写的 UE 代码进 `Plugins/`；这里只放从旧仓库抢救出来的东西。
4. 其余 Godot 侧文件（`ntc_material` / `ntc_texture_set` / `ntc_runtime` / `register_types`）已删除，
   需要时可从 Git 历史取回：`git show 59c6a0b:src/ntc_material.cpp`。
