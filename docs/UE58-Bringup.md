# UE 5.8 源码构建 bring-up 记录（Win64 Editor）

本文件记录把 `EpicGames/UnrealEngine` 的 `5.8.4-release` 源码从零落到本地、装依赖、
生成工程、编译 `UnrealEditor Win64 Development` 的**实测事实**与踩过的坑。目的只有一个：
下次重装 / 换机 / 换盘时不用再试错一遍。

Arg 约定：本文所有数字都是本机实测（16 逻辑核 / 31.1 GB RAM / VS 2026），不是官方文档值。

---

## 1. 源码获取

| 项 | 值 |
|---|---|
| 仓库 | `EpicGames/UnrealEngine`（私有，匿名访问 401/404） |
| tag | `5.8.4-release` |
| tag 对象 | `82f8143183f2244176f775ad5a13e8a0224c8f81` |
| tag 指向的 commit | `f45729c0b6f097038e72b52d366a62baeca3275b`（2026-10-20） |
| 检出结果 | 224,010 文件 / 3.33 GB；`.git` objects 0.56 GB |
| 版本标识 | `Engine/Build/Build.version` → 5 / 8 / 4，`BranchName=UE5`，`CompatibleChangelist=55116800` |

**必须钉 tag 的 peeled commit**：`git describe` 拿到的 tag 对象不等于 commit，直接
checkout tag 名会得到 detached HEAD + 提示；用上面那个 commit SHA 才确定。

### 1.1 SSH 被重置的根因（关键）

现象：`git fetch` 跑几十 MB 就 `Connection reset by peer`、`remote did not send all necessary objects`。

根因：SSH 默认给交互/批量流量打 DSCP 标记，中间盒丢弃带该标记的包，链路被判死。
修复是**关掉 IPQoS**，并且**强制走 443 + 关压缩**（压缩会让大流量更容易被中间盒掐）：

```powershell
$env:GIT_SSH_COMMAND = "ssh -o IPQoS=none -p 443 -o Compression=no -o ServerAliveInterval=10 -o ServerAliveCountMax=30"
```

`ssh -T git@github.com` 先验证身份（本机专用 key：`C:\Users\cn133\.ssh\id_ed25519_github_ue58`）。
另外先 `git config --global core.longpaths true`——UE 的路径会超 260 字符。

### 1.2 不要尝试的路线

- **按 blob SHA 显式 fetch**：GitHub 不支持任意 SHA 的 want，只会得到 `fatal: bad revision`。
- **bulk tag ref**：一个 ref 只回一个对象，抓不全。
- **`git clone`**：失败会把整个目录删掉，重下成本极高。改用 `git init` + 反复 `git fetch`（可续）。

---

## 2. 依赖（Setup.bat / GitDependencies.exe）

```powershell
cd <repo>
.\Setup.bat
```

清单：`Engine/Build/Commit.gitdeps.xml`（35.2 MB）。
`BaseUrl="https://cdn.unrealengine.com/dependencies"`，主依赖集 `UnrealEngine-54461144`。

**规模**：`<Files>` 134,157 条、`<Blobs>` 87,743 条，首跑实下 134,157 文件 / 31,104.9 MiB。

### 2.1 下载会静默断流

首跑在 86%（26,762.1 MiB）崩于：

```
Error while copying content to a stream
Received an unexpected EOF or 0 bytes from the transport stream
```

单连接实测只有 **55–96 KB/s**，且长时间无数据后连接被掐。**不要指望它自己重试成功**。
支持断点续传：重跑 `Setup.bat` 会跳过已完成的，只剩缺件。

### 2.2 只装 Win64 编辑器所需

与 Win64 编辑器无关的可以排除（Linux CEF、EOS 工具安装器等）：

```powershell
.\Engine\Binaries\DotNET\GitDependencies\win-x64\GitDependencies.exe --root=<repo> --dry-run --exclude=Linux
```

`--dry-run` 用于确认还缺哪几个，不要盲下全部。

### 2.3 手动补包的三个硬事实

1. **`PackHash` 是「解压后数据流」的 SHA1**，不是磁盘上 `.gz` 的哈希。
   见 `Engine/Source/Programs/GitDependencies/Program.cs`（约 1324 / 1333 / 1339-1341 行）。
   校验必须 `GZipStream` 解压后再算 SHA1，否则会把好包判成坏包并反复重下。
2. **缓存落盘路径**由 `DependencyPackInfo.GetCacheFileName()`（`Program.cs:70`）决定：
   `<repo>/.git/ue-gitdeps/<PackHash 前两位>/<PackHash>`，**无扩展名**。
   放错层级会让 GitDependencies 在 `0/2` 空转（0 reads / 0 writes），看起来像没生效。
3. **pack 的 `RemotePath` 不等于当前依赖集**。同一个 CDN 上，不同 pack 属于不同的
   `UnrealEngine-<changelist>` 目录，用错目录会 403：

| 内容 | PackHash | CompressedSize | 解压 Size | RemotePath |
|---|---|---|---|---|
| `libcef.so`（Linux CEF） | `be3904f2b2304ae7a993e7d7e0ca4bb93d4555e9` | 450,939,104 | 1,942,220,640 | `UnrealEngine-58738594` |
| EOS 安装器 | `670c0bdade978bef2151f440102aeb04629a466c` | 303,358,986 | 304,445,888 | `UnrealEngine-54270242` |

URL 形如 `https://cdn.unrealengine.com/dependencies/<RemotePath>/<PackHash>`。
`<File Hash>` 与 `<Blob Hash>` 是同一套 SHA1，可以反查某个文件落在哪个 pack：

```powershell
# 从 xml 里查 61906537… 属于哪个 pack
Select-String -Path Engine\Build\Commit.gitdeps.xml -Pattern '61906537' -SimpleMatch
```

### 2.4 分段并发下载器（实测提速 44 倍）

单连接 55–96 KB/s 完全不可用，改成**区间分段 + 段级续传 + 事件监督**：

- 每段用 `HttpWebRequest.AddRange(start+have, end)`，**必须校验 `StatusCode==206`**，
  否则说明服务器没按区间回，继续写就是脏数据。
- 落盘用 `FileStream` Append（下次起点 = 本地已有长度），所以**断掉不丢字节**。
- `ReadWriteTimeout` 45s；父进程每 15s 轮询段文件大小，**150s 无增长**判定卡死，
  `taskkill /PID /T /F` 后重启该段（`MaxRelaunch=400`）。
- 16 段按序 `CopyTo` 拼接 → `GZipStream` 解压 → SHA1 == PackHash 才算成功。

实测：450.9 MB 的包 **2 分 48 秒**下完（≈2,400 KB/s，约 44 倍），303 MB 的包 93 秒。

`curl -C -` 做不到这件事：`-C -` 和 `-r` 语义冲突，无法真正追加到指定长度；
必须自己算 `AddRange(start+have, end)` 并用 Append 打开文件。

---

## 3. 工程文件与工具链

```powershell
cd <repo>
.\GenerateProjectFiles.bat          # → UE5.slnx + UnrealBuildTool.dll，约 10.5s
```

本机工具链（实测被 UBT 选中的那一套）：

| 组件 | 版本 |
|---|---|
| Visual Studio | 2026 Community 18.6.11828.311 |
| MSVC toolchain | 14.44.35207（另有 14.29.30133 / 14.38.33130 / 14.51.36231） |
| Windows SDK | 10.0.22621.0（另有 10.0.26100.0） |
| ISPC | 1.24.0（`Engine/Source/ThirdParty/Intel/ISPC/bin/Windows/ispc.exe`） |
| XGE（Incredibuild 兼容执行器） | 未激活 → 走 standalone |

UBT 已内置 `WindowsCompiler.VisualStudio2026`，不需要改代码适配 VS 2026。

---

## 4. 编译

```powershell
cd <repo>
.\Engine\Build\BatchFiles\Build.bat UnrealEditor Win64 Development -WaitMutex
```

`UnrealEditor` 目标全量 **9,023 个动作**。并行度由物理核数（8）决定，但**会被内存限制**：
UBT 按每动作 1.5 GB 估算，可用内存不足时自动降到 6 路甚至更低。RAM 紧张时表现为
`limiting max parallel actions to N`，这时不要硬提 `-j`，否则会 OOM 或 `LNK1102`。

### 4.1 磁盘是真正的瓶颈

编译产物在 `Engine/Intermediate` 与 `Engine/Binaries/Win64`，实测合计 ~50 GB 时进度只到
5,138/9,023；**完整树最终 205.73 GB / 430,239 文件**。E 盘（1863 GB）在 9 GB 余量时
必然失败，表现为：

```
fatal error C1085: 无法写入编译器生成的文件: ….obj: No space left on device
ERROR opening file …\Trace.uba for write (There is not enough space on the disk.)
```

结论：**UE 源码树必须放在有 ≥250 GB 空闲的盘上编译**。本机做法是整树搬到 C 盘
（1295 GB 空闲）再编，编完清缓存后搬回 E 盘。

### 4.2 搬树

```powershell
robocopy 'E:\work\UnrealEngine' 'C:\work\UnrealEngine' /E /MOVE /MT:16 /R:2 /W:5 /NFL /NDL /NP
```

实测 205.73 GB / 430,239 文件 **11 分 01 秒**（≈334 MB/s），`FAILED 0`。
`/MOVE` 是边拷边删，所以源盘空间会同步释放，但**中途别断电**——那会留下半棵树。

**注意：换路径后 UBT 会重建 makefile**（`Creating makefile for UnrealEditor (UnrealBuildTool assembly is newer)`），
中间产物全部失效 → **从 1/9023 全量重编**。搬家前不要指望"增量续编"。

### 4.3 崩了怎么续

UBT 是增量的：中断后重跑同一条 `Build.bat`，已完成的动作会跳过。
所以「磁盘满 / 断电 / 手动停」都不必从头来，只要**别删 Intermediate**。

---

## 5. 状态（已完成）

- [x] 源码 + 依赖就位（Linux CEF 的 `libcef.so` 与 Win64 编辑器无关，未解包）
- [x] `GenerateProjectFiles.bat` 成功
- [x] 编译成功：`UnrealEditor.exe` 已产出，冒烟测试打印 `Engine Version: 5.8.4-0+UE5`
- [x] 缓存清完，树从 273.64 GB 压到 90.07 GB，已搬回 `E:\work\UnrealEngine`

## 6. 内存 / 页面文件坑（实测）

全量编译在 **4,880/9,023** 处被 XGE 中止（`OtherCompilationError`）：

```
c1xx: error C3859: 未能创建 PCH 的虚拟内存
c1xx: note: 系统返回代码 1455: 页面文件太小，无法完成操作。
c1xx: fatal error C1076: 编译器限制: 达到内部堆限制
```

成因：16 逻辑核 × 每动作 ~1.5 GB，叠加浏览器/网盘占用，PCH 分配撞上页面文件上限。
**不是代码问题，也不是缺依赖**。处理办法是降并发重跑：

```powershell
.\Engine\Build\BatchFiles\Build.bat UnrealEditor Win64 Development -WaitMutex -j4
```

**`-j 4`（带空格）一定失败**：`Build.bat` 把 `4` 当位置参数（Configuration），报
`UnrealEditor does not support the Test configuration`。必须写紧凑形式 `-j4`。

`-j4` 增量重跑只做剩下的 4,144 个动作（绝大多数是各模块的 Link/.lib，加 1 个重编 TU），
**3 分 45 秒**收尾，`Result: Succeeded`。

## 7. 清缓存与搬回 E（实测数据）

| 项 | 体积 |
|---|---|
| 编译完成后整树 | 273.64 GB / 443,581 文件 |
| `*.pdb`（仅调试符号） | 132.22 GB / 2,924 文件 |
| 所有 `Intermediate`（853 个目录，obj/中间件） | 51.35 GB / 74,945 文件 |
| **清完后整树** | **90.07 GB / 365,714 文件** |

- 删 `.pdb` 24.3s、删 `Intermediate` 75.6s。**运行编辑器不需要这两类**，代价只是丢调试符号。
- 搬回：`robocopy C:\work\UnrealEngine E:\work\UnrealEngine /E /MOVE /MT:16`
  → 90.07 GB **4 分 27 秒**（≈361 MB/s），`FAILED 0`。
- 搬回后冒烟测试（`-nullrhi -unattended -ExecCmds=Quit -log`）通过：

```
LogInit: Display: Running engine for game: ue58-smoke
LogInit: Engine Version: 5.8.4-0+UE5
```

**注意**：删掉 `Intermediate` 等价于 clean，下次编译是**全量 9,023 动作**；需要保留增量能力
就别删 `Intermediate`。

## 8. 补充踩坑：带界面启动缺 `ShaderCompileWorker.exe`

- 现象：仅编 `UnrealEditor` 时，`-nullrhi` 无头冒烟可通过；首次带图形界面启动 `UnrealEditor.exe` 会弹窗报错：`无法启动 ShaderCompileWorker.exe - 需要编译 ShaderCompileWorker`。
- 处理：单独编译 `ShaderCompileWorker`（独立小目标，284 个动作，不触发编辑器本体重编）：

```powershell
.\Engine\Build\BatchFiles\Build.bat ShaderCompileWorker Win64 Development -WaitMutex -j4
```

- 实测耗时：**137.83 秒**，`Result: Succeeded`，产出 `Engine/Binaries/Win64/ShaderCompileWorker.exe`（并自动复制 `XGEControlWorker.exe`）。

## 9. 待办（与 Win64 编辑器无关，可延后）

- 需要 Linux CEF 时：重下 `be3904f2…`（450.9 MB，约 3 分钟）→ 放 `.git/ue-gitdeps/be/`
  → 跑 `GitDependencies.exe`。
- 抹掉 `.pdb` 后若要再调试引擎：需要重新 link 生成符号；若 `Intermediate` 也已删除，
  则必须先全量重编。
