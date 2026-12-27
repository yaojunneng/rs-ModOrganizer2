# 阶段 2：重编 MO2 2.5.2 并把 Rust 后端接进去（实测记录）

> 目标：「重编 MO2 并接入 Rust 后端」「开发成一个真实可用的应用，并且速度要更快」。
> 本节记录本阶段的构建结果、正确性证据与性能数字（更新至 2026-12-26 晚）。

## 做成了什么

1. **在本机从头重建了 MO2 2.5.2**（源码来自工作区 `modorganizer-2.5.2`，改动副本在 `mo2-mod\`，工作区当前提交 `040345b`，本轮验证过的改动已同步到工作区，见下方 git status）：
   - Qt 6.7.1（aqt/阿里云镜像装到 `E:\Modding\_deps\qt-6.7.1`，含 WebEngine/WebSockets/Positioning/WebChannel/SerialPort/ImageFormats）
   - 用官方 `mob v2.5.2`（自己用 Ninja 编的）拉第三方 prebuilt（boost 1.85 / openssl 3.3 / python 3.12.3 / PyQt6 6.7.1 / sip 6.8.6 / lz4 / libloot / libbsarch / 7z 24.05 / zlib / gtest / spdlog / fmt / DirectXTex / explorer++ 等）
   - 依赖仓库（cmake_common、uibase、githubpp、bsatk、esptk、archive、lootcli、game_gamebryo、usvfs）全部钉到 **2024-08-05 之前**的 master 提交（对应 MO2 2.5.2 发布期，避免用 2026 master 的新 cmake 体系不兼容）
   - 用 CMake 4.5 的 **Visual Studio 18 2026** 生成器 + MSBuild（VS18 Insiders，平台工具集 v145）逐个 `cmake --build --target INSTALL`（mob 自己硬编码找 `.sln`，而 CMake 4.5+VS18 生成 `.slnx`，所以用 `dep_build.ps1` 统一驱动）
   - 额外补丁：7z nmake 需 `CL=/wd4865`；usvfs 的 `src/shared/formatters.h` 指针 formatter 与 MSVC 14.52 STL 新增的字符指针 formatter 冲突，加了 `char*/const char*/wchar_t*` 排除约束。
   - 构建产物：`E:\Modding\projects\mo2-rust-rebuild\mo2\install\bin\` —— 完整可运行的便携版 MO2 2.5.2：`ModOrganizer.exe`（含 Rust 后端集成）、`uibase.dll`、`helper.exe`、`nxmhandler.exe`、`usvfs_x64/x86.dll`、`usvfs_proxy_*`、Qt6 全家桶（`dlls\` + `platforms\` + `styles\`）、`plugins\game_skyrimse.dll`、`plugins\plugin_python\`、`loot\lootcli.exe`、`mo2core.dll`（Rust）。

2. **Rust 后端集成（改动均在 `mo2-mod` 副本里）**：
   - `directoryrefresher.cpp`：`refresh()` 优先走 `refreshLooseFilesWithRust()`；`mo2core.dll` 位于 exe 同目录则自动加载（`LoadLibraryW` + `mo2core_scan_manifest_binary` / `mo2core_free_buffer` / `mo2core_version`）；环境变量 `MO2_RUST_REFRESHER=0` 可强制回退到原版 C++ 走法（同一份 exe 内 A/B 切换）。失败自动回退并记日志 `rust refresher: ...`。
   - 流程：C++ 用 active mods（含 Overwrite、排除 stealFiles 的未托管 mod）拼 manifest（`priority\tname\tpath`，junction 路径用 `GetFinalPathNameByHandleW` 解析成真实目录并静态缓存）→ 调 Rust 二进制接口拿到展示路径 + origin 索引表 → C++ 多线程建 `DirectoryEntry` 树（按父目录 FNV 哈希分片，同目录独占一个 worker；`m_FilesLookup` 用指向 `m_Files` 节点的 `wstring_view`；`createFileConcurrent` 写预分配 FileRegister 槽；延迟批量注册到 `FilesOrigin`；树建完后用位图递归 OR 重建每目录 `m_Origins`）→ 按原版逻辑处理 stealFiles 与 BSA（archiveParsing，bsatk）→ 对 BSA/steal 触碰过的条目定向 `sortOrigins()` → `m_lastFileCount` / 信号照旧。
   - 新增 C ABI：`mo2core_scan_manifest_binary(manifest, threads, &len)`（header+table+pool+blob 的紧凑二进制树，无文本格式化、无 M 冲突行）、`mo2core_free_buffer`；文本 ABI（`scan_manifest_text/file`）保留给 CLI/对照。
   - Rust 引擎优化：`NtQueryDirectoryFile` 批量遍历器（相对句柄递归，buffer 按 worker 复用）、分区并行 merge（8 分片、8 字节块混合哈希）、目录显示名首源快路径、ASCII 快路径小写、二进制序列化直接写预分配缓冲、merge 结果并行释放、worker 与刷新线程 `THREAD_PRIORITY_ABOVE_NORMAL`、线程 `max(refresh_thread_count, hw*4/3 上限 16)`。

3. **测试实例**（在 `install\bin` 内，便携模式）：
   - `profiles\V3test\`：复制 V3 的 `modlist.txt / loadorder.txt / plugins.txt`
   - `mods\`：769 个 junction 只读指向 `E:\Maiden Journey V3\mods\*`；`overwrite` junction 指向 V3 overwrite
   - `ModOrganizer.ini`：`gameName=Skyrim Special Edition`、`gamePath=E:\SteamLibrary\steamapps\common\Skyrim Special Edition`、`selected_profile=V3test`、`archive_parsing_experimental=true`、`log_level=0`
   - 直接运行 `E:\Modding\projects\mo2-rust-rebuild\mo2\install\bin\ModOrganizer.exe` 即可；默认走 Rust（`mo2core.dll` 在位），`set MO2_RUST_REFRESHER=0` 走 C++ 原版。

## 正确性证据（真实 MO2 进程内）

- 全量模块级对照（harness，V3 数据 517 mods + Overwrite）：`bench\compare.py` 对 NT 遍历器 + 并行 merge 后的 Rust 输出与 C++ 基线 **IDENTICAL**（185,405 文件 / 518 mods，F/M/S 全同）。
- 真实 MO2 内（最新构建）：`DirectoryEntry::dump()` 导出两种模式的树（`MO2_REFRESH_DUMP` 环境变量触发）：
  `dump_rust_new3.txt` / `dump_cpp_new.txt` 各 185,408 行、**大小写无关差异 = 0 / 0**（文件集合与各文件主源全部相同）。
  仅大小写不同的行来自 C++ 原版多线程建树时谁先创建目录的竞态（确定性 Rust 输出按 manifest 优先级顺序定显示名）。
- 修复记录：本轮发现 Rust 路径原来缺少原版在 BSA/steal 之后的最终 `sortOrigins()`，导致 13 个同时有 loose 与 BSA 来源的文件主来源被 BSA 覆盖（dump 少 13 行）。现已通过 `FileEntry::m_SortPending` 标记 + `FileRegister::sortMarkedOrigins()` 只对需归一化的条目排序（保留性能且语义与原版一致），dump 恢复完全一致。
- 文件计数 185,408（Rust） vs 185,410（C++）：C++ `cleanStructure` 先建后删根 `meta.ini/readme.txt` 在 FileRegister 留 2 个空槽，Rust 在扫描阶段就 clean；Rust 总计 `refresher saw 240,956`（185,408 loose + 55,548 BSA） vs C++ 240,958，语义一致。
- 单测 `cargo test --release` 4/4 通过（含冲突状态、显示大小写、cleanStructure、manifest 解析）。

## 性能（最新实测，2026-12-26 晚）

**真实 MO2 进程内 `DirectoryRefresher::refresh()`**（同一 exe，`MO2_RUST_REFRESHER=0/1` 交替；空闲态第 2 次刷新由 `MO2_REFRESH_TEST_MS=3500` 触发）

4 轮交替（`final_0_*.log` / `final_1_*.log`）：

| 模式 | 第 1 次（启动后）刷新 | 第 2 次（空闲态）刷新 |
|---|---|---|
| C++ 原版 | 646 / 633 / 627 / 522 ms，中位 **630 ms** | 343 / 349 / 322 / 355 ms，中位 **346 ms** |
| Rust 后端 | 361 / 357 / 340 / 331 ms，中位 **348.5 ms** | 294 / 313 / 311 / 335 ms，中位 **312 ms** |

- **空闲态刷新 Rust 快约 34 ms（约 10%）**；此前 3 轮（C++ 中位 339 ms，Rust 中位 317 ms）结论一致，Rust 稳定快 8–10%。
- **启动后首轮刷新 Rust 中位 348.5 ms vs C++ 630 ms（快约 45%）**；本机交替测试中每一轮都是 Rust 首轮更快。
- 最新 Rust 空闲刷新分解（约 290–310 ms）：
  - scan / Rust 引擎 ~130–145 ms（walk ~74 + merge 串行 20 + merge 并行 16 + 序列化 9 + 中间结构并行释放 13–15 + sort/clean ~5）
  - tree / C++ 建树 ~90–95 ms（按父目录哈希 16 分片并发插入 ~74 + 位图重建目录来源与批量注册 ~20）
  - steal + BSA（bsatk，最多 16 线程）+ 定向 `sortOrigins` ~62–66 ms
- 独立引擎基准（`bench\run_bench.py`，本机当时负载 ~87%，V3 全量）：C++ t10 中位 547.9 ms → Rust t10 中位 282.7 ms（**1.94×**）；t8 2.51×；t1 3.46×。

**本轮优化过程（同一 exe，空闲态第 2 次刷新，本机高负载波动下）**

| 版本 | C++ 中位 | Rust 中位 | 说明 |
|---|---|---|---|
| 初版接入（文本 ABI，junction 路径） | 802 | 1704 | — |
| + 二进制 ABI + 树优化 + 解析真实路径 | 731 | 914 | — |
| + NT 遍历器 + 并行 merge | 726 | 737 | — |
| + 指针化/无锁/批量注册 + 16 线程 | 734 | 862 | — |
| 本轮起点（缓存 + trace 后） | ~366 | ~629 | 树构建仍串行、`mod/` 顶层目录单分片堵点 |
| **本轮最终（父目录分片 + 无锁建树 + 位图来源 + 并行释放 + 直接序列化）** | **346** | **312** | **Rust 快约 10%；首轮刷新快约 45%** |

**主要加速点**
1. 树构建按父目录 FNV 哈希分片（原按顶层目录分片，`mod/` 一个顶层目录占全部文件的 39%），同目录独占一个 worker 无锁竞争，16 分片（lines 152 → 74 ms）。
2. 主线程一次分发记录索引；`addFileFromRust` 跳过重复查找直接 `createFileConcurrent` 写入预分配槽。
3. Rust 二进制序列化直接写预分配缓冲区（去掉逐 u32 `extend` 与中间 table/pool/blob 拷贝，19 → 9 ms）。
4. 并行释放 merge 结果（185k 节点释放 41 → 13–15 ms）。
5. merge 分片哈希改 8 字节块混合（串行段 36 → 20 ms）、目录显示名快路径、目录来源位图递归 OR 重建并 `emplace_hint` 升序插入、`FilesOrigin::addFiles` 排序后 hint 插入。
6. BSA/steal 后定向 `sortOrigins()`（仅标记过的条目），修复 loose+BSA 重叠主来源语义。

## 尚未完成 / 下一步

- **端到端“更快”已达成（空闲刷新 +10%，首轮刷新 +45%）**；若还想扩大优势可继续做：① BSA 解析（~62 ms）与 Rust scan 重叠；② 清理 Rust merge 串行段剩余 ~20 ms；③ 二次启动的树缓存（需严格失效策略）；④ 把 C++ 建树 lines ~74 ms 进一步降（减少每文件 wstring/节点分配）。
- 未构建的插件：`basic_games`、各 `installer_*`、`preview_*`、`diagnose_basic`、`check_fnis`、`tool_*` 等（当前实例启动/刷新不需要；若要用 V3 的 RootBuilder/mo2_mcp 等 Python 插件，`plugin_python` 已构建到位）。
- 未改 V3 / V4 原实例（只读 junction 指向 V3；勿在 V3 正在运行时覆盖其文件）。V3 实例（`E:\Maiden Journey V3`）只在启动切模式对比时用到只读 mods 数据，未写入。
- 构建脚本与中间物全在 `E:\Modding\projects\mo2-rust-rebuild\`（`override.ini`、`dep_build.ps1`、`run_mo2_test.ps1`、`run_idle_refresh.ps1`、`idle_ab.ps1`、`final_*.log`、`trace_*.txt`、`dump_*.txt` 等，可复用/可回查）。
- 源码改动均已提交：`mo2-mod` 见 `d5b88e2` / `6c419dc`（tag `rust-backend-v1`）；`rust-mo2` 见 `5c21cf1` / `77a5ef7`；workspace 文档/脚本仓库已提交。
- 重新构建命令：
  - MO2：`powershell -NoProfile -ExecutionPolicy Bypass -File E:\Modding\projects\mo2-rust-rebuild\dep_build.ps1 -Dep modorganizer`
  - Rust：`cargo build --manifest-path "C:\Users\yaojunneng\Desktop\RUST MO2\rust-mo2\Cargo.toml" --release`，再把 `rust-mo2\target\release\mo2core.dll` 复制到 `install\bin\mo2core.dll`

## 阶段 3：启动速度优化（2026-12-27 凌晨）

目标更新为：继续优化 Rust 重写版 MO2 —— 启动速度、使用体验、虚拟文件系统、游戏启动速度，终极目标替代原版 MO2。

**改造前启动分解（同一测试实例 V3test，`MOApplication` 计时链）**
- 进程启动 → 主窗口 setup 完成约 **4.1 s**
  - `updateFromDisc` 约 0.39 s（778 个 mod 顺序 create，预取 27 ms）
  - `MOSplash` 构造 1.32 s：其中 `QSplashScreen::show()` **1.02 s**（最小 Qt 探针证明固定 ~1 s），`getSplashPath` 里 QImage 校验 ~0.30 s
  - `MainWindow` 构造 + show 约 2.1 s：其中 `registerAsNXMHandler` 同步拉起 nxmhandler.exe **391 ms**、`DownloadsTab` 构造里 `refreshList()` → `processEvents()` 约 **550 ms**、主窗口 show polish 约 0.8 s
- 空闲刷新 Rust 312 ms，内存工作集比 C++ 模式低约 110 MB（395 vs 510 MB）。

**本轮改动**
1. **启动图**：用带 `WA_TranslucentBackground` 的 `QLabel`（`Qt::SplashScreen` flags）替代 `QSplashScreen`。半透明效果保留（探针验证 QLabel+半透明 show 7 ms，`splash.png` alpha=1），`show()` 1020 → 15–25 ms；`getSplashPath` 不再用 QImage 预校验（只查存在），单次 QPixmap 解码。
2. **nxm 注册异步**：`NexusSettings::registerAsNXMHandler(false)`（启动路径）改用 `QProcess::startDetached` 后台执行，不再阻塞 UI；force 路径仍保留同步与错误对话框。391 → 4 ms。
3. **初始刷新错峰**：`refreshDirectoryStructure` 在 UI 尚未创建时（启动）先挂起，`MOApplication::run()` 在 splash 显示后调用 `startDeferredRefresh()` 再启动 `DirectoryRefresher::refresh`；避免 16 个 Rust worker 在 splash 解码/主窗口构建时抢堆（此前 splash pixmap 从 30 ms 被拖到 ~350 ms）。
4. **worker 优先级分级**：新增 ABI `mo2core_set_worker_priority(int)`；启动期（`m_Core.userInterface()==nullptr`）Rust workers 用 BELOW_NORMAL(-1)，空闲/用户刷新用 ABOVE_NORMAL(1)；刷新线程自身也只在使用中提优先级。
5. **延后下载列表刷新**：`DownloadsTab` 构造里的 `refreshList()` 改为 `QTimer::singleShot(0)` 在事件循环启动后执行，不再把 `processEvents()` 的 ~550 ms 算进 MainWindow 构造。
6. 加了 debug 级启动分段日志（默认 info 级别不输出）：`splash timing`、`MainWindow ctor ...`、`showEvent ...`、`window show timing`、`updateFromDisc parts`、`refreshList timing`。

**优化后实测（2 轮交替）**
- 主窗口标题出现（PowerShell 100ms 轮询）：Rust **2.70 / 2.85 s**，C++ **2.58 / 2.71 s**（C++ 路径同样受益于上述非刷新优化）；改造前约 4.1 s → **约 -1.4 s（-34%）**。
- 空闲刷新：Rust 329 ms（机器波动 312–330），保持此前 +10% 水平。
- 仍在的启动大块：`updateFromDisc` create ~360 ms、MainWindow show polish ~0.8 s、MainWindow ctor UI ~0.35 s、splash 解码 ~0.2 s。

**版本管理**
- `C:\Users\yaojunneng\Desktop\RUST MO2` 已建 workspace 仓库（文档/脚本）；`rust-mo2` 已建独立仓库；`mo2-mod` 提交 `6c419dc`（启动优化）、`d5b88e2`（刷新优化）、tag `rust-backend-v1`。
- 便携包 `MO2-2.5.2-Rust-Portable.zip` 已用本轮新 exe/dll 重打（见 workspace 根目录）。

**下一步**
- 继续启动：并行化 `ModInfo::updateFromDisc` 的 778 个 mod 元数据读取；压缩 MainWindow show polish / UI 构建。
- 虚拟文件系统 / 游戏启动速度：分析 USVFS 映射构建与游戏进程启动耗时，尽量减薄 overlay 映射数量、优化启动参数与日志级别。
- 使用体验：补齐缺失插件（installer/preview/basic_games 等）与更广的正确性回归。

## 阶段 4：虚拟文件系统 / 游戏启动（2026-12-27 凌晨）

针对新目标的“虚拟文件系统 / 游戏启动速度”，先审计了启动链：`ProcessRunner::runBinary` → `OrganizerCore::beforeRun` → `fileMapping(profileName, ...)` → `UsvfsConnector::updateMapping`（向 usvfs 注册每个启用的 mod 目录、overwrite、本地存档和插件映射）→ `usvfsCreateProcessHooked`。

本轮改动（已提交 mo2-mod `c98987c`）：
1. **`fileMapping` 复用当前 profile**：游戏启动映射当前 profile 时直接用 `m_CurrentProfile->getActiveMods()`，不再每次启动都构造临时 `Profile` 重新读 `modlist.txt / plugins.txt`；只有映射其他 profile 时才构造。
2. **VFS 映射准备跳过进度框/processEvents**：`UsvfsConnector::updateMapping()` 原来每次启动都显示 `Preparing vfs` QProgressDialog 并每 10 个映射调用 `processEvents()`（V3test 约 515 个目录映射 → 约 50 次事件泵，且会重入启动期事件循环）。现在只有映射数 > 2048 时才显示进度框并泵事件，常规实例不再有这段开销；映射日志（`VFS mappings updated, linked X dirs and Y files in Zms`）保留用于后续实测。

验证状态：
- 编译通过；改动后正常启动路径复测仍正常（主窗口 setup ~1.69s；Rust 刷新 185,408 文件 334ms）。
- 未完成：用命令行 `run` 自动测量游戏启动/映射耗时的探针在测试实例里卡在模块加载阶段（两轮尝试日志都停在加载模块，未进入 refresh/映射），所以 **VFS 映射实际节省的毫秒数尚未实测**；需要在 UI 里实际启动一次游戏或用修好的 CLI 探针来测。下一步继续。

### 阶段 4 更新：CLI 探针修复 + VFS 映射实测与 USVFS 优化（2026-12-27 凌晨）

- **修复 CLI 死锁回归**：上一轮的“延迟初始刷新”原来只按 `m_UserInterface==nullptr` 判断，命令行命令（`run` 等）不经过 `MOApplication::run()` 的 splash，导致 `beforeRun`/`fileMapping` 永远等待 `directoryStructureReady`，且 `afterRun` 后的刷新也被延迟。现改为显式 `m_DeferRefreshForSplash` 标志（仅 GUI 首次启动在 `doOneRun` 设置），并在 `beforeRun` / `fileMapping` 入口按需 `startDeferredRefresh()`；CLI `run` 与 GUI 启动都正常（mo2-mod `c3dd9ef`）。
- **拿到真实 VFS 映射数据**：用 `ModOrganizer.exe -p V3test run C:\Windows\System32\whoami.exe` 走完整 `beforeRun -> fileMapping -> UsvfsConnector::updateMapping -> usvfsCreateProcessHooked` 链路，日志 `VFS mappings updated, linked 518 dirs and 2 files in 2702ms`（518 个 mod 目录、usvfs 递归展开约 20 万个文件/子目录）。
- **定位原因**：
  1. USVFS 红向树共享内存初始仅 4MB，V3 映射时按 4→8→16→32→64→128MB 连续扩容 5 次（`usvfs` 日志有 5 次 `ran out of memory ... will create another one`），每次都要把整棵树复制到新共享内存块；
  2. `usvfsVirtualLinkDirectoryStatic` 递归时对每个文件/子目录调用 `addFile/addDirectory`，每次都把完整目标路径从根重新分解、遍历一遍红向树；
  3. MO2 侧 `updateMapping` 每次启动都弹进度框并每 10 个映射 `processEvents`（上轮已跳过，映射数<2048 时）。
- **USVFS fork 优化**（mo2 build/usvfs 提交 `1a81c45`，补丁同步到 workspace `patches/usvfs/`）：
  - `hookcontext.cpp`：红向树初始共享内存 4MB→**128MB**，反向树 128KB→**1MB**（去掉全部扩容复制；未使用页面不会被实际提交）；
  - `tree_container.h`：新增 `addChildNode(parent, name, data, flags, overwrite)`，直接在已知父节点下插入/覆盖子节点；新增 `grow()` 供 bad_alloc 重试；
  - `usvfs.cpp`：重写递归静态目录链接，用 `addChildNode` 避免每文件从根遍历；仅顶层做 `assertPathExists`，`updateParameters` 只调一次；遇 `bad_alloc` 先 `grow()` 后重试本目录（最多 8 次），异常布局回退原 legacy 实现。
- **实测**：同一 CLI 探针（whoami，V3test）映射耗时 **2702ms → 1720ms（-982ms，-36%）**，usvfs 日志确认不再扩容；探针全链路 `EXIT=0`，总耗时 5.3s → 4.1s。GUI 正常启动复测无回归（主窗口 setup 1.67s，Rust 刷新 185,408 文件 323ms）。
- 说明：这是映射准备耗时；游戏内首帧/文件访问是否同步变快尚未实机验证（需要启动 Skyrim 实测）；USVFS 静态递归链接仍会枚举全部 mod 文件（语义要求），剩余 ~1.7s 主要是共享内存树节点分配/插入开销，后续可继续压（如批量预分配/精简节点数据）。

### 阶段 4 更新 2：VFS 映射 2702ms → 1541ms（2026-12-27 凌晨）

在对 first USVFS 优化分项计时（files 188,186 / dirs 11,921：quickFindFiles 枚举 727ms、文件节点插入 870ms、UTF-8 转换 30ms、目录插入 39ms）后继续优化：
1. `winapi.h/.cpp`：新增 `quickForEachFile()` 流式枚举（thread_local 复用 64KB NtQueryDirectoryFile 缓冲，直接回调 UTF-16 名称视图），替代 `quickFindFiles` 每次构造 `vector<FileResult>` + 每项 wstring；旧 `quickFindFiles` 的缓冲也从 1KB 提到 32KB。
2. `usvfs.cpp`：快速递归链接改用 `quickForEachFile`，回调里用自写 ASCII 快路径/`WideCharToMultiByte` 把文件名转 UTF-8，子目录名收集后再递归（避免重入共享缓冲）；文件链接目标用每目录复用的 `filePathBuf`。
3. `redirectiontree.h` + `tree_container.h`：新增轻量 `RedirectionDataView`（直接传 const char* 给共享内存 `RedirectionData`，省掉每文件的 `RedirectionDataLocal` 临时 std::string 拷贝）；`addChildNode` 改为单次红黑树 emplace（原来 `node()` 查找 + `set()` 二次查找），异常时擦除占位节点再抛。
4. 移除临时 UFS 分项计时日志，避免每次插入额外 QPC 开销。

**实测（同一 `run vfstest/whoami` CLI 探针，V3test 518 目录）**：
- 映射准备：**2702ms → 1541ms（-1161ms，-43%）**；中间步骤：1720（初始 128MB + 直接插子节点）→ 1608（32KB 缓冲 + 单次查找 + DataView）→ 1541–1559（流式枚举 + 快速转换）。
- **虚拟文件重定向语义验证**：编译 `vfstest.exe`（尝试打开物理 Data 不存在的 `Data\scripts\critterspawn.pex` 并记录前 16 字节），通过 `ModOrganizer.exe -p V3test run vfstest.exe` 走真实 VFS 启动：`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`，与 mod 源文件 `E:\Maiden Journey V3\mods\优化-动物脚本优化-CritterMaster\scripts\CritterSpawn.pex` 前 16 字节逐字节一致，说明快速建树后的目录/文件重定向与大小写不敏感查找仍正确。
- GUI 启动回归正常（2.5s 主窗口 setup，Rust 刷新 185,408 文件 ~320–334ms）。
- 代码提交：usvfs `1a81c45`（第一轮）→ `f60e826`（本轮）；补丁同步在 workspace `patches/usvfs/`。便携 zip 已再次重打包含最新 `usvfs_x64.dll`。
- 仍剩 ~1.54s：188k 文件节点在共享内存 boost multi_index 红黑树中的插入/分配约 800ms（每节点仍有 name 双份字符串、shared_ptr 控制块、多份 shared 分配），枚举（含 12k 目录打开 + NtQuery）约 600ms。下一步可做相对句柄遍历、节点内嵌名字/减少分配或并行分片建树。

### 阶段 4 更新 3：相对句柄遍历，VFS 映射 1541ms → 1289ms（2026-12-27 凌晨）

- 枚举仍占约 600ms，主要因为对 11,921 个子目录逐个 `CreateFileW(完整长路径)`（每次都从根做路径解析）。
- 本轮改动（USVFS 仓库最新提交，补丁同步到 workspace `patches/usvfs/`）：
  - `winapi.h/.cpp` 新增 `openDirectoryForEnumeration()`（每 mod 根目录只开一次句柄）、`openRelativeDirectoryForEnumeration(parent, name, len)`（`NtOpenFile` + `RootDirectory=父句柄`，`FILE_GENERIC_READ`/`FILE_SHARE_VALID_FLAGS`/`SYNCHRONOUS_IO_NONALERT|OPEN_FOR_BACKUP_INTENT`，与 Rust 遍历器同参数）、`quickForEachFileInHandle(handle, ...)`（改为在已打开句柄上 64KB 流式枚举）；
  - `usvfs.cpp` 快速递归链接改为“句柄递归”：枚举完当前目录后，对收集到的子目录用相对句柄打开（子句柄用 `NtOpenFile` 一步定位，不再重复解析长路径），递归后 `CloseHandle`；根目录支持 `\\?\` 长路径前缀。
- **实测**：同一 whoami CLI 探针 VFS 映射 **1541ms → 1289ms**（又 -252ms；相对最初 2702ms 已 -1413ms，-52%），探针全链路 4.1s → 3.8s。
- **正确性复验**：`vfstest.exe`（打开物理不存在的 `Data\scripts\critterspawn.pex`）经 MO2 `run` 启动仍返回 `OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`，与 mod 源文件一致；映射日志 1302ms。
- 剩余 ~1.29s 中：共享内存树文件节点插入/分配约 800ms（188k 节点，每节点多次 shared 分配 + name 双份），NtQuery/句柄枚举约 400–450ms。下一步可继续精简节点分配（合并字符串/内嵌名字/批量预分配）或按子树并行插入。

### 阶段 4 更新 4：节点名只存一份，VFS 映射 1289ms → 1230ms（2026-12-27 凌晨）

- 共享内存红向树每个节点原来同时存 `m_Name`（StringT）和父节点 map key（StringT），等于每个文件/目录都多一次共享内存字符串分配+拷贝。
- 本轮改动（USVFS 仓库最新提交，补丁同步 workspace `patches/usvfs/`）：
  - `directory_tree.h`：`m_Name` 从 `StringT` 改为 `std::string_view`，指向父节点 map 里那条 key（共享内存节点式 map 的 key 地址稳定）；`name()/path()/removeFromTree` 等改为基于 view；`set()` 插入后把子节点的 `m_Name` 指向 `m_Nodes` 中存下的 key。
  - `tree_container.h`：`addChildNode`/`addNode`/`copyTree` 在把节点挂进 map 后统一把 `m_Name` 指向 map key；`copyTree`（扩容时重建树）从旧节点名重新建立新 map key 再指向它，扩容后的指针安全保持。
- **实测**：同一 `run whoami/vfstest` CLI 探针 VFS 映射 **1289ms → 1230ms**（相对最初 2702ms **-54.5%**；-1472ms）。
- **正确性复验**：`vfstest.exe` 虚拟路径仍读到 `FA57C0DE03020001000000006A3F7F31` 与 mod 源文件一致；探针退出码 0。
- 当前 1230ms 大致：共享内存节点插入/分配仍最大头（~750ms），句柄枚举 + NtQuery ~400ms，其余为节点/字符串杂项。下一步方向：减少每节点剩余的 shared_ptr 控制块分配或改用更紧凑的索引结构、并行按顶层虚拟目录分片建树。

### 阶段 4 更新 5：批量并行枚举，VFS 映射 1230ms → 864ms（2026-12-27 凌晨）

- 1230ms 里约 400–450ms 是枚举（单线程逐 mod 目录遍历），约 750ms 是共享树串行插入。把枚举并行化、插入保持原顺序：
- 改动：
  - `usvfs.h` + `usvfs.cpp`：新增导出 API `usvfsVirtualLinkDirectoriesStaticBatch(const usvfsDirLinkRequest* requests, size_t count, size_t threadCount)`。阶段 1 用 `threadCount` 个工作线程并行把每个请求的源目录树用相对句柄 + 流式枚举展开成内存条目表（`nameU8` / `linkTarget` / `parentSlot` / `isDir` / inverseDest）；阶段 2 按请求原顺序串行插入共享红向树（与原逐条调用相同的覆盖优先级语义；`bad_alloc` 时 `grow()` 后整体重试，异常 flags/布局回退单条函数）。
  - `usvfsconnector.cpp`：`updateMapping` 在非进度框路径（常规 <2048 映射）把连续目录 mapping 打成一批调用 batch API（线程数 `min(hardware_concurrency,16)`），文件 mapping 保持原位置顺序；超大批仍走带进度框的原路径。
- **实测**：同 `run whoami/vfstest` CLI 探针（V3test，518 目录 + 188k 文件）VFS 映射 **1230ms → 864–867ms**（对比初版 2702ms 快 **3.1×**，-1835ms，-68%）；探针总耗时 3.8s → 3.55s（vfstest 3.23s）。
- **正确性复验**：`vfstest.exe` 虚拟路径仍返回 `OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`，与 mod 源文件一致。
- 提交：usvfs 仓库最新提交（batch API）、mo2-mod（usvfsconnector 接入）、workspace 报告与 `patches/usvfs/`（含 inc/usvfs.h）。便携 zip 已重打。

## 阶段 5：官方插件补齐（2026-12-27 凌晨）

为推进“替代原版 MO2”，补齐日常使用所需的官方插件（此前仅 game_skyrimse + plugin_python）：
- 通过镜像 `https://gh-proxy.com/https://github.com/...` 克隆并按 2024-08-05 前提交钉定（避免 2026 master 与旧 cmake_common 不兼容；后续克隆已禁用 git 凭证助手防止弹登录框）：
  - installer_fomod `fc263f2`、installer_quick `ff7e4cb`、installer_manual `52d8179`、installer_wizard `e510e1c`（Python 包）、installer_bain `d544205`、installer_bundle `eeef584`
  - preview_base `f6c7a51`、preview_bsa `567d8ac`、bsa_packer `f78080d`（repo modorganizer-bsapacker）、bsa_extractor `8acaabb`
  - check_fnis `e68b6b7`、diagnose_basic `7fc98c5`
- 全部用 `dep_build.ps1 -Dep <name>`（VS18 v145）编译安装到 `install\bin\plugins\`；`installer_omod` 因缺 .NET OMODFramework/RtfPipe 依赖构建失败，暂未纳入；`inibakery/inieditor` 未找到对应仓库暂缺。
- 运行时依赖修复：`bsa_packer.dll` 导入 `Qt6Concurrent.dll`（此前 `dlls\` 未安装），已从 Qt 6.7.1 补齐到 `install\bin\dlls\Qt6Concurrent.dll`；`LIBBSARCH.dll` 已有。
- 验证：启动日志全部 14 个插件加载成功（BSA Extractor/Packer、FNIS Checker、Basic diagnosis、Skyrim SE、BAIN/Bundle/Fomod/Manual/Simple/BAIN Wizard installers、Python Proxy、Preview Base/Bsa），无 failed to load plugin；首次运行安装 wizard Python 包需 ~1.4s（生成 __pycache__），二次启动插件加载 209ms。
- 另外尝试了 VFS 文件节点并行插入（按父目录哈希分片），实测因共享内存分配器竞争反而变慢（1339ms vs 865ms），已回退，保留 865ms 版本；并行枚举 + 串行插入仍是当前最优 VFS 方案。
- 便携 zip 已重打，包含全部新插件、`Qt6Concurrent.dll` 与最新 `usvfs_x64.dll`。

### 阶段 5 更新：插件集基本对齐 V3（2026-12-27 凌晨）

- 通过镜像查询 ModOrganizer2 组织仓库列表，找到缺失插件的正确仓库并继续构建：
  - modorganizer-tool_inieditor`（`acd9dae`）→ 安装 `inieditor.dll`（INI Editor）
  - `modorganizer-tool_inibakery`（`de678f7`）→ `inibakery.dll`（INI Bakery）
  - `modorganizer-preview_dds`（`028af7e`）→ `DDSPreview.py` + `plugins/data`（DDS Preview）
  - `modorganizer-installer_fomod_csharp`（`4928105`）→ `installer_fomod_csharp.dll`（Fomod Installer C#）
  - 以上 4 个编译安装均 `DEP_OK`；`installer_ncc` 因旧工程 `requires_project` 不兼容当前 CMake 框架配置失败，暂缺；`installer_omod` 仍因缺 .NET OMODFramework/RtfPipe 依赖缺失；`basic_games`（大仓库，SkyrimSE 不需要）暂未拉取。
- 当前 17 个插件全部加载成功且无错误日志：BSA Extractor/Packer、FNIS Checker、Basic diagnosis、Skyrim SE Support、INI Bakery、INI Editor、BAIN/Bundle/Fomod/Fomod C#/Manual/Simple/BAIN Wizard installers、Python Proxy、DDS Preview、Preview Base/Bsa。插件加载 418ms（Python 的 DDSPreview.py/wizard 导入占 ~200ms）。
- 便携 zip 再次重打包含新插件（及 plugins/data）并验证全新解压。

### 阶段 5 更新 2：启动微优化 archives 扫描（2026-12-27 凌晨）

- 独立 Qt 探针实测 `ModInfoRegular` 构造分解（769 mod，同一套 V3 junction）：`birthTime` 13.7ms、`readMeta`(15 key) 119.6ms、`QDir::entryList(*.bsa,*.ba2)` 103.8ms。
- 优化 `ModInfoRegular::archives(true)`：用 Win32 `FindFirstFileW("*.bsa"/"*.ba2")` 通配符查询（内核侧过滤）替代 `QDir::entryList` 全目录扫描，收集后按大小写不敏感排序保持原顺序；同探针实测 110→50ms。
- 真实 MO2 探针：`updateFromDisc` create 326→267–276ms，`ModInfo::updateFromDisc()` 356→296–312ms；GUI 启动其他阶段无回归。
- 提交：mo2-mod 最新提交（modinforegular.cpp），workspace 报告同步；zip 重打。

## 阶段 6：并行预读 ModInfo 元数据（2026-12-27 凌晨）

- `ModInfo::updateFromDisc` 的 create 270ms 中，`readMeta`（QSettings 解析 meta.ini）、`archives()` 目录扫描、`birthTime` 都是逐 mod 串行的阻塞 I/O/解析。
- 改动（mo2-mod 最新提交）：
  - `modinforegular.h/.cpp` 新增 `ModInfoPreRead` 快照与静态 `ModInfoRegular::preReadMeta(modPath, defaultGameName, archiveParsing)`：在 worker 线程中用**完全相同的 QSettings 调用序列**读出全部字段（comments/notes/gameName/nexus/URL/endorsed/tracked/categories/installedFiles/Plugins 设置）+ `QFileInfo.birthTime()` + `FindFirstFileW` 的 *.bsa/*.ba2 扫描；不碰 CategoryFactory 等共享状态。
  - 新增构造函数 `ModInfoRegular(path, core, const ModInfoPreRead&)` 在主线程应用快照（categories 过滤、endorsed 枚举、URL 逻辑、installedFileIDs、pluginSettings 等原逻辑不变）；原构造函数委派到它。
  - `modinfo.h/.cpp`：`ModInfo::updateFromDisc` 先收集 778 个 mod 目录，用 `refreshThreadCount` 个线程并行调用 `preReadMeta` 填充 `std::vector<ModInfoPreRead>`，再按原顺序在主线程 `createFrom(dir, core, &pre[i])`。
- **实测**：`updateFromDisc parts: create` 267ms → **104–113ms**；`ModInfo::updateFromDisc()` 296–312ms → **136–147ms**（≈省 150–200ms）；主窗口 setup 2.27–2.54s（两次），Rust 刷新 185,408 文件 ~340–370ms 正常，无错误日志。
- zip 已重打包含最新 exe。

### 阶段 6 更新：DDSPreview 延迟导入（2026-12-27 凌晨）

- 新增官方插件后，启动 `PluginContainer::loadPlugins()` 从 ~80ms 涨到 418ms，主因是 `DDSPreview.py` 顶层导入 `PyQt6.QtOpenGL/QtOpenGLWidgets/QtWidgets/QtGui` 和 DDS 解析器约 240ms，以及 Python 插件解释器/`installer_wizard` 导入。
- 优化：把 `DDSPreview.py` 拆成轻量特插件壳（仅依赖已加载的 `mobase`）+ `plugins\data\DDSPreviewImpl.py`（重型 Qt/OpenGL/DDS 类与 `make_preview()` 控件构建逻辑），壳在第一次 `genFilePreview/genDataPreview/previewFromDDSFile` 时才用 importlib 按路径加载 Impl，并按当前插件设置构造 `DDSOptions/ColourChannels/DDSChannelManager`；`settings()` 的通道默认值改回字面量 `"RGBA"`，`tr()` 才导入 `QCoreApplication`。
- 验证：`python -m py_compile` 两文件通过；启动日志 `PluginContainer::loadPlugins()` **418ms → 203ms**，`DDS Preview Plugin` 正常加载且不再误扫 `DDSPreviewImpl.py`（已移到 `plugins\data\`），无错误日志。
- 补丁同步在 workspace `patches/plugins/preview_dds/`；zip 重打。

### 阶段 6 更新 2：主窗口列宽计算优化（2026-12-27 凌晨）

- 细分 MainWindow 启动耗时发现：`lists+tabs` 阶段的 `resizeLists()` 占 321–335ms，其中几乎全在 `modList->header()->sectionSize(i)` 循环——列模式为 `ResizeToContents` 时，Qt 会为 778 个 mod × 多列逐格调用 delegate `sizeHint` 来算内容宽度。
- 优化：`resizeLists()` 只对 `Interactive` 模式的列检查 `sectionSize < 10`，跳过 `ResizeToContents`/`Stretch` 列的强制计算（这些列由 Qt 自己定宽，且首帧 `allowListResize()` 会把它们切成 `Interactive`）。
- 验证：`resizeLists` **321–335ms → 0ms**；`allowListResize` 日志列宽与基线逐项一致（`modList=[263,120,80,0,64,0,0,159,0,53,0]`、`espList=[305,40,53,74]`），视觉布局不变；`MainWindow setup` 1652ms → 1535ms（净省约 117ms，一部分宽度计算被推迟到首帧触发）。另外将 DataTab/DownloadsTab/SavesTab、refreshFilters/readSettings 的 debug 分段日志保留便于后续排查。
- 提交：mo2-mod 最新提交（mainwindow.cpp），workspace 报告同步，zip 重打。

### 阶段 6 更新 3：show 前冻结列模式 + 刷新后一次性算内容列宽（2026-12-27 凌晨）

- 进一步细分发现上一轮只是把列宽计算推迟了：干净实例上没有保存的列宽状态，`ModListView::setup()` 会把所有列设为 `ResizeToContents`，于是 `QWidget::show()` 里的每一次布局/`Resize` 都重算全部 778 行的 delegate 宽度（实测约 6 次，单次 80–250ms），`readSettings()` 的 `resize(1300,800)` 又触发一次；合计约 0.9–1.0s。
- 新增环境变量门控的事件级分析器 `MO2_EVENTPROF`（`moapplication.cpp`，默认不启用）：在 `mainWindow.show()` 期间按事件类型归属耗时并打印 ≥6ms 的间隔与对象链，定位到全部大间隔都在 `ModListView/modList` 的 viewport/header `Resize` 上。
- 改动（mo2-mod `610be3a`，同步 4 个文件）：
  - `mainwindow.cpp` `resizeLists()`：把这些 `ResizeToContents` 列在构造期用廉价表头文本宽 `sectionSizeHint()` 冻结为 `Interactive`，避免 show/布局反复按内容重算。注意不能逐列 `setSectionResizeMode()`：每次会投递延迟重算，下一次 `visualIndex()/sectionResizeMode()` 会同步执行它，导致每换一列就重扫剩余列（实测 409ms）；改为一次全局 `setSectionResizeMode(Interactive)`（再恢复 `COL_NAME` 为 `Stretch`）后降为 0ms。
  - 新增 `MainWindow::finalizeFrozenModListWidths()`：等目录刷新完成信号（`onDirectoryStructureChanged`，首帧绘制前）后，用与 Qt 私有 `QHeaderViewPrivate::resizeSections()` 相同的公式 `max(view content hint, header text hint)` 一次性计算并应用真实内容宽；`paintEvent` 首帧路径也保留一次兜底调用。不能更早算：构造期冲突/BSA 数据尚未刷新完，Conflicts 列会按不完整数据算成 61px（应为 120px）。
  - `mainwindow.h` 增加冻结列列表与待应用标志；`modlistview.h` 新增公开 `contentWidthHint(int)` 包装（`QTreeView::sizeHintForColumn` 是 protected）。
- **实测（干净测试实例 V3test，185,408 文件 / 778 mod）**：
  - `window show timing: show` **942–1007ms → 33–209ms**（含一次必要的 778 行 items layout ~178ms）；`show` 内事件归属从 ~754ms 降到 ~178ms。
  - `readSettings restoreGeometry` **162–165ms → 4–10ms**；`DownloadManager::refreshList` **304–338ms → 70–91ms**。
  - `MainWindow setup` **1500–1625ms → 759–854ms**；`finalizeFrozenModListWidths` 约 226–241ms（本身即此前首帧也要付的一次内容宽度/冲突懒计算）。
  - `allowListResize widths` 与基线逐项一致：`modList=[263,120,80,0,64,0,0,159,0,53,0]`、`espList=[305,40,53,74]`，无视觉/列宽回归；`error_lines=0`。
  - `measure_startup.ps1` 干净实例到窗口标题：**1.44–1.55s**（本轮前约 2.3–2.5s）；已保存几何状态场景（把真实 V3 的 `[Geometry]` 拷入测试实例模拟老用户）：`MainWindow setup 768ms`，列宽保持 V3 自己保存的值（不触发冻结路径）。
  - 插件加载 198–202ms、`updateFromDisc` 121–168ms、`setupUi` 459–531ms；剩余可继续压的方向：`setupUi`、778 行 items layout (~170ms)、首帧前内容列宽/冲突懒计算 (~230ms)、插件加载 (~200ms)。
- 便携 zip 重打并验证：`MO2-2.5.2-Rust-Portable.zip` 142.1 MB（mtime 2026-12-27 03:34），全新解压两轮启动 `titleAt` 3.21s（首次冷启动）/ 1.2s，标题正常，`error_lines=0`。
- 提交：mo2-mod `610be3a`；workspace 报告同步。

### 阶段 6 更新 4：启动杂项瘦身：WebEngine 惰性配置 / 诊断延后 / wizard 惰性导入 / 旧日志清理（2026-12-27 凌晨）

- 细分 `MainWindow ctor setupUi`（此前 460–530ms）发现真正的 `ui->setupUi(this)` 只有 **92–152ms**；其中 **366ms** 来自构造开头的四次 `QWebEngineProfile::defaultProfile()` 调用——首次调用会初始化 QtWebEngine/Chromium profile，即使绝大多数启动根本不会打开内嵌浏览器。
  - 改动（mo2-mod `a2a7160`）：新增头文件 `webengineprofileconfig.h`（幂等 `configure()`：NoPersistentCookies、http cache 50MB、cache/storage 指向实例 cache；`isConfigured()`），从 `MainWindow` 构造函数移除 profile 调用；改为在首次真正创建 WebEngine 视图前调用：`BrowserDialog`/`ModInfoDialog`/`LootDialog`/`UpdateDialog` 的构造函数（都在 `ui->setupUi` 之前），`MainWindow::cleanup()` 的 `clearAllVisitedLinks()` 仅在已配置时执行。
  - 实测：`MainWindow setup` 754–854ms → **494–551ms**；`measure_startup.ps1` 干净实例到窗口标题 1.44–1.55s → **1.20–1.32s**；列宽基线不变、`error_lines=0`。
- `installer_wizard` 启动期导入过重（`installer.py` 顶层 import dialog/runner/utils，连带 PyQt6 widgets、antlr4、wizard 包与 5 个生成 UI，约 80ms）：改为在 `install()` 内延迟导入，`tr()` 内延迟导入 QApplication；源码改动同步到 `install\bin\plugins\installer_wizard\installer.py`，补丁存 workspace `patches/plugins/installer_wizard/installer.py`。实测 `plugins` 加载 **198–202ms → 118–124ms**（`BAIN Wizard Installer` 仍正常加载，无错误）。
- `log and checks` 阶段（此前 52–105ms）拆分：`env.dump()` **44ms**（安全软件查询、每模块版本信息）+ `QSslSocket::sslLibraryVersionString()` **59ms**（为读版本号加载 6.4MB libcrypto/libssl）都是纯诊断信息；改为窗口 show 之后 `QTimer::singleShot(700, ...)` 延迟执行（实际日志出现在首帧绘制后约 0.35s）。同时 `settings` 阶段（此前 89–109ms）几乎全是 `purgeOldFiles()` 的 `removeOldFiles()`：当日志目录 usvfs 日志超过 5 个时用 `shellDelete()` 删 1 个文件触发 shell COM 初始化约 **92ms**；改为 `QFile::remove` 循环（mo2-mod `ecfe9e6`）。实测 `settings` **89–109ms → 1–2ms**，`log and checks` **52–105ms → 22–23ms**。
- 汇总实测（V3test，185,408 文件 / 778 mod，热缓存探针）：`plugins 118–124ms`、`OrganizerCore setup 133ms`、`splash 61ms`、`MainWindow setup 494–551ms`（其中真实 setupUi 137–152ms、show 191–201ms）、`finalizeFrozenModListWidths 214–219ms`、`DownloadManager::refreshList`（含 finalize+首帧 allowListResize）327–336ms、`allowListResize widths` 与基线逐项一致、`error_lines=0`；`measure_startup.ps1` 四轮 `titleAt` **1.00–1.06s**（本轮开始时 1.44–1.55s，更早 2.3–2.5s）。
- 提交：mo2-mod `a2a7160`（WebEngine 惰性配置）、`ecfe9e6`（延迟诊断 + 旧日志清理）；workspace 增加 wizard 补丁并同步报告。便携 zip 重打（03:50，142.1 MB）：全新解压两轮 `titleAt` 2.59s（首次冷启动）/ **0.88s**，wizard 补丁已包含，`error_lines=0`。

### 阶段 6 更新 5：show 布局与 finalize 列宽成本定性（2026-12-27 凌晨）

- 尝试继续压缩干净实例 `show()` 的 ~190ms 与 `finalizeFrozenModListWidths` 的 ~220ms，逐层定位后结论如下：
  - `show()` 的 ~160ms 是**首次 CJK 文本排版的一次性字体回退初始化**：冷状态下逐列对第 0 行调用 delegate `sizeHint`，Category 列（中文类目名）166ms、其余 10 列均 ~0ms；之后 `sizeHintForRow(0)` 对可见列全部 <0.1ms、`QTreeView::doItemsLayout` 冷 1.7ms。这笔成本在首次绘制任何中文文本时都会付，不是布局循环本身，无法靠改遍历/缓存省掉（布局/模型遍历实测 1–3ms：index 遍历 2ms、flags/hasChildren/isExpanded 全 0ms）。
  - 发现并保留一个小优化（mo2-mod `6a39e6f`）：`ModFlagIconDelegate`/`ModConflictIconDelegate` 的 `sizeHint` 高度恒为 20px，但 `QTreeView::indexRowSizeHint()` 求行高时（`option.rect.width() == -1`）仍会调用 `getNumIcons()`（分隔符行会合并子项冲突标志、触发懒冲突计算）。现在宽度 <0 时直接返回 `QSize(1,20)`；列宽基线逐项不变、`error_lines=0`。
  - `finalizeFrozenModListWidths` 分列计时：Conflicts 列 **133ms**（778 个 mod 的懒冲突检查 `doConflictCheck` 合计）、Version 列 **75ms**（778 行 `QItemDelegate::sizeHint` 文本宽度）、Flags 1ms、Category 1ms、Priority 4ms，合计 214–240ms；这些是首次显示前拿到准确列宽必须做的计算（冲突标志随后也会被标记/问题检查用到），暂未改为首帧后延迟以避免首帧后列宽跳动。
  - 试过 `ModListView::setUniformRowHeights(true)`（先验证 778 行实际行高全部为 20px）：A/B 实测 `show` 188–199ms（开）vs 189ms（关）、finalize 无变化，因慢点在字体回退而非逐行 delegate，已**回退**以保持原行高语义。
- 复核：`allowListResize widths` 仍为基线 `modList=[263,120,80,0,64,0,0,159,0,53,0]`、`espList=[305,40,53,74]`；`measure_startup.ps1` 四轮 `titleAt` 0.99–1.06s；`MainWindow setup` 469–550ms；`error_lines=0`；`timeout` 诊断仍在 show 后约 0.4s 输出。zip 重打（04:15:52，142.1 MB）：全新解压第二轮 `titleAt` **0.88s**、`error_lines=0`（该次全新解压首轮 13.18s，明显是冷盘/Defender 扫描抖动，此前同类首轮为 2.6–3.2s）。
- 提交：mo2-mod `6a39e6f`；workspace 报告同步。

### 阶段 6 更新 6：Data 标签页惰性初始化（2026-12-27 凌晨）

- 细分 `MainWindow ctor dataTab`（41–82ms）发现全部时间在 `FileTreeModel` 构造的 `IconFetcher` 成员：`IconFetcher()` 调 `getPixmapIcon(QFileIconProvider::File/Folder)` 取系统图标，首次触发 shell 图标初始化 ~70–80ms；而 Data 标签页启动时是隐藏页（`updateTree()` 在隐藏时只置 `m_needUpdate`）。
- 改动（mo2-mod `96eff08`，`datatab.cpp/.h`）：把 `FileTree`（及其 `FilterWidget::setList`，因为 FilterWidget 需要视图已有模型才能包装）移到新的 `DataTab::ensureTree()`，在 `activated()` / `doUpdateTree()` / `ensureFullyLoaded()` / `onRefresh()` 首次需要时创建；`restoreState()` 只保存 `Settings*` 并 `QSignalBlocker` 包住两个复选框恢复，避免启动期 `toggled → updateOptions()` 提前建树；`ensureTree()` 创建后补做 `geometry().restoreState(ui.tree->header())` 并依据复选框状态 `setFlags`；`updateOptions()` 在树尚未创建时直接返回（`ensureTree()` 会应用当前勾选状态）。另保留 `DataTab::ensureTree created the FileTree in X ms` debug 日志。
- 验证：① 正常启动 `MainWindow ctor dataTab` **41–82ms → 0ms**，`profile+dialogs` 0ms，`allowListResize widths` 基线不变（`modList=[263,120,80,0,64,0,0,159,0,53,0]`、`espList=[305,40,53,74]`），`error_lines=0`；② 临时环境钩子 `MO2_TEST_OPEN_DATATAB` 在 showEvent 末尾切换到 Data 标签，日志出现 `DataTab::ensureTree created the FileTree in 42 ms`、应用未崩溃（`alive=True`），验证完已移除该钩子并重建。
- 实测：`MainWindow setup` 460–487ms（此前 469–550）；`measure_startup.ps1` 四轮 `titleAt` **0.89–1.01s**（前一轮 0.99–1.06s）。refreshProfiles 阶段受 Rust 16 线程刷新争用有 20–110ms 波动。
- zip 重打（04:30:07，142.1 MB）：全新解压两轮 `titleAt` 2.52s（首次冷启动）/ **0.82s**，`error_lines=0`。
- 提交：mo2-mod `96eff08`；workspace 报告同步。

### 阶段 6 更新 7：ModInfoRegular 构造连接改 PMF（2026-12-27 凌晨）

- `ModInfo::updateFromDisc()` 的 `create`（91–94ms）把 778 个 mod 依次 `new ModInfoRegular`；每个 mod 做 5 次字符串式 `connect(SIGNAL(...), SLOT(...))`（运行期解析签名字符串，合计约 3900 次）。
- 改动（mo2-mod `c9f7789`，`modinforegular.cpp`）：改为编译期 pointer-to-member 连接（`&MOBase::IModRepositoryBridge::descriptionAvailable → &ModInfoRegular::nxmDescriptionAvailable` 等 4 处；接口信号签名与私有槽完全一致）。
- 实测：`updateFromDisc parts: create` **91–94ms → 71–77ms**；`ModInfo::updateFromDisc()` **123–125ms → 99–107ms**；`measure_startup.ps1` 四轮 `titleAt` 0.91–1.03s；`allowListResize widths` 基线不变；无错误日志。
- zip 重打（04:35:01，142.1 MB）：全新解压两轮 `titleAt` 6.26s（首次冷启动，Defender 扫描新 exe 抖动）/ **0.75s**。该次干净实例日志有 1 行预期内的更新检查失败：`Github: request for https://api.github.com/... failed ... ContentAccessDenied`（本机直连 GitHub 被拒，非启动错误）。
- 提交：mo2-mod `c9f7789`；workspace 报告同步。

### 阶段 6 更新 8：setUserInterface 的同步写盘 / 更新检查延后（2026-12-27 凌晨）

- 继续追 `MainWindow ctor refreshProfiles` 阶段 20–124ms 的波动：在构造尾部加临时细分计时，定位到全部在 `m_OrganizerCore.setUserInterface(this)`：① `storeSettings()` → `QSettings::sync()` 在启动路径同步重写 `ModOrganizer.ini`（实测 ini mtime 被更新，耗时 28–124ms，受磁盘/Defender 影响）；② `checkForUpdates()` → `SelfUpdater::testForUpdate` 首次触发 `QNetworkAccessManager` 请求（网络栈/代理初始化同步 30–100ms）。`installTranslator` 循环约 1ms（另优化：缓存 translations 目录列表，无匹配语言文件时不再逐个 `QTranslator::load`，避免约 20 次失败探测）。
- 改动（mo2-mod `f41cf70`）：`OrganizerCore::setUserInterface` 里 `storeSettings()` 与 `checkForUpdates()` 改为 `QTimer::singleShot(700/1000ms, this, ...)` 延后到窗口显示之后（原先每次关闭/切换 profile 仍会正常写设置）；`installTranslator` 先按一次性列出的 translations 文件列表匹配 `name_<lang>` / 两字母主语言前缀，无匹配直接返回（英文包中英文语言行为不变）；`moapplication.cpp` 的晚期环境/OpenSSL 诊断从 show 后 700ms 再推到 1400ms，避免与 0.7s/1.0s 的两个延后任务叠加。
- 验证：临时加日志确认两个延后任务确实触发（`storeSettings` 在+0.7s 执行仅 **3ms**、`checkForUpdates` 在+1.0s 执行 **75ms**，均已离开启动关键路径；日志已移除并强制重编，`ModOrganizer.exe` 04:50:01 与提交源码一致）。`refreshProfiles` 阶段 **28–124ms → 3–5ms**；`MainWindow setup` **460–504ms → 409–428ms**；`window show` 228–247ms、`finalizeFrozenModListWidths` 224–239ms；`allowListResize widths` 基线不变；`error_lines=0`。
- zip 重打（04:50:30，142.1 MB）：全新解压两轮 `titleAt` 2.38s（首次冷启动）/ **0.77s**，`bad_lines=0`。
- 提交：mo2-mod `f41cf70`；workspace 报告同步。

### 阶段 6 更新 9：首帧列宽占位 + 首帧后精确计算（2026-12-27 凌晨）

- 继续压缩 `finalizeFrozenModListWidths`（224–239ms，位于首帧绘制前）：分列计时显示 Cost 会在列之间转移——单独延迟 Conflicts 列（133ms）后 Flags 列变成 138ms；同时延迟 Conflicts/Flags 后 Category 列变成 134ms；Version 列本身约 85ms（778 行 `QItemDelegate::sizeHint` 文本排版）。结论：任一“全行拉伸 query 列”作为第一个都会触发每 mod 懒状态初始化（约 135ms），无法通过逐列挪动绕开。
- （另在 `ModInfoRegular` 构造里测过明细：快照 `applyPreReadMeta` 700 个共 24ms、其余 ctor 部分 3ms，create 75ms 的差额在成员初始化/分配；收益太小未改，探针已回退。）
- 改动（mo2-mod `1ae03f5`，`mainwindow.cpp/.h`）：`finalizeFrozenModListWidths` 对冻结列一律先用典型占位宽度（`COL_CONFLICTFLAGS=3*40=120`、`COL_FLAGS=2*40=80`、`COL_CATEGORY=64`、`COL_VERSION=159`、`COL_PRIORITY=53`，与 V3test ResizeToContents 基线一致，且不小于表头文本宽）设列宽、耗时 **0ms**，记录待精确列；`paintEvent` 首帧绘制并 `allowListResize()` 之后 `QTimer::singleShot(300ms)` 再一次性用原公式 `max(contentWidthHint, header hint)` 精确计算全部冻结列（耗时 217–220ms），只有与占位宽度不同才 `resizeSection` 并记日志；新增 `MainWindow first paint` debug 标记与 `deferred column widths computed in X ms` 日志。
- 实测：`finalizeFrozenModListWidths` **224–239ms → 0ms**；`DownloadManager::refreshList`（含首帧/paint 与 allowListResize）**338–370ms → 105–113ms**；首帧绘制提前约 230ms；`allowListResize widths` 仍为基线 `modList=[263,120,80,0,64,0,0,159,0,53,0]`、`espList=[305,40,53,74]`；延迟精确计算 217–220ms 在首帧后约 +0.5s 执行，V3test 上精确宽度与占位完全一致（无 resize，无视觉跳动）；`MainWindow setup` 408–428ms；`error_lines=0`。注意：其他 profile 若内容宽度与占位不同，首帧后约 0.3s 列宽会微调一次到精确值。
- zip 重打（04:58:37，142.1 MB）：全新解压两轮 `titleAt` 7.65s（首次冷启动，Defender 扫描新 exe 抖动）/ **0.88s**，`bad_lines=0`。
- 提交：mo2-mod `1ae03f5`；workspace 报告同步。

### 阶段 6 更新 10：log and checks 拆分，模块兼容性扫描与 Settings::dump 晚期化（2026-12-27 凌晨）

- 查看日志时间戳定位 `log and checks` 的 21–22ms：`sanity checks` 开始到结束之间，`checkIncompatibilities(env)` 遍历 `env.loadedModules()`（枚举进程模块并读取版本信息）占约 19ms；`Settings::dump()`（纯日志）也会在冷缓存下读 QSettings。两者都只写日志/警告、不弹窗。
- 改动（mo2-mod `495970e`）：`sanitychecks.h/.cpp` 新增 `checkEnvironmentEarly()`（只做 blocked/missing 检查）并公开 `checkIncompatibilities()`（原 `checkEnvironment()` API 保留未变）；`moapplication.cpp` 启动期改调 `checkEnvironmentEarly(env)`，把 `checkIncompatibilities(lateEnv)` 和 `m_settings->dump()` 移入窗口显示后 1.4s 的晚期诊断（此时模块列表还包含启动过程中加载的模块，更贴近运行态）。
- 实测：`log and checks` **21–22ms → 2ms**；晚期诊断在 +1.4s 输出 `settings:` / 模块列表 / 兼容性检查 / OpenSSL 版本，无回归；另复核 `finalizeFrozenModListWidths 0ms`、`MainWindow setup 408–420ms`、`deferred column widths computed in 220–226ms`；`measure_startup.ps1` 四轮 `titleAt` **0.88–0.97s**；`error_lines=0`。
- zip 重打（05:04:06，142.1 MB）：全新解压两轮 `titleAt` 2.35s（首次冷启动）/ **0.78s**，`bad_lines=0`。
- 提交：mo2-mod `495970e`；workspace 报告同步。

### 阶段 6 更新 11（调查记录，均未采用并已回退）：WebEngine delay-load 不可行 / splash 激活回退（2026-12-27 凌晨）

- **WebEngine delay-load 尝试**：`ModOrganizer.exe` 直接导入 152 MB 的 `Qt6WebEngineCore.dll`、`Qt6WebEngineWidgets.dll`、`Qt6WebChannel.dll`（还连带 Qml/Quick/Positioning 等十几个 Qt DLL）并在进程启动时全部由系统 loader 加载。尝试用 MSVC `/DELAYLOAD`（CMake `target_link_options` + `delayimp.lib`）推迟到真正打开内嵌浏览器/更新对话框时再加载：首次链接因 `QWebEngineView::staticMetaObject`/`QWebEnginePage::staticMetaObject` 数据符号被 moc 子类（BrowserView、MarkdownPage、NexusTabWebpage 的 Q_OBJECT）引用而报 LNK1194；随后把这三个类去 Q_OBJECT 改 `std::function` 回调和 `dynamic_cast` 后链接成功，确认导入表变为 delay load imports，启动日志的已加载模块列表不再含 WebEngine/Qml/Quick，`measure_startup.ps1` 四轮 `titleAt` 由 0.88–0.97s 降到 **0.78–0.87s**（约省 100ms 进程启动时间）。
- **但运行时加载不可用**：用临时环境钩子实际调用时，`QWebEngineProfile::defaultProfile()`、甚至仅 `QLibrary::load("Qt6WebEngineCore.dll")` 或 `Qt6WebEngineWidgets.dll` 都会让进程 100% CPU 卡住（等待 30s 未返回，`TotalProcessorTime` 31.8s），说明该 Qt 6.7.1/Windows 构建的 QtWebEngine 必须在 QApplication 创建之前随进程启动加载，延迟到运行时加载会死循环。因此 delay-load 方案不可行，已全部回退（恢复 Q_OBJECT/信号/qobject_cast、移除 CMake/pragma/钩子），重建为已提交版本并验证（`finalizeFrozenModListWidths 0ms`、`MainWindow first paint` 正常、列宽基线一致、`MainWindow setup 397ms`、`show 229ms`、`splash 62ms`）。
- **splash 激活实验**：去掉 `ss_->activateWindow()` 后 `splash` 62ms→33–37ms，但主窗口 `show()` 从 229ms 涨到 281–301ms（净慢 ~35ms），同样回退。
- 结论：当前交付 zip 仍为 05:04:06 版（对应 mo2-mod `495970e`，已验证 `ziptest17` 热启 0.78s）；两仓库无未提交改动。

### 阶段 6 更新 12：WebEngine delay-load 正式落地（补充 AA_ShareOpenGLContexts，2026-12-27 凌晨）

- 更新 11 的“运行时加载必卡死”结论被修正：用最小 Qt 探针（`qtprobe/webprobe.cpp`）复现后发现，QApplication 创建后 `QLibrary::load("Qt6WebEngineCore.dll")` 会 100% CPU 卡死；而在创建 QApplication **之前**设置 `Qt::AA_ShareOpenGLContexts` 后，同样的运行时加载只需 **11 ms** 并成功。原因：QtWebEngine DLL 在进程启动时由静态初始化设置该属性，delay-load 后它没机会设置，QtWebEngine 后续初始化就会死循环。
- 改动（mo2-mod `55c3ef6`，9 个文件）：
  - `main.cpp`：在 `MOApplication app(...)` 之前加 `QApplication::setAttribute(Qt::AA_ShareOpenGLContexts)`（补齐原本由 QtWebEngine 静态初始化完成的属性）；
  - `CMakeLists.txt`：organizer 目标 `target_link_options` 加 `/DELAYLOAD:Qt6WebEngineWidgets.dll`、`/DELAYLOAD:Qt6WebEngineCore.dll`、`/DELAYLOAD:Qt6WebChannel.dll`；`moapplication.cpp` 加 `#pragma comment(lib, "delayimp.lib")`；
  - 消除 moc 对基类 `staticMetaObject` 数据符号的引用：`browserview.h/.cpp`（BrowserView 去 Q_OBJECT，4 个信号改 `std::function` 回调）、`browserdialog.cpp`（接回调、`qobject_cast<BrowserView*>/<QWebEnginePage*>` 改 `dynamic_cast`）、`lootdialog.h`（MarkdownPage 去 Q_OBJECT）、`modinfodialognexus.h/.cpp`（NexusTabWebpage 去 Q_OBJECT，linkClicked 改回调）。
- **验证**：`dumpbin /imports` 确认 3 个 DLL 位于 delay load imports；启动日志的已加载模块列表不再含 `qt6webengine*`/`qt6qml`/`qt6quick`/`qt6webchannel`/`qt6positioning`；临时环境钩子实测真实调用路径：`webEngineProfileConfig::configure()`（75ms）+ 构造 `QWebEngineView`/`QWebChannel`（2ms）成功、进程存活、标题正常（钩子已移除并重建）；正常启动：`finalizeFrozenModListWidths 0ms`、`MainWindow first paint` 正常、`allowListResize widths` 基线一致、`MainWindow setup 404ms`、`error_lines=0`（仅预期内 GitHub 更新检查被拒）。`measure_startup.ps1` 多轮 `titleAt` **0.85–0.99s**（与之前同噪声带，主要收益是进程启动不再映射 ~152 MB WebEngineCore 及 Qml/Quick/Positioning 等十来个 DLL）。
- **内存**：`measure_mem.ps1`（V3test）Rust 模式工作集 **359.4–359.5 MB**（本轮前约 395 MB，降约 35 MB），C++ 刷新模式 466.7–467.4 MB（此前 ~510 MB）。
- zip 重打（05:34:14，142.1 MB）：全新解压两轮 `bad_lines=0`，`titleAt` 6.26s（首次冷启动，Defender 抖动）/ 1.02s（热启；同版本此前测得 0.78s，属机器波动）。
- 提交：mo2-mod `55c3ef6`；workspace 报告同步。

### 阶段 6 更新 13（调查记录，无代码改动）：setupUi / python 初始化拆解（2026-12-27 凌晨）

- **Python 代理初始化 66ms 拆解**（临时在 `plugin_python/.../pythonrunner.cpp` 打点，已回退）：`interpreter` 13–14ms、`mobase` 导入 38ms、`config`（logging/stream 配置）7–8ms、main/sys ~0ms。`mobase` 38ms 的大头是 `mobase.cpp` 顶层 `py::module_::import("PyQt6"/QtCore/QtGui/QtWidgets)`；尝试改成 PEP 562 惰性 `__getattr__` 后实测 mobase 导入反而 38→60ms（去掉顶层导入让 pybind11_qt bindings 注册路径触发更多按需 PyQt6/sip 初始化），已回退，插件 DLL 重建回原版。
- **`setupUi` 135–150ms 拆解**（临时复用事件分析器记录构造期 3094 个事件，已移除）：单一大间隔 **112ms** 位于 `MainWindow` 上一条 ChildAdded 之后、下一事件 `QAction/actionAdd_Profile` 之前，对应 `setupUi` 开头的 `setWindowIcon` + 首个 `QAction(actionInstallMod)` + 首次 `QIcon::addFile(":/MO/gui/resources/system-installer.png")` 区间（首次 Qt 图标/资源初始化）。独立 Qt 探针对比：首次 `QIcon::addFile(png)` 14.1ms、第二次 0.2ms、`setIcon` 0.1ms。属一次性成本，未找到不改变 UI 行为的省法。
- **`OrganizerCore setup` 111ms 拆解**：`checkPaths 1ms、setGame 0、createDefaultProfile 0、loadCategories 0、updateExecutablesList 0、updateModInfoFromDisc 106ms、setDeferRefresh 0、setCurrentProfile 12ms`；无低风险可省项。另 `PluginList::refresh` 26ms、`refreshBSAList` 24ms 依赖虚拟目录/归档状态，未动。
- 以上临时探针均已清理，构建源码与 mo2-mod 仓库一致（HEAD `55c3ef6`）；复核 `MainWindow setup 405ms`、`finalizeFrozenModListWidths 0ms`、`MainWindow first paint` 正常、`allowListResize widths` 基线一致、无 EVPROF/CTORPROF 日志残留。交付 zip 保持 05:34:14 版（142.1 MB）。
- workspace 报告同步。

### 阶段 6 更新 14：插件头并行解析（2026-12-27 凌晨）

- 首帧前 `OrganizerCore::refreshESPList()` 的 22–26ms 拆解（临时打点已移除）：虚拟根目录扫描 1ms、`ESPInfo` 构造（每个插件打开并解析 ESP/ESM/ESL 头部，246 个文件）19ms、其余 3ms。
- 改动（mo2-mod `464b182`，`pluginlist.h/.cpp`）：新增 `ESPInfoHeader` 预读结构；`PluginList::refresh` 先用 `refreshThreadCount` 个线程并行调用与原来相同的 `ESP::File` 解析逻辑（`isMaster/isLight/isMedium/isDummy/author/description/masters`，异常记入 `errorMessage`），再在主线程按原顺序构造 `ESPInfo`（错误日志与各字段语义保持一致）。
- 实测：`espInfo(246)` **19ms → 6–7ms**；`PluginList::refresh()` **22ms → 10ms**；`refreshESPList` 22–26ms → **10–12ms**；`onDirectoryRefreshed` 48–52ms → **33–35ms**；`allowListResize widths` 基线不变（`espList=[305,40,53,74]`）、无 `failed to parse plugin`、`error_lines=0`。
- zip 重打（05:49:48，142.1 MB）：全新解压两轮 `bad_lines=0`，`titleAt` 2.11s（首次冷启动）/ **0.75s**。
- 提交：mo2-mod `464b182`；workspace 报告同步。

### 阶段 6 更新 15：fileTree 预取与 ModInfo 创建重叠（2026-12-27 凌晨）

- `ModInfo::updateFromDisc()` 此前先并行 pre-read meta.ini（约 24ms）→ 主线程 `createFrom` 建 778 个 `ModInfo` → 再 `parallelMap(prefetch)` 并行填充每个 mod 的 fileTree 首层（24ms，`QDirFileTree::makeTree + size()`）。第一次尝试把 fileTree 扫描直接合并进 pre-read worker：结果只是把 24ms 从 prefetch 挪进 create 计数，总时长不变（并行工作量守恒）。
- 最终改动（mo2-mod `3d8f3af`，`modinfo.cpp` + `modinfowithconflictinfo.h/.cpp`）：在 pre-read 之后、主线程 `createFrom` 循环的同时启动 4 个后台线程扫描 mod 目录生成 fileTree（较少线程数以减少与主线程内存/CPU 争用）；创建完成后 join 并把预建树通过新 `ModInfoWithConflictInfo::setPrebuiltFileTree()` 注入（内部 `m_PrefetchedFileTree` 成员供 `m_FileTree` 回调直接返回，未改动 uibase 的 `MemoizedLocked`）。
- 实测：`prefetch(10 threads)` **24ms → 1ms**；`updateFromDisc` 99–107ms → **82–87ms**；`OrganizerCore setup` 107–123ms → **96–101ms**；`PluginList::refresh` 保持 9–10ms；`allowListResize widths` 基线不变、无 `failed to parse plugin`、`error_lines=0`。
- zip 重打（06:01:40，142.1 MB）：全新解压两轮 `bad_lines=0`，`titleAt` 2.10s（首次冷启动）/ **0.77s**；`measure_startup.ps1` 四轮 0.87–1.02s。
- 提交：mo2-mod `3d8f3af`；workspace 报告同步。

### 阶段 6 更新 16：updateBSAList 优化（2026-12-27 凌晨）

- 首帧前 `refreshBSAList` 23 ms 拆解（临时打点已移除）：`archives()` 0、`enabledArchives()` 0、**`MainWindow::updateBSAList` 22 ms**、`archivesWriter().write()` 0。
- 原因：`updateBSAList` 用 `findFiles("", ...)` 遍历虚拟根目录所有文件并拼完整路径找插件；`hasAssociatedPlugin` 对每个 BSA 遍历全部插件、每次创建 `QFileInfo` 并查 `state()`；每 BSA 还 `QTreeWidget::findItems()` 线性查顶层 mod 项；对每个根文件先无条件构造 `QFileInfo`。
- 改动（mo2-mod `041ec86`，`mainwindow.cpp`）：ACTIVE 插件基名直接取自 `pluginList()->pluginNames()` + `state()` 预计算一次；根文件按 `.bsa`/`.ba2` 后缀过滤后再构造 `QFileInfo`；顶层 mod 项用大小写不敏感的 `QHash<QString, QTreeWidgetItem*>` 索引（等价原 `findItems(Qt::MatchFixedString)` 大小写不敏感匹配）。
- 实测：`updateBSAList` **22ms → 4ms**；`refreshBSAList` **23ms → 4–5ms**；`onDirectoryRefreshed` 33–37ms → **15–16ms**；`PluginList::refresh` 保持 9–10ms；`allowListResize widths` 基线不变；`error_lines=0`。
- zip 重打（06:06:33，142.1 MB）：全新解压两轮 `bad_lines=0`，`titleAt` 2.08s（首次冷启动）/ **0.78s**；`measure_startup.ps1` 四轮（负载恢复后）0.85–1.03s。
- 提交：mo2-mod `041ec86`；workspace 报告同步。

### 阶段 6 更新 17：首帧后列宽计算并行预热冲突标志（2026-12-27 凌晨）

- 首帧后的延迟精确列宽计算（原 212–213ms）主要由两段主线程工作组成：首个图标列扫描触发所有 mod 的懒冲突检查（~133ms），Version 列文本排版 ~85ms。尝试只预热 `isValid()` 校验无效（仍 212–213ms，验证不是主因）；改为后台 4 线程并行调用 `ModInfo::getConflictFlags()`：`m_Conflicts` 是 `MemoizedLocked`（自带互斥）且 `doConflictCheck()` 只读目录结构，与主线程宽度计算并发安全。
- 改动（mo2-mod `ee261c7`，`mainwindow.cpp`）：首帧 `paintEvent` 之后 300ms 的列宽计算 lambda 里先启动 4 个 worker 预热所有 mod 的 conflict flags，再在主线程计算列宽，结束后 join。
- 实测：`deferred column widths computed` **212–213ms → 136–142ms**（首帧后主线程冻结减少约 70ms）；`allowListResize widths` 基线不变；`error_lines=0`。
- 其他本轮调查（未改代码）：`installer_fomod_csharp.dll` 依赖 `mscoree.dll`（加载 26ms 来自 CLR 初始化，延迟加载会改变安装器注册顺序，未动）；`mobase.cpp` 只移顶层 `PyQt6.QtGui/QtWidgets` 导入后插件加载仍 117–128ms 无收益（已回退）；最小 Qt 探针对中文项首次 `QStyledItemDelegate::sizeHint` 仅 10ms（MO2 里 ~205ms 的首次布局成本未在探针复现，保留现状）。
- zip 重打（06:14:22，142.1 MB）：全新解压两轮 `bad_lines=0`，`titleAt` 2.10s（首次冷启动）/ **0.77s**。
- 提交：mo2-mod `ee261c7`；workspace 报告同步。

### 阶段 6 更新 18：后台字体数据库预热（2026-12-27 凌晨）

- `MainWindow first paint` 前最大的单块 `show ~230ms` 之前被归因为“首次中文文本排版/字体回退初始化”；本轮加了一个临时主线程采样分析器（`MO2_STACKPROF`：1ms 周期 `SuspendThread` + `GetThreadContext` + `StackWalk64`，已移除）拿到完整调用栈，定位真正热点：
  - `QTreeView::doItemsLayout` → `indexRowSizeHint` 首次文本测量 → `QFontDatabasePrivate::findFont` 在未精确匹配（`score > 0`）时调用 `QWindowsFontDatabase::populateFamilyAliases()` → 对系统全部 155 个字体族逐一 `EnumFontFamiliesEx` → `storeFont/addFontToDatabase` → `qt_getCanonicalFontNames(LOGFONT)` → `GetFontData`（`NtGdiGetFontData`），约 180ms（一次 show 的 119 个采样点里 77 个落在该 syscall）。
  - 无效尝试：`QAccessible::setActive(false)` 关无障碍更新（无效）；只在后台调 `QFontDatabase::families()`（只跑族名注册 `populateFontDatabase`，日志 `155 families` 后 show 仍 234ms，因为昂贵的是第二阶段 family/aliases 枚举）。
  - 排查确认：proxy `index/flags/data/rowCount` 合计 <2ms、header `doItemsLayout` 0ms、`QAbstractItemView::doItemsLayout` 内层 updateGeometries 0ms，均非瓶颈。
- 改动（mo2-mod `5ccb24e`，`moapplication.h/.cpp` 共 +34 行）：
  - `MOApplication::setup()` 读完设置后起后台线程 `std::thread m_fontWarm`：构造 `QFontInfo(QFont("__mo2_font_warm__"))` 并访问 `.family()/.exactMatch()`（QFontInfo 惰性解析，必须访问属性才触发）走完整字体库+别名填充（`findFont → populateFamilyAliases`），Qt 用 `fontDatabaseMutex` 保护；主线程之后首次字体查询直接命中缓存。
  - 与插件加载（~115ms）/`OrganizerCore setup`（~90ms）并行；析构函数 join 线程；保留 `MO2_NO_FONTWARM` 环境变量用于 A/B 对比。
- 实测（V3test 热缓存，多轮）：
  - `window show timing: show` **230–245ms → 41–65ms**（多数 53–65ms）；`doItemsLayout` **205–220ms → 3.3ms**；`MainWindow setup` **411–430ms → 213–234ms**；`MainWindow first paint` 距 show 结束 ~20–30ms。
  - `measure_startup.ps1` 三轮：RUST `titleAt` **0.68–0.90s**（多数 0.68–0.71s；本轮前 0.85–1.03s；首轮重建后冷启动 1.34s），C++ 刷新路径同享该优化 0.66–0.79s。
  - 截图核对：中文 mod 列表、冲突/标志图标、插件列表、日志渲染正常（字体缓存由后台线程预热后主线程复用，无乱码/缺字）。
  - `allowListResize widths`：`modList=[263,120,80,0,64,0,0,159,0,53,0]` 不变；`espList` Name 列（Stretch）因 show 缩短、首帧先于 `onDirectoryRefreshed`，width 305→322（+17px，右侧插件名 Stretch 列略宽，属刷新完成时序差，内容/交互不变，之后插件/冲突图标照常刷新，截图确认）。
  - `error_lines=0`（仅 +1s 的 GitHub 更新检查被拒，属预期内网络错误）。`measure_mem.ps1`：Rust 模式工作集 **361.2 MB**（本轮前 359.4–359.5 MB，+1–2 MB 噪声/新增 fallback engine 缓存），C++ 模式 469–470 MB（前 466.7–467.4 MB）；最终字体库与原路径一致，无额外常驻大块。
- zip 重打（06:49:04，142.1 MB，149,027,167 B）：`test_zip23` 全新解压两轮 `bad_lines=0`，`titleAt` 1.98s（首次冷启动）/ **0.54s**（热；本轮前 0.75–0.77s）。
- 提交：mo2-mod `5ccb24e`；workspace 报告同步。临时诊断代码（VIEWPROF/STACKPROF/proxy 计数）已全部清理，构建源码与仓库差异仅剩上述字体预热改动。

### 阶段 6 更新 19：首秒响应平滑与无效尝试记录（2026-12-27 凌晨）

- 采样/细分结论（均为临时探针，已清理）：
  - 用主线程栈采样器对 `MainWindow` 构造期采样（`MO2_CTOR_SPROF`，`timeBeginPeriod(1)` 后 89 个 1ms 样本）：`setupUi` 129ms 分散在大量 QWidget/QAction/图标构建上，最大单点仅 6 个样本（`win32u` 系统调用），无单一热点可摘；属正常 UI 构建成本。
  - `DownloadManager::refreshList()` 日志 44–55ms，但核心扫描仅 `ext 0.7 ms, meta 0.2 ms, walk 0.4 ms`、`emit update(-1)` 0.1ms、`endResetModel` 0ms；耗时来自 `ScopedDisableDirWatcher::~ → endDisableDirWatcher()` 的 `QCoreApplication::processEvents()`，它顺带泵出了首帧绘制（`MainWindow first paint` 就发生在其中），并非白耗；未改动。
  - `espList` Name 列宽 305→322（+17px）并非刷新时序：提前刷新试验中即使 `onDirectoryRefreshed` 早于首帧仍为 322；与字体预热路径触发字体库填充后导致 `espList` sizeHint 文本测量略宽有关，属 17px 级别布局差，内容/交互无变化。
- **无效尝试（已回退）**：把 `startDeferredRefresh()` 提前到 `MOSplash` 构造前（环境门控 `MO2_EARLY_REFRESH` A/B，2 轮）：`splash activate` 因与 16 个 Rust worker 争用从 27–30ms 涨到 69–77ms，`MainWindow show` 55–83ms 略差；首帧绘制反而推迟 0–92ms（行刷新提前约 45–60ms 完成），总体不划算，已回退并保留原顺序。
- 改动（mo2-mod `6128f30`，`moapplication.cpp` + `organizercore.cpp`，共 +7/-6 行）：把主线程开销明确的后台任务移出前 2.5 秒，避免用户刚看到窗口就点 Launch 时与主线程尖峰相撞：
  - `checkForUpdates()` 的 QNetworkAccessManager 首次初始化（实测 75ms）由 +1.0s 推迟到 **+2.5s**；
  - 晚期诊断（`Settings::dump` + 环境/模块兼容性枚举 + OpenSSL DLL 版本加载，合计 ~100ms）由 +1.4s 推迟到 **+3.5s**；`storeSettings()` 保持 +0.7s（3ms）。
  - 首帧后列宽校正仍保持 +0.3s（实测 140ms，占位宽在此 profile 下与精确值一致）。
- 实测：`MainWindow first paint` 23:06:10.574，`settings:` dump 出现在 23:06:14.044（+3.47s），OpenSSL 版本 23:06:14.092；`deferred column widths computed in 140 ms` 在 11.014（+0.44s）；`error_lines=0`。`measure_startup.ps1` 一轮：RUST `titleAt` 0.68/0.78s、C++ 0.66/0.66s（无回退）；V3test 热启动 `window show 69 ms`、`DirectoryRefresher 359 ms`、`onDirectoryRefreshed 14 ms`。
- zip 重打（07:07:28，142.1 MB，149,027,052 B）：`test_zip24` 全新解压两轮 `bad_lines=0`，`titleAt` 1.93s（首次冷启动）/ **0.58s**（热）。
- 提交：mo2-mod `6128f30`（本节）+ `5ccb24e`（更新 18）；workspace 报告同步。

### 阶段 6 更新 20：VFS 插入微优化试验（无收益回退）+ 映射期间等待光标（2026-12-27 清晨）

- **VFS 插入试验（无收益，已回退）**：`tree_container.h::addChildNode` 原实现先分配共享内存 key 再 `emplace`，命中已存在子节点（跨 mod 重复文件/目录）时白做一次 key 分配；改为先 `m_Nodes.find(name)` 再插入/覆盖。实测 `run vfstest` 三轮 VFS 映射 **857–867ms**（改前 864–867ms，处于噪声范围），无收益；已回退并重建恢复 `usvfs_x64.dll`（usvfs 仓库工作区干净）。
- 改动（mo2-mod `d7edc70`，`organizercore.cpp` +7 行）：`beforeRun()` 构建 VFS 映射（大整合包实测约 0.85s）原本在 UI 线程静默阻塞，点击 Launch 后没有任何即时反馈；现在在 `updateMapping`/`updateForcedLibraries` 外包一个 RAII `WaitCursorScope`（`QApplication::setOverrideCursor(Qt::WaitCursor)`，离开作用域恢复，早于游戏启动/锁定遮罩），点击后立即出现等待光标。
- 验证：`MOApplication`/organizer 重编 DEP_OK；`run_vfstest.ps1` 走完整真实 `beforeRun → updateMapping → usvfsCreateProcessHooked` 链路：`MO2_EXIT=0 elapsed=3.05s`，虚拟文件读取 `OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31` 与 mod 源文件一致，`VFS mappings updated, linked 518 dirs and 5 files in 835ms`。
- zip 重打（07:13:37，142.1 MB，149,027,375 B）：`test_zip25` 全新解压两轮 `bad_lines=0`，`titleAt` 1.92s（首次冷启动）/ **0.53s**（热）。
- 提交：mo2-mod `d7edc70`；workspace 报告同步。

### 阶段 6 更新 21：下载列表刷新延后到窗口稳定后（2026-12-27 清晨）

- **启动期刷新线程数试验（无收益，已回退）**：当前 6 核/12 线程 CPU 上 Rust  refresher 启动期用 16 线程（`min(hw*4/3,16)`），尝试在 `!uiReady` 时降到 12/8 线程（环境门控 `MO2_STARTUP_THREADS`，各 2 轮）：`MainWindow setup` 198–247ms（默认）/ 203–229ms（12）/ 209–215ms（8）无稳定收益，且 `DirectoryRefresher::refresh()` 从 355–366ms 拉长到 374–402ms / 408–411ms、刷新完成距首帧更晚（+105ms → +167ms）；已回退，保持 16 线程 + 启动期 BELOW_NORMAL 优先级。
- 细分发现：`DownloadsTab::update()` 启动时用 `QTimer::singleShot(0)` 调 `DownloadManager::refreshList()`，其收尾 `endDisableDirWatcher()` 的 `processEvents()` 恰好与首帧绘制在同一轮事件循环，使 `DownloadManager::refreshList()` 计时 50–52ms，首帧距 `show` 结束 22–32ms；下载页启动时是隐藏页。
- 改动（mo2-mod `43ce63d`，`downloadstab.h/.cpp` + `mainwindow.cpp`，+23/-5 行）：
  - 启动刷新由 0ms 延后到 **+600ms**，并新增 `DownloadsTab::refreshIfNeeded()`（带 `m_ListLoaded` 一次性标记，避免重复刷新）；若用户在延时前切到 Downloads 标签页，`MainWindow::on_tabWidget_currentChanged` 立即调用 `refreshIfNeeded()`；手动刷新按钮 `refresh()` 仍强制刷新。
  - 实测：`MainWindow first paint` 距 `show` 结束变为 **18–21ms**（两轮）；`DownloadManager::refreshList()` 在 +0.5–0.6s 变为 **0ms**（`ext 0.2 ms, meta 0.2 ms, walk 0.3 ms`）；`deferred column widths computed` 96–105ms；`error_lines=0`。
- zip 重打（07:21:16，142.1 MB，149,027,711 B）：`test_zip26` 全新解压两轮 `bad_lines=0`，首次冷启动 `titleAt` 4.45s（Defender 扫描新 exe 抖动），直接复测热启动三轮 **0.51 / 0.53 / 0.55s**。
- 提交：mo2-mod `43ce63d`；workspace 报告同步。

### 阶段 6 更新 22：Version 列快速 sizeHint（首帧后列宽任务 99ms → 12–20ms）（2026-12-27 清晨）

- 逐列拆解首帧后延迟列宽任务（临时 `VIEWPROF col` 日志，已移除）：col1 Flags 0.9ms、col2 Conflicts 0.8ms、col4 Category 1.9ms、**col7 Version 91.6ms**、col9 Priority 3.7ms，合计 99ms——Version 列占 92%。
- 根因：`QItemDelegate::sizeHint`（`ModListVersionDelegate` 继承它）会调用 `index.data(Qt::DecorationRole)`，`ModList::data` 对 Version 列按 `updateAvailable/downgradeAvailable/version().scheme()==SCHEME_DATE` 每次新建 `QIcon` 资源对象；778 行约 85ms。临时跳过 DecorationRole 后 col7 即从 91.6ms 掉到 6.1ms，证明它才是热点（文本布局本身很便宜）。
- 改动（mo2-mod `a08423d`，`modlistversiondelegate.h/.cpp` +103/-1 行）：
  - 重写 `ModListVersionDelegate::sizeHint`：行高查询（`option.rect.width() < 0`）仍走基类精确 Metrics；列宽查询用 delegate 成员预缓存的三个 `QIcon`（`update_available` / `warning` / `version_date`），按与 `ModList::data` 相同的 `ModInfo` 条件选取并取 `actualSize`；文本宽度用与 `QItemDelegate::textRectangle` 等价的单行 `QTextLayout::naturalTextWidth()`（注意 `QFontMetricsF::horizontalAdvance` 在部分字符串上会小 1–3px，不能用）；边距公式保持 `4*margin + icon.width + 2*margin`。
  - 临时 `MO2_VERIFY_VERSION_HINT` 逐行对比基类 `QItemDelegate::sizeHint`：**0 处差异**（校验代码已移除）。
- 实测：Version 列扫描 **91.6ms → 5.2ms**；`deferred column widths computed` **96–105ms → 12–20ms**（三轮 20/12/16ms）；`allowListResize widths` 不变：`modList=[263,120,80,0,64,0,0,159,0,53,0]`、`espList=[322,40,53,74]`；`error_lines=0`。
- 本轮其他无效尝试（均已回退）：启动期 Rust 刷新线程降到 12/8（主窗口无稳定收益，刷新 355–366ms 变慢到 408–411ms）；延迟列宽各列顺序把 Version 提前（98–105ms 无改善）。
- zip 重打（07:36:55，142.1 MB，149,028,808 B）：`test_zip27` 全新解压两轮 `bad_lines=0`，首次冷启动 5.14s（Defender 扫描新 exe），第二轮热启动 **0.55s**。
- 提交：mo2-mod `a08423d`；workspace 报告同步。

### 阶段 6 更新 23：启动后半段与游戏启动阶段细分（2026-12-27 清晨，仅测量无代码改动）

- 字体预热 + 下载刷新后延 + Version 快速 sizeHint 之后，用 `MO2_EVENTPROF` 复核 `show()` 的事件分解（临时环境钩子已有，无需改代码）：
  - `pre-showEvent` 归因 11.4ms / 505 事件（Resize 7.3ms x116、ShowToParent 2.2ms x73、Show 1.1ms x84）；
  - `MainWindow::showEvent` 各段合计约 16ms（readSettings 7ms、settings-restore+nxm 4ms、logList 4ms、其余 0–1ms）；
  - 剩余最大间隙 41.1ms 归因于 `Show` 事件 on `QWidgetWindow/MainWindowWindow`（Windows 原生窗口显示/激活路径），不是应用层循环；窗口 `show` 整体 36–71ms（多数 40–60ms），首帧在 show 返回后 18–21ms 绘制。
- 游戏启动阶段临时计时（`PRPROF`，已移除；CLI `run vfstest` 走真实 `beforeRun → updateMapping → usvfsCreateProcessHooked` 链路）：
  - `beforeRun 1224.0 ms` = CLI 无 splash 时等待初始目录刷新（~380ms）+ `VFS mappings updated ... 830ms` + 保存/插件回调/构建映射列表合计约 14ms；
  - `checkSteam/checkBlacklist/adjustForVirtualized`（checks）5.1ms；`startBinary`（CreateProcessW + 注入 + context 写入）4.1ms；
  - 虚拟文件读取仍为 `OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`，`MO2_EXIT=0`，总耗时 2.99s。
  - 结论：GUI 点击 Launch 时目录刷新已完成，点击到游戏进程创建的主要阻塞就是 VFS 映射 830ms（已由等待光标覆盖），其余检查/启动合计 <10ms；后续要继续提升游戏启动速度只能深挖 USVFS 共享内存树构建（188k 节点约 4–5 次共享内存分配/节点），本轮未做结构性改动。
- 源码与 mo2-mod `a08423d` 完全一致（`processrunner.cpp` 等临时改动已还原重编，无 PRPROF/VIEWPROF/CTORPROF 残留，`error_lines=0`，`deferred column widths 17ms`）；便携 zip 保持 07:36:55 版（142.1 MB，149,028,808 B，`test_zip27` 热启动 0.55s）。

### 阶段 6 更新 24：meta.ini 版本号解析移到预读线程（2026-12-27 清晨）

- 细分 `ModInfo::updateFromDisc` 的 create 阶段（临时日志，已移除）：`dirs 1ms, pre 30–34ms, createFrom 42–48ms, treeJoin 0ms`；`applyPreReadMeta` 占 `createFrom` 的 26.8ms/700 个 mod（日期解析 0.7ms、分类+其余 0.4ms），其余 ctor 3.2ms。
- 根因：`m_Version.parse(versionString)`、`m_NewestVersion = pre.newestVersion`、`m_IgnoredVersion = pre.ignoredVersion` 三处 `VersionInfo::parse` 每次都新建并编译一个 `QRegularExpression`（约 30µs/mod × 3），在主线程串行花了约 24ms。
- 改动（mo2-mod `295d8e6`，`modinforegular.h/.cpp`，+12/-5 行）：`ModInfoPreRead` 的 `versionString/newestVersion/ignoredVersion` 三个字符串改为已解析的 `MOBase::VersionInfo` 值；`preReadMeta` 在 10 个工作线程里读取字符串并构造 `VersionInfo`；`applyPreReadMeta` 直接拷贝三个值。
- 实测（V3test，三轮）：\`updateFromDisc parts: create\` **76–89ms → 65–79ms**（干净轮 65/72ms，系统抖动轮 99ms）；\`ModInfo::updateFromDisc()\` **83–97ms → 72–79ms**；\`OrganizerCore setup\` **94–110ms → 84–93ms**；\`allowListResize widths\` 不变（\`modList=[263,120,80,0,64,0,0,159,0,53,0]\`、\`espList=[322,40,53,74]\`）；\`deferred column widths computed\` 18–25ms；\`error_lines=0\`。
- 其他试验（均已回退/仅诊断）：把 fileTree 预取线程从 4 调到 6/8/12 在预解析后仍无收益且波动更大；临时跳过 meta.ini 解析能把 pre 阶段从 30ms 降到 9ms，但 createFrom 因树预取并发争用涨到 66ms，总 create 只省 ~5–7ms，未改写 QSettings 解析（meta.ini 含引号/转义/数组/QVariant 复杂格式，替换风险高于收益）。
- zip 重打（07:56:11，142.1 MB，149,029,162 B）：\`test_zip28\` 全新解压两轮 \`bad_lines=0\`，首次冷启动 9.02s（新 exe 的 Defender 扫描抖动），第二轮热启动 **0.55s**。
- 提交：mo2-mod \`295d8e6\`；workspace 报告同步。

### 阶段 6 更新 25：splash PNG 后台解码（2026-12-27 清晨）

- 字体预热、meta 预解析等之后，`MOSplash` 构造里 `QPixmap(splashPath)` 的 PNG 解码仍是 `splash timing: pixmap 13–15ms` 的主线程阻塞；splash 构造发生在 `MainWindow` 创建之前，属于关键路径。
- 改动（mo2-mod `45ec4af`，`moapplication.h/.cpp`，+38/-4 行）：在 `MOApplication::setup()` 读完设置后起后台线程，用 `QImage(splashPath)` 解码实例目录的 `splash.png`（仅当 `useSplash()` 且文件存在）；`setup()` 返回前 join；`MOSplash` 增加可选预解码参数，路径匹配且图像有效时用 `QPixmap::fromImage()`，路径不一致时回退原 `QPixmap(splashPath)`；保留 `MO2_NO_SPLASH_WARM` 环境开关用于 A/B。
- 实测（三轮交替 A/B）：`splash timing: pixmap` **13–14ms → 3–4ms**；日志起点到 `window show timing` **538–539ms（预热） vs 548–563ms（关闭）**；到 `MainWindow first paint` **559–560ms vs 561–579ms**（净省约 7–10ms）；视觉渲染与原来一致（`QPixmap::fromImage(QImage(path))` 与 `QPixmap(path)` 同源），`error_lines=0`、列宽基线不变。
- 其他试验（已回退）：把 fileTree 预取线程块提前到 meta 预读之前并行启动（`create` 65–80ms vs 原 65–79ms，无收益，CPU 争用抵消重叠）；`treeWorkers` 6/8/12 无收益；`preReadMeta` 跳过缺失 meta.ini 只能省约 1–3ms，自定义 INI 解析器评估后因 QSettings 转义/数组/`@Variant` 复杂度过高未采用。
- zip 重打（08:03:32，142.1 MB，149,029,909 B）：`test_zip29` 全新解压两轮 `bad_lines=0`，`titleAt` 1.96s（首次冷启动）/ **0.54s**（热）。
- 提交：mo2-mod `45ec4af`；workspace 报告同步。

### 阶段 6 更新 26：fileTree 预取线程 4 → 8（2026-12-27 清晨）

- 细分（临时日志，已移除）：`pre ~38–42ms, createFrom 16–17ms, treeJoin 10.6–12ms`（4 线程）——VersionInfo 预解析后主线程 `createFrom` 只剩 ~16ms，树预取尾部成为 create 阶段瓶颈。
- 改动（mo2-mod `2db0072`，`modinfo.cpp`，将 `treeWorkers` 上限 4 → 8）：实测 4 线程 `pre 38–42 / createFrom 16–17 / treeJoin 11ms`，8 线程 `pre 39–42 / createFrom 20–23 / treeJoin 1.3–3.7ms`（主线程被争用慢约 5ms，但尾部等待省约 9ms，净省 4–6ms）：
  - `updateFromDisc parts: create` 4 线程 68–72ms → 8 线程 **62–68ms**；`ModInfo::updateFromDisc()` 75–77 → **70–76ms**；`OrganizerCore setup` 88–91 → **83–93ms**；列宽基线不变，`error_lines=0`。
- 其他试验（均已回退/仅诊断）：pre-read 工作线程从设置值 10 提到硬件线程 12（`pre 38–46ms` 无收益，QSettings/IO 已饱和）；跳过无 meta.ini 的 119 个 mod 的 QSettings（`pre 38–44ms` 无收益，额外 stat 抵消）；把树预取提前到 meta 预读前并行启动（create 65–80ms 无收益）；自定义 INI 解析器因 `@Variant` 颜色占 469/659 文件且转义/数组复杂未做。
- zip 重打（08:14:23，142.1 MB，149,029,667 B）：`test_zip30` 全新解压两轮 `bad_lines=0`，冷启动 1.99s，直接复测热启动三轮 **0.57 / 0.58 / 0.60s**（脚本内第二轮 0.66s 属负载波动）。
- 提交：mo2-mod `2db0072`；workspace 报告同步。

### 阶段 6 更新 27：meta.ini 快速解析试验（无收益，已回退；无代码改动）（2026-12-27 清晨）

- 动机：meta 预读 38–42ms 中 QSettings 占约 25–30ms，尝试用自写 INI 读取器替代 QSettings：实现 `metaReadLine`/`metaUnescapeKey`/`metaUnescapeValue`（按 Qt 6.7.1 `qsettings.cpp` 的转义、引号、`\xHH`、八进制、`@Variant` 规则）在 `preReadMeta` 中解析 `[General]`/`[installedFiles]`/`[Plugins]`，对列表值、嵌套插件组、未知 `@` 值回退 QSettings。
- 校验（临时 `MO2_VERIFY_META_FAST`）：V3test 全部 697 个 meta.ini 走快速路径，其中 641 个与 QSettings 结果逐字段完全一致；其余 56 个仅 `nexusLastModified` 字段不一致，原因是该键缺失时两边分别调用 `QDateTime::currentDateTimeUtc()`（毫秒级当前时间不同），带该键的 641 个文件均一致；说明解析器语义正确。
- **但性能无收益**：临时细分 `CREATEPARTS` 显示 fast parser 下 `pre 33–35ms`（原 QSettings 38–42ms），`updateFromDisc create 59–75ms`（原 62–68ms），净节省在噪声内；原因：预读耗时主要是 **打开并读取 697 个 meta.ini 文件**（Defender 实时扫描/文件打开约 25ms wall，10 线程也无法再并行），而不是 QSettings CPU 解析；此前“完全不读 meta 文件”对照 `pre=9ms` 也印证这一点。
- 结论：快速解析器已全部回退（恢复 mo2-mod `2db0072` 源码），临时日志/校验代码清除；构建后 `updateFromDisc create 59ms`、`OrganizerCore setup 79ms`、列宽基线一致、`error_lines=0`。若后续继续压缩这 25ms，只能做跨进程缓存（按 meta.ini mtime/size 持久化快照）或延迟加载元数据，收益约 20ms 但会引入缓存失效与额外文件，本轮未采用。
- 便携 zip 保持 08:14:23 `test_zip30` 版（142.1 MB，149,029,667 B）。

### 阶段 6 更新 28：meta.ini 持久化原始内容缓存 + 快速内存解析（2026-12-27 清晨）

- 背景：更新 27 证明 `preReadMeta` 的 35–40ms 主要是**打开/读取 ~700 个 meta.ini**（Defender/IO），而非 QSettings CPU 解析；因此改为持久化原始字节缓存，暖启动时不再打开这些文件。
- 改动（mo2-mod `fa18b42`，`modinforegular.h/.cpp` + `modinfo.cpp`，+615/-10 行）：
  - 缓存文件 `<dataDir>/mod_meta_cache.dat`（QSaveFile 原子写入 + QDataStream，版本化魔数；本 V3test 数据 1,308,118 B），条目以清理后的 mod 路径为键，保存 `meta.ini` 的 mtime(ms)+size 与原始字节；仅文件缺失、mtime 或 size 变化时重读并在下次保存时更新；暖启动无变化时不再写缓存文件。
  - `ModInfo::updateFromDisc` 在预读线程启动前 `loadMetaIniCache(dataDirectory)`，线程 join 后 `saveMetaIniCache`（失败则保持原路径）。
  - 新增与 Qt 6.7.1 `qsettings.cpp` 语义对齐的内存 INI 解析器（行拆分/引号/`\xHH`/八进制/`@Variant` 无效颜色/`%XX`/`%UXXXX` 键转义/数组与 Plugins 组），只用于缓存命中/首次读取成功解析的文件；列表值、嵌套插件组、未知 `@` 值等一律回退 QSettings（安全兜底）。
  - 校验：临时 `MO2_VERIFY_META_FAST` 逐字段对比 QSettings，冷启动与暖缓存两次均 0 处不一致（覆盖 V3test 全部 meta.ini，含预读线程重复调用 807 条记录）；校验代码已移除。
- 实测 A/B（三轮交替，V3test）：
  - 无缓存（冷）：`updateFromDisc create` 69 / 69 / 72ms，`OrganizerCore setup` 88 / 93 / 92ms；
  - 有缓存（暖）：`create` 60 / 58 / 65ms，`setup` 83 / 80 / 86ms（清理验证代码后单轮 `create 55ms / updateFromDisc 61ms / setup 75ms`）；
  - 列宽基线不变，`error_lines=0`。缓存文件不包含在交付 zip 中（运行时首次启动生成）。
- zip 重打（08:41:23，142.1 MB，149,044,651 B）：`test_zip31` 全新解压两轮 `bad_lines=0`，冷启动 4.78s（Defender 扫描新 exe），第二轮热启动 0.60s。
- 提交：mo2-mod `fa18b42`；workspace 报告同步。

### 阶段 6 更新 29：单遍目录枚举查找 BSA/BA2（2026-12-27 清晨）

- 背景：预读阶段对每个 mod 目录执行两次通配符扫描（`FindFirstFileW("*.bsa")`、`"*.ba2"`），目录项多时两次遍历整个目录索引；改为一次 `FindFirstFileW("*")` 枚举根目录并对文件名做大小写不敏感 `.bsa`/`.ba2` 后缀过滤，再按原逻辑排序。
- 改动（mo2-mod `d062f13`，`modinforegular.cpp`，+7/-3 行）+ 缓存命中路径保留。
- A/B 实测（暖缓存，V3test，两轮交替）：`PREREAD` 41.2/30.7ms → **28.6/26.6ms**；`updateFromDisc create` 56–67ms → **51–55ms**；清理后单轮 `updateFromDisc 58ms / OrganizerCore setup 71ms / window show 41ms`；列宽基线不变、`error_lines=0`。
- 交付缓存卫生：测试生成的 `mod_meta_cache.dat`/`.bak` 已移出 `install\bin` 到 `qtprobe\cache_backup`，不进入 zip；运行时首次启动自动创建。
- zip 重打（08:45:47，142.1 MB，149,044,965 B）：`test_zip32` 全新解压两轮 `bad_lines=0`，`titleAt` 1.94s（首次冷启动）/ 0.66s（热）。
- 提交：mo2-mod `d062f13`；workspace 报告同步。

### 阶段 6 更新 30：archive 列表纳入 meta 缓存 v2（2026-12-27 清晨）

- 在更新 28/29 的 `mod_meta_cache.dat` 基础上把每个 mod 的 `archives`（BSA/BA2 列表）与 `archivesComputed` 一并缓存，并把 mod 目录 mtime 纳入校验（与 `meta.ini` mtime/size 同时匹配才命中）；命中时直接使用缓存 archive 列表，跳过 `FindFirstFileW("*")` 扫描；任一 mtime/大小变化即重读/重扫并更新缓存。缓存格式升到 v2，旧 v1 文件安全失效重写。
- 改动（mo2-mod `16a6c19`，`modinforegular.cpp`，+56/-65 行）；冷启动单轮 `create 67ms` 后暖启动 `51–54ms`，`updateFromDisc 57–61ms`，`OrganizerCore setup 71–75ms`；清理后单轮 `create 51ms / updateFromDisc 57ms / setup 72ms`；`allowListResize widths` 不变，`error_lines=0`；暖启动后缓存文件不再重写。
- 交付卫生：测试生成的 `mod_meta_cache.dat` 等已移出 `install\bin` 到 `qtprobe\cache_backup`，不进入 zip；运行时首次启动自动生成。
- zip 重打（08:49:59，142.1 MB，149,046,386 B）：`test_zip33` 全新解压两轮 `bad_lines=0`，`titleAt` 2.00s（首次冷启动）/ 0.65s（热）。
- 提交：mo2-mod `16a6c19`；workspace 报告同步。

### 阶段 6 更新 31：meta 缓存后台预加载与插件加载并行（2026-12-27 清晨）

- 把 `mod_meta_cache.dat` 的读取/反序列化从 `updateFromDisc` 主线程移到后台线程：`MOApplication::setup()` 读完设置即 `startMetaIniCacheLoad(QFileInfo(settings.paths().mods()).absolutePath())`，与插件加载（~125ms）并行；`updateFromDisc` 在启动预读线程前用 `ensureMetaIniCacheLoaded` join，`~MOApplication` 兜底 `waitMetaIniCacheLoad()` 防止提前退出时残留可 join 线程。
- 改动（mo2-mod `91d89a3`，`modinforegular.h/.cpp` + `modinfo.cpp` + `moapplication.cpp`，+63/-2 行）；缓存 v2 内容不变（`meta.ini` 原始字节 + archive 列表 + mod 目录 mtime 校验），冷启动首次仍会写缓存。
- 实测（V3test 暖缓存）：`updateFromDisc create` **50–54ms**（个别负载抖动 93ms），`OrganizerCore setup` **64–77ms**（此前 71–75ms 基准）；冷启动首轮 `create 66ms / setup 85ms`，缓存生成 1,345,779 B 后次轮 `create 52ms / setup 74ms`；列宽基线不变、`error_lines=0`。
- 交付卫生：测试生成的 `mod_meta_cache*` 已移出 `install\bin` 到 `qtprobe\cache_backup`，不进入 zip。
- zip 重打（08:54:09，142.1 MB，149,046,828 B）：`test_zip34` 全新解压两轮 `bad_lines=0`，`titleAt` 2.00s（首次冷启动）/ **0.54s**（热）。
- 提交：mo2-mod `91d89a3`；workspace 报告同步。
### 阶段 6 更新 32：VFS 映射 840ms → ~545ms：节点数据移动构造 + 枚举/插入流水线（2026-12-27 清晨）

- 背景（游戏启动链路，CLI `run vfstest` 走真实 `beforeRun → updateMapping → usvfsCreateProcessHooked`，V3test 518 个目录映射 / 200,107 条目）：本轮开始 VFS 映射 **838–840ms**（历史上 2702ms → 阶段 4 更新 1–5 已降到 ~865ms）。给 USVFS 批量 API 临时加两阶段计时（已移除）得到：并行枚举 82–87ms，串行插入 723–742ms；插入内部再细分（`addChildNode` 统计，已移除；200,625 次调用、新节点 194,322、替换 2,825、保留 3,478）：key 51ms、emplace 182ms、createSubNode 409ms、link 54ms；其中 createSubNode 内 `createData` 103ms、节点构造 279ms——`DirectoryTree` 构造函数按 `const NodeDataT&` 接收临时 `RedirectionData` 后又拷贝构造 `m_Data`，每个新节点对共享内存字符串做了两次「分配+拷贝+释放」。
- 改动 1（usvfs `d7c4be2`，`directory_tree.h` + `tree_container.h`）：`DirectoryTree` 构造参数改按值 `NodeDataT data` 并 `m_Data(std::move(data))`；`createSubNode` 先 `createData` 到局部变量再 `std::move` 传入 `construct<TreeT>(anonymous_instance)`。A/B：`createSubNode` **409ms → 193ms**（data 103→75ms、ctor 279→108ms），批量插入 723–742 → 493–502ms，VFS 映射 **838–840 → 602–616ms**（约 -230ms，-27%）；`OPEN_OK` 不变。
- 改动 2（同一提交，`usvfs.cpp` 批量 API）：原「全部并行枚举（~80ms）→ 按请求顺序串行插入」改为流水线：工作线程按 `next` 顺序枚举请求并置 `ready[idx]`（release），主线程按请求顺序等待 `ready[i]`（acquire）后立即插入已枚举请求（保持覆盖优先级/顺序语义）；`ThreadJoiner` RAII 保证异常/重试时回收线程；`bad_alloc` grow 重试逻辑保留。实测主线程等待合计 **0–1ms**（枚举完全被隐藏），批量 573–583 → 528–534ms，VFS 映射 **602 → 557–563ms**；清理计时埋点后最终 **535–558ms**（三轮 541 / 558 / 535ms），全链路 `MO2_EXIT=0 elapsed=2.45–2.74s`，`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31` 一致。
- 改动 3（mo2-mod `1543a6a`，`usvfsconnector.cpp`）：`updateMapping` 原先无条件构造 `QProgressDialog`（常规 <2048 映射时根本不显示、也不进事件循环，却要构造/销毁带样式表的对话框）；改为仅在 `showProgress` 分支内构造。与流水线合计后 updateMapping 总耗时 535–558ms（batch API 528–534ms + 其余约 10–25ms）。
- 无效试验（均已回退）：①树名比较器 ASCII 快路径（内联折叠比较，非 ASCII 回退 `_strnicmp`）：emplace 169 → 176–178ms，无收益（瓶颈是共享内存树随机访问缓存缺失/节点分配）；②用 `std::atomic` 自旋进程间互斥锁族替换 `rbtree_best_fit` 的 Win32 `interprocess_mutex`（`shared_memory.h` 临时改回 `bi::mutex_family`）：映射 604–616ms，与 602ms 持平，无收益（保留原 Win32 锁以免跨进程崩溃时自旋死锁风险）；③USVFS 文件节点并行插入（更早已回退）。
- 正确性：三轮 `run_vfstest.ps1` 全过（V3test 虚拟路径读回 mod 源文件前 16 字节，mod 源文件物理 Data 不存在）；覆盖顺序与 `usvfsVirtualLinkDirectoriesStatic` 原顺序一致（同一请求顺序、同一 `overwriteDirs` 语义）；USVFS 构建 `BUILD_EXIT=0`、organizer `DEP_OK`；GUI 启动探针无回归（`updateFromDisc create 52ms / updateFromDisc 59ms / OrganizerCore setup 70ms / splash 51ms / MainWindow setup 222ms`，刷新 185,408 文件 357.4ms）。
- 同步：usvfs 本地提交 `d7c4be2`；mo2-mod `1543a6a`；`patches/usvfs/src/shared/directory_tree.h`、`tree_container.h`、`src/usvfs_dll/usvfs.cpp` 已同步。
- zip 重打（09:17:35，142.1 MB，149,047,368 B）：`test_zip35` 全新解压两轮 `X_EXIT=0`、`bad_lines=0`，`titleAt` 2.01s（首次冷启动）/ **0.55s**（热）；zip 内 `usvfs_x64.dll` 为 09:14:33 新构建（1,978,368 B），无 `mod_meta_cache`。
### 阶段 6 更新 33：后台预热 QMimeDatabase，setupUi 147ms → 22ms（2026-12-27 清晨）

- 背景：MIME 预热前 `MainWindow ctor setupUi` 占 129–148ms，是启动链路最大单块。给生成的 `ui_mainwindow.h` 临时加分步计时（测完已用备份还原，源码与 mo2-mod 一致）定位到唯一热点：`actionAdd_Profile` 的 `icon2.addFile(":/MO/gui/profiles", ...)` 单次 **107–112ms**；前一行 `icon1.addFile(":/MO/gui/resources/system-installer.png")` 仅 0.3–0.4ms，其余 40+ 个图标合计约 20ms。
- 根因（Qt 6.7.1 `qtbase/src/gui/image/qicon.cpp` `QIcon::addFile`）：当图标`d`为空且路径**无扩展名**时，执行 `QMimeDatabase().mimeTypeForFile(info).preferredSuffix()` 按内容嗅探类型；`:/MO/gui/profiles` 是无扩展名 qrc 别名（实际为 32×32 PNG，`resources/contact-new.png`），首次调用会加载共享 MIME 数据库。独立探针（`qtprobe/iconprobe2/3`）：带 `.png` 扩展名首次 `addFile` 1.5ms（但 `QImageReader` 首次仍加载 imageformats 插件约 11ms），无扩展名首次 `mimeTypeForFile` **72.6–72.7ms**、随后 `addFile` 6.9–7.3ms；无扩展名直接 `addFile` 77.0ms。`QMimeDatabase` 为进程级 `staticQMimeDatabase()` 单例且全部操作持 `QMutex`（线程安全）。
- 改动（mo2-mod `da0e399`，`moapplication.h/.cpp`，+19 行）：`MOApplication` 新增 `std::thread m_MimeWarm`；`setup()` 读完设置/启动 meta 缓存与字体预热后起后台线程执行 `QMimeDatabase db; db.mimeTypeForFile(QFileInfo(":/MO/gui/profiles"))`（与插件加载、OrganizerCore setup 并行），析构时 join；保留 `MO2_NO_MIMEWARM` 开关用于 A/B。
- A/B 实测（V3test 热缓存探针，交替）：
  - 开启预热（3 轮）：`mime warm-up finished: image/png (png)` 在进入 MainWindow 前完成；`MainWindow ctor setupUi` **22 / 23 / 23ms**（原 129–148ms）；`doOneRun() MainWindow setup` **131 / 131 / 127ms**（原 222 / 232 / 243ms）；`plugins` 120–156ms（含背景线程竞争，关闭预热为 117–123ms）、`OrganizerCore setup` 68–72ms、`splash` 48–50ms。`window show` 因提前 100ms 进入 show、与后台 Rust 刷新线程重叠，单轮 38–67ms 有波动，整体净省约 90–100ms。
  - 关闭预热（`MO2_NO_MIMEWARM=1`，2 轮）：`setupUi` 148 / 129ms；`MainWindow setup` 245 / 204ms。
- 复核：`allowListResize widths` 基线不变（`modList=[263,120,80,0,64,0,0,159,0,53,0]`、`espList=[322,40,53,74]`），`deferred column widths computed in 16 ms`，`bad_lines=0`；`measure_startup.ps1` 输出 RUST `titleAt` 0.60 / 0.55s（C++ 对照 0.60 / 0.57s）；`test_zip36` 内用 20ms 轮询（原 100ms 轮询会把结果量化到 0.55s 档）三轮热启动 `titleAt` **0.451 / 0.459 / 0.459s**。
- 临时探针与备份：`ui_mainwindow.h` 计时标记已还原（`__mark` 检查为 false）；`qtprobe/iconprobe2.cpp/.exe`、`iconprobe3.cpp/.exe`、`uic_marks.txt` 仅留在 qtprobe。
- zip 重打（09:32:24，142.1 MB，149,048,408 B；`ModOrganizer.exe` 09:27:38）：`test_zip36` 全新解压两轮 `X_EXIT=0`、`bad_lines=0`，`titleAt` 1.89s（首次冷启动）/ 0.55s（热，100ms 轮询）；随后 20ms 轮询复测 0.451/0.459/0.459s。
- 提交：mo2-mod `da0e399`；workspace 报告同步。
### 阶段 6 更新 34：调查记录 + unmanaged 创建与文件树预取尾部重叠（2026-12-27 清晨）

- 本轮调查（临时计时/探针均已还原或只留在 qtprobe）：
  - Python 代理 init 约 67ms 细分（`GetTickCount64` 15.6ms 粒度 + 临时 marks，已还原；`plugin_python.dll` 重建还原 09:37:20，260,608 B）：`createPythonRunner` ≤15ms、`py::initialize_interpreter` ≤15ms、`import mobase` 约 31–47ms（最大头，含 PyQt6 QtCore/Gui/Widgets pyd 绑定加载）、`configure_python_logging` ≤15ms；`mobase` 导入依赖 PyQt6 类型注册，暂无可安全拆分点。
  - splash `activateWindow` 30ms 探针（qtprobe/splashprobe）：最小 Qt 探针同样 show 8ms + activate 28–33ms；不调用 activate 则 show 40.8ms，总时间不变，属 Windows/Qt 固有，无优化空间。
  - `updateFromDisc create` 细分（临时日志，已还原）：list 1.1–1.2、joinCache 0.2、preRead 24.9–26.0、cacheSave 0、createFrom 12.3–14.0、treeJoin 8.8–11.0、attach 0.1 ms。QFileInfo vs FindFirstFileW 探针（769 mods 单线程）：QFileInfo 18.3–20.5ms 快于 FindFirstFileW 24.0–25.3ms，不改 stat 路径。
  - MainWindow ctor 细分（临时日志，已还原）：`setupToolbar` 1ms、toggles 0ms、`TaskProgressManager::tryCreateTaskbar` 13.2–15.0ms（其中 `winId()` 原生窗口创建 18–20ms 量级、`CoCreateInstance(CLSID_TaskbarList)` 仅 0.9ms）。尝试把 tryCreateTaskbar 延后到首帧后（0ms 定时器）实测只省 COM 约 1ms（`winId` 移入 show），在噪声内且改变初始化时机，已回退（`mainwindow.cpp` 还原，toolbar 回到 14–18ms）。
- 改动（mo2-mod `492d6c5`，`modinfo.cpp` +27/-22）：`updateFromDisc` 中把 unmanaged（DLC/CC）ModInfo 创建从 `treeJoin` 之后移到 join 之前。此前 `createFrom` 结束后还要等树预取尾部 9–11ms，然后再串行 5–6ms 创建 unmanaged；现在这段主线程工作落在 join 等待内，理论确定省 5–6ms（join 等待 > unmanaged 时间）。创建顺序相对 regular mods 不变（regular 全部创建完才开始 unmanaged），ID/排序/覆盖语义不变；`updateFromDisc parts` 的 create 字段现包含 unmanaged（unmanaged 显示 0ms）。
- 验证：V3test 探针多轮 `bad_lines=0`，`mods=778`（与改前一致），列宽基线 `modList=[263,120,80,0,64,0,0,159,0,53,0]`、`espList=[322,40,53,74]` 不变，`deferred column widths computed 14–18ms`。**计时说明**：改动后实测遇到机器负载升高（`LoadPercentage 56%`，Endfield 等进程在跑），`updateFromDisc` 出现 59–111ms 抖动（改前安静时段 create 50–51 + unmanaged 5–6 = 55–57ms），未能取得干净 A/B；收益按结构分析为确定性 5–6ms，未在安静环境复核。
- zip 重打（09:52:10，142.1 MB，149,047,647 B；`ModOrganizer.exe` 09:49:30）：`test_zip37` 全新解压两轮 `X_EXIT=0`、`bad_lines=0`，高负载下 `titleAt` 2.53s（冷）/ 0.70s（热，100ms 轮询）。
- 提交：mo2-mod `492d6c5`；workspace 报告同步。
### 阶段 6 更新 35：splash 提前显示（UX：可见反馈提前约 190ms）（2026-12-27 清晨）

- 背景：此前 splash 在 `MOApplication::run()` 创建，要等 `plugins`（~120ms）与 `OrganizerCore setup`（~70ms）全部完成后才显示，从日志起点算约 260–290ms 内用户看不到任何窗口。
- 改动（mo2-mod `066bdbe`，`moapplication.h/.cpp`，+60/-10）：
  - `MOApplication` 新增 `std::unique_ptr<MOSplash> m_splash`；`setup()` 读完设置（`OrganizerCore::setGlobalCoreDumpType` 之后）就构造并显示 splash（`game=nullptr`，只使用实例目录自带 `splash.png`；无实例 splash 或 dataPath 与 appdir 不一致时自动跳过，保持原路径）。
  - 为不增加总耗时，在 `MOApplication` 构造函数里就投机启动后台线程解码 `<appdir>/splash.png`（便携实例 dataPath==appdir）；`setup()` 显示前 `join` 只用预解码好的 `QImage`（`pixmap 3 ms`，无同步解码）。dataPath 不一致时 setup 中旧的预解码分支会先 join 投机线程、清空并改解 dataPath 的 splash。
  - `run()` 复用 `m_splash`（没有则按旧逻辑带 game plugin 创建），`mainWindow.show()` 后关闭；`resetForRestart()` 关闭并释放；`MOSplash::isOpen()` 供失败回退；`getSplashPath()` 增加 `game != nullptr` 保护。MOSplash 的 QLabel/TopMost/半透明属性/居中/预解码路径完全未变（透明效果保持）。
- 实测（V3test 普通轮次，日志时间戳）：`splash timing` 出现在日志起点后 **63ms / 74ms**（改前同口径 01:39:07 轮为 263ms，此前多轮 260–330ms）；`pixmap 3 ms` 证明走预解码图、无额外 join 等待；`window show timing: ... splash close 1 ms`；`MainWindow ctor setupUi 16–20 ms`、`MainWindow setup 129 ms`（系统负载下）；`allowListResize widths` 基线不变、`bad_lines=0`。
- 说明：按设计总工作量不变（show/activate 47ms 只是前移，投机解码隐藏在 ctor→settings 之间），首帧时间不应增加；本轮首帧绝对值受机器负载影响波动大（472–977ms，`plugins` 110–198ms 抖动），未做 A/B 结论。新建 exe 首次运行仍有 Defender 冷扫描（首轮 splash@291ms、firstPaint@977ms）。
- zip 重打（09:57:45，142.1 MB，149,048,173 B；`ModOrganizer.exe` 09:55:39）：`test_zip38` 全新解压两轮 `X_EXIT=0`、`bad_lines=0`，冷启动 7.52s（新 exe Defender 扫描 + 负载），热启动 0.53s（100ms 轮询）；20ms 精确轮询三轮 0.559/0.705/0.567s（Load 28%，仅记录）。
- 提交：mo2-mod `066bdbe`；workspace 报告同步。
### 阶段 6 更新 36：unmanaged 重叠收益复核 + VFS 父节点缓存负结果（2026-12-27 清晨）

- **更新 34 复核（Load 34%，V3test 两轮）**：`updateFromDisc parts: create 52 / 51 ms, unmanaged 0 ms`，`ModInfo::updateFromDisc() 53 / 53 ms`，`OrganizerCore setup 66 / 66 ms`；改前安静时段为 `create 50–51 + unmanaged 5–6 = 55–57ms`、总 57–59ms。即把 unmanaged 创建移入 treeJoin 等待后净省 **约 4–6ms**，`mods=778` 不变，与结构分析一致。
- **VFS 负结果（已回退，usvfs 仍为 `d7c4be2`）**：尝试在 `usvfsVirtualLinkDirectoriesStaticBatch` 的插入循环中按 destination 缓存 `assertPathExists`/`findNode(bfs::path(parentW))`（518 个请求同 destination；每次 grow 重试重建缓存）。实测（Load 21–23%）基线 583 / 581ms，加缓存 584 / 564 / 584ms，无稳定收益；说明重复 path 分解/树查找开销可忽略。已 `git checkout` 还原 `usvfs.cpp` 并重编，`usvfs_x64.dll` 1,978,368 B，`run_vfstest` `MO2_EXIT=0`、`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`、映射 553ms。
- 本轮无新增代码提交；交付 zip 保持 09:57:45 版（149,048,173 B，含 `066bdbe` + `492d6c5` + usvfs `d7c4be2`）。
### 阶段 6 更新 37：VFS 映射空闲预建 + 启动时内容校验复用（点击 Launch 映射耗时 550ms → ~120ms）（2026-12-27 上午）

- 目标/机制：
  - 游戏启动前 `beforeRun()` 每次 `usvfsClearVirtualMappings()` + 串行插入重建 ~194k 节点约 550ms，是“点击 Launch → 游戏进程创建”剩余的 最大块。
  - USVFS（`b96650b`）新增：批量枚举时为每个请求累积 128-bit 内容签名（`nameU8 / linkTarget / parentSlot / isDir / inverse / inverseDest` 等字段），提供 `usvfsVirtualLinkDirectoriesStaticBatchSignature`（仅枚举+签名，不碰树）、`usvfsGetLastBatchSignature`（构建后签名）、`usvfsMappingGeneration`（树修改代次）；`TreeContainer` 在 `addFile/addDirectory/addChildNode/clear` 自增代次，`grow()/activateSHM` 新建共享块保留 `prev+1`，`maptracker` 的 `removeFromTree` 也自增，任何进程修改树都会使旧缓存失效。
  - mo2-mod（`9869b80`）：`UsvfsConnector` 缓存上次构建的完整 `MappingType`、树代次、目录内容签名的 `sum/xor`（分组无关：多批 dir batch 与扁平校验签名一致）；`updateMapping()` 若缓存 mapping 相同且代次未变，先调 `usvfsVirtualLinkDirectoriesStaticBatchSignature` 重枚举磁盘（~80–143ms），签名一致则跳过清空/插入直接复用（日志 `VFS mapping reused, validated 518 dirs and 5 files in Xms`）；映射/内容/代次任一变化或校验失败则照常 `usvfsClearVirtualMappings()` + 批量重建并刷新缓存。>2048 映射的进度框路径禁用缓存。
  - `OrganizerCore::prebuildVfsMapping()`：以当前 profile、customOverwrite="" 计算 `fileMapping()`（主线程几 ms）并交给 `UsvfsConnector::prebuildMapping()` 在 worker 线程构建；`MainWindow` 连接 `directoryStructureReady`（初始刷新完成、模组改动、游戏退出后的刷新）后延迟 300ms 触发。若 `getRunningUSVFSProcesses()` 非空（有游戏进程在用 VFS）则跳过，避免游戏运行时改树。`beforeRun` 调 `updateMapping` 时 `joinPrebuild()`（预建仍在跑则等其结束）并用 `m_UpdateMutex` 串行化。
  - 测试钩子：`MO2_VFS_PREBUILD_TEST_MS`（仅 CLI 验证用）在 `beforeRun` 先触发预建并 sleep 指定毫秒，让 `updateMapping()` 走校验复用路径。
- 验证：
  - CLI 正常路径（无预建缓存）：`VFS mappings updated, linked 518 dirs and 5 files in 556/575ms`（含枚举签名开销），`OPEN_OK`、`MO2_EXIT=0`。
  - 预建+复用（`MO2_VFS_PREBUILD_TEST_MS=1500`，两轮）：预建日志 `VFS mappings updated (prebuild) ... 570 / 664ms`（后台/空闲执行），随后 Launch `VFS mapping reused, validated 518 dirs and 5 files in 118 / 143ms`；`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`、`MO2_EXIT=0`。点击 Launch 到启动进程前的映射耗时从 ~550–575ms 降到 ~118–143ms（省约 430–450ms）。
  - 内容变化强制重建：预建完成后向 `install\bin\overwrite` 写入测试文件，Launch 校验失败 → 日志出现第二次 `Updating VFS mappings...` / `VFS mappings updated, linked 518 dirs and 5 files in 932ms`（无 reused），`OPEN_OK` 不变；测试文件已移出 overwrite（`qtprobe\vfs_hash_test.txt`）。
  - GUI 空闲预建自动触发（V3test 探针）：`directory refreshed`（02:16:49.799）→ 300ms 计时 → `Updating VFS mappings...`（50.118）→ `VFS mappings updated (prebuild) ... 672ms`（50.790）；`bad_lines=0`、列宽基线不变。
  - 说明/未验证：CLI 钩子用 sleep 模拟空闲等待，未做 GUI 实际点击 Launch 的自动测试（两者走同一 `prebuildVfsMapping → prebuildMapping → updateMapping` 路径）；游戏运行中 maptracker 改树触发代次递增的逻辑经代码审查（addFile/addDirectory/addChildNode/removeFromTree/clear/grow 保留+1），未用真实游戏进程触发验证。若用户在预建进行中点击 Launch，会等预建结束再校验（最坏约 650ms，接近原 550ms）；若预建后磁盘又变化，会多枚举一次再重建（约 +100ms）。`MO2_VFS_PREBUILD_TEST_MS` 仅测试钩子。
- zip 重打（10:19:07，142.1 MB，149,053,050 B；`ModOrganizer.exe` 10:15:30、`usvfs_x64.dll` 10:10:55）：`test_zip39` 全新解压两轮 `X_EXIT=0`、`bad_lines=0`，冷启动 4.06s（新 exe Defender 扫描）、热启动 0.48s（100ms 轮询）。
- 提交：usvfs `b96650b`；mo2-mod `9869b80`；workspace 报告与 `patches/usvfs/` 同步。
### 阶段 6 更新 38：空闲 VFS 预建延迟 300ms → 50ms（2026-12-27 上午）

- 动机：更新 37 的 VFS 预建原先在 `directoryStructureReady` 后 300ms 才启动（探针：首帧后 ~0.93s 起、~1.28s 完成），用户较快点击 Launch 时容易还在预建中（需要等待剩余预建再校验）。把触发延迟缩到 50ms，让预建更早完成，提高“点击 Launch 直接校验复用”的命中率。
- 改动（mo2-mod `6674287`，`mainwindow.cpp` +4/-2）：`directoryStructureReady` 的 `QTimer::singleShot(300 → 50)`；其余逻辑不变（有游戏进程运行时跳过、`updateMapping` 仍 join 预建并校验签名/代次，变化即重建）。
- 实测（V3test GUI 探针）：`directory refreshed, finishing up`（40.664）→ `Updating VFS mappings...`（40.810，+146ms；此前 +319ms）→ `VFS mappings updated (prebuild), linked 518 dirs and 5 files in 617ms`（41.428）；预建完成距首帧 40.418 为 **1.01s**（此前 1.28s）；`MainWindow setup 136ms`、`bad_lines=0`、列宽基线不变。
- zip 重打（10:22:22，142.1 MB，149,053,049 B；`ModOrganizer.exe` 10:21:21）：`test_zip40` 全新解压两轮 `X_EXIT=0`、`bad_lines=0`，冷启动 1.98s / 热启动 0.54s（100ms 轮询）。
- 提交：mo2-mod `6674287`；workspace 报告同步。
### 阶段 6 更新 39：后台预热线程先于提前 splash 启动（2026-12-27 上午）

- 背景：更新 35 把 splash 提前到 `setup()` 读完设置后显示，但当时 `meta 缓存 / 字体 / MIME` 三个预热线程排在 splash 的 show+activate（~50ms）之后才启动，字体预热因此延后 ~50ms，仍与 `OrganizerCore setup` 重叠。
- 改动（mo2-mod `bcc23c2`，`moapplication.cpp` 代码块重排，+17/-17）：把提前 splash 块移到 `startMetaIniCacheLoad / font warm / mime warm` 启动之后、旧的 splash 预解码块之前；三个后台线程与 splash 的 ~50ms show/activate 并行。非便携 dataPath 的路径匹配条件不变（仍走原预解码/run 内显示路径）。
- 实测（V3test 探针，第二轮正常启动）：`splash@~79ms`（settings 79ms）、`mime warm-up finished` 在插件早期完成、`font warm-up finished` 在插件结束前 ~24ms 完成（不再进入 OrganizerCore setup）；`plugins 123ms`、`updateFromDisc create 51ms`、`MainWindow setup 121ms`、**首个首帧距日志起点 439ms**（此前同负载 475ms）；`bad_lines=0`、列宽基线 `[263,120,80,0,64,0,0,159,0,53,0]` 不变。新建 exe 首轮仍受 Defender 冷扫描影响（firstPaint 659ms）。
- zip 重打（10:25:31，142.1 MB，149,053,156 B；`ModOrganizer.exe` 10:24:22）：`test_zip41` 全新解压两轮 `X_EXIT=0`、`bad_lines=0`，冷启动 1.88s / 热启动 0.47s（100ms 轮询）。
- 提交：mo2-mod `bcc23c2`；workspace 报告同步。
### 阶段 6 更新 40：nxm handler 注册延后到首帧后（2026-12-27 上午）

- 背景：showEvent 中 `registerAsNXMHandler(false)` 通过 `QProcess::startDetached` 启动 `nxmhandler.exe`，稳定占 4ms 首帧关键路径；它只刷新 `nxm://` 协议注册，旧注册在启动期间仍有效，UI 不依赖其结果。
- 改动（mo2-mod `da28586`，`mainwindow.cpp`）：把 `registerAsNXMHandler(false)` 改为 `QTimer::singleShot(200, this, ...)`，在首帧后执行；`restoreIndex` 保持原位。`showEvent settings-restore+nxm: 4ms → 0ms`。
- 实测（V3test 探针，第二轮正常启动）：`settings 66ms`、`plugins 116ms`、`updateFromDisc create 50ms`、`MainWindow setup 118ms`（`show 61ms`）、`firstPaint@407ms`（前一轮正常 410ms）、`bad_lines=0`、列宽基线不变；延迟 200ms 后 nxmhandler 正常启动（无 `failed to start nxm handler` 日志）。
- 清理后同步：E 盘根旧 test_zip41 移入归档；测试生成的 `_old_staging_v6_103841` 与 `ziptest42` 移入回收站，保持构建区整洁。
- zip 重打（10:38:52，142.1 MB，149,053,279 B；`ModOrganizer.exe` 10:37:37）：`test_zip42` 全新解压两轮 `X_EXIT=0`、`bad_lines=0`，冷启动 1.77s / 热启动 0.48s（100ms 轮询）。
- 提交：mo2-mod `da28586`；workspace 报告同步。
### 阶段 6 更新 41：main() 预先解码 splash + 无 splash 实例崩溃修复（2026-12-27 上午）

- 背景：早期 splash 在 setup() 显示前要 join 后台 QImage 解码，实测 settings 66ms 中约 20ms 是等待（splash 自身 pixmap 3 + show 9 + activate 34 ≈ 46ms）。在 MOApplication 构造函数里起线程仍晚于 QApplication 初始化的大部分时间。
- 改动（mo2-mod `eed3230` + `3e4f02c`）：
  - main.cpp 在构造 MOApplication/QApplication 之前调用 startEarlySplashDecode()（moapplication.h/.cpp 新增全局函数），用 GetModuleFileNameW 得到 exe 目录并归一化为正斜杠路径，后台线程解码 <appdir>/splash.png，与 QApplication 初始化并行；MOApplication 构造函数接管该线程（std::move 到 m_SplashWarm），setup() 中 join 后把解码结果移入 m_SplashPreloadImage；无 main() 预启动时保留旧构造函数内启动的后备路径。
  - **修复崩溃**：解压到干净实例（无 splash.png，走 plugin/default 资源回退）时进程 0xC0000005 且无日志。根因：startEarlySplashDecode() 对不存在的路径在 QApplication 之前启动 QImage(path)，其失败路径与 Qt 应用初始化竞态（CRT 调试标记改变调度后不复现）。修复：用 Win32 GetFileAttributesW 先检查 <appdir>/splash.png 存在且非目录，不存在就不启动解码线程，走原 getSplashPath 资源回退。
- 实测（V3test 普通轮次）：settings 66 → 45–47ms；splash timing 在日志起点后 **46–48ms**（原 67ms）；firstPaint 418 → 382–394ms；bad_lines=0、列宽基线不变；splash timing 仍为 pixmap 3–4ms（用预解码图），MOSplash 透明/置顶/居中行为未变。
- 附带试验（均已回退）：①plugin_python site_import=0：tryInit 65→62ms（~3ms），但可能影响第三方插件对 site/site-packages 的依赖，回退；已重建 runner.dll（10:41:54）并保持 plugin_python 源码与仓库一致（仅预存的 plugin_python_en.ts 改动）。②字体预热从 setup 移到 MOApplication 构造函数：启动相对时间不变（ctor→log 起点仅 ~2ms），无收益，回退。③VFS 校验签名细分：prep 0ms / enum 91ms（含哈希）/ sig 0ms，复用校验总耗时 = 签名枚举本身（ops/req 0ms），哈希合并开销很小，无额外 28ms 开销。
- 修复验证：无 splash 的干净实例（ziptest43 换新 exe、zip44 全新解压）两轮均正常启动；test_zip44（10:58:01，142.1 MB，149,054,081 B；ModOrganizer.exe 10:56:53）X_EXIT=0、bad_lines=0，冷启动 1.82s / 热启动 0.54s（100ms 轮询）。
- 提交：mo2-mod eed3230（提前解码）、3e4f02c（缺失 splash 竞态修复）；workspace 报告同步。清理：测试生成的 ziptest43/44 与 dist\_old_staging_* 移入回收站，test_zip42/43.ps1 与临时 qtprobe 探针/日志归档。
### 阶段 6 更新 42：回退提前解码（竞态修复）+ custom overwrite 预建匹配（2026-12-27 上午）

- **重要更正（更新 41 已回退）**：更新 41 的“main() 在 QApplication 之前启动 QImage 预解码”虽然能把 settings 降到 45ms、splash 提前到 46ms、firstPaint 降到 382–394ms，但压力测试发现**即使 splash.png 存在**，在 QApplication 构造之前于 worker 线程调用 QImage 仍会与 Qt 初始化竞态，CLI 连续运行 3 次中 2 次崩溃（0xC0000005 / 0xC0000374，且崩溃在日志创建前）。该方案（mo2-mod eed3230、3e4f02c）已全部回退到 `da28586` 的安全实现（QApplication 构造后由 MOApplication 构造线程解码、`QImage(path)` 自动格式）；此前 3e4f02c 的缺失路径保护随之移除（安全版不会对缺失路径起线程），update 35/37 的 getSplashPath 空 game 保护保留。
- 回退后实测（V3test 普通轮次）：`settings 61–66ms`、`splash timing` 日志起点后 **62–67ms**、`firstPaint 394–407ms`、`plugins 117–120ms`、`MainWindow setup 113–120ms`、`bad_lines=0`、列宽基线不变；CLI 正常/预建 hook 交替 4 轮全部 `MO2_EXIT=0`、`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`、无崩溃。
- **保留的新改进**（mo2-mod `fccf80a`）：`OrganizerCore::prebuildVfsMapping(const QString& customOverwrite = QString())` 接收 custom overwrite，`MainWindow` 触发空闲 VFS 预建时取当前选中可执行项 `ui->executablesListBox->currentText()` 在 profile 的 `custom_overwrites` 设置（与 ProcessRunner 相同逻辑）；这样配置了自定义写入目标 mod 的用户 Launch 时映射列表也能与预建一致，命中校验复用而不是完整重建。默认 V3test（无该设置）行为不变，GUI 探针 prebuild 604ms 正常。
- 其他回退/调查：①`plugin_python site_import=0` 仅省约 3ms 且有兼容性风险，已还原（runner.dll 10:41:54，源码干净）。②字体预热移到 MOApplication 构造函数无收益（~2ms 差），回退。③`QImage::load(path,"PNG")` 显式格式实测只是首次调用预热假象（首次 ~16ms、第二次 ~10ms，两种格式像素一致），无收益，回退。④图标探针：`ExtractIconExW` 仅 0.5–0.7ms/个，`refreshExecutablesList` 的 4.9ms 主要是首次 QComboBox/样式开销。⑤VFS 校验签名细分：prep 0ms / enum 91ms（含哈希）/ sig 0ms，无额外 28ms 开销。
- zip 重打（11:09:53，142.1 MB，149,053,561 B；`ModOrganizer.exe` 11:08:05）：`test_zip45` 全新解压（干净无 splash 实例）两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 3.9s（新 exe Defender 扫描）/ 热启动 0.71s（系统负载波动）。
- 提交：mo2-mod `fccf80a`（回退提前解码 + custom overwrite 预建）；workspace 报告同步。清理：`ziptest45` 与 `dist\_old_staging_*` 移入回收站，`test_zip44.ps1` 与临时探针归档，`qtprobe` 清空。
### 阶段 6 更新 43：VFS 内容签名瘦身（Launch 校验复用 115–116ms → ~107ms）（2026-12-27 上午）

- 背景：VFS 预建复用的校验耗时 115–116ms（安静 Load ~15%），其中签名枚举约 91–115ms。原 `batchHashEntry` 对每个条目逐字节哈希 `nameU8` + 完整 `linkTarget`（~80B）+ `inverseDest`（exe/dll），200k 条目约 16MB 字节被哈希；但 `linkTarget`/`inverseDest` 完全由请求根路径与父目录名称链确定，且 `UsvfsConnector` 另行逐项比较完整映射列表，重复哈希路径是冗余的。
- 改动（usvfs `d4fcf24`，`usvfs.cpp` +10/-6）：
  - `enumerateBatchRequest` 在枚举前把请求的 `source/dest/flags` 一次性并入该请求 128-bit 哈希种子（大小已含，不依赖空终止）；
  - `batchHashEntry` 只哈希 `nameU8`、`parentSlot`、`isDir/inverse` 标志与条目分隔符；条目数量/结构/父链/名称变化仍被 128-bit 签名检测。
- 实测（V3test，`MO2_VFS_PREBUILD_TEST_MS=1200`，Load ~15%）：
  - 改前校验复用 115 / 116ms；改后 **102 / 114 / 107ms**（典型 ~107ms，省约 5–10ms）。
  - 预建（batch 构建）同步受益：`VFS mappings updated (prebuild)` 554–578 → **531–533ms**。
  - 内容变化测试：预建 525ms 完成后向 `overwrite` 写入测试文件 → Launch 校验不一致触发完整重建（802ms），`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`；测试文件已移出。
  - CLI 正常/复用均 `MO2_EXIT=0`、`OPEN_OK`。
- zip 重打（11:12:41，142.1 MB，149,053,635 B；`ModOrganizer.exe` 11:08:05 安全版、`usvfs_x64.dll` 11:10 新签名）：`test_zip46` 全新解压干净实例两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 1.78s / 热启动 0.47s（100ms 轮询）。
- 提交：usvfs `d4fcf24`；workspace 报告与 `patches/usvfs/src/usvfs_dll/usvfs.cpp` 同步。清理：`ziptest46` 与旧 staging 入回收站，`test_zip45.ps1` 归档，日志归档，`qtprobe` 清空。
### 阶段 6 更新 44：VFS 校验改为“仅哈希枚举”（Launch 校验 107–115ms → 57–59ms）（2026-12-27 上午）

- 背景：更新 43 把签名条目哈希瘦身后校验仍 107–115ms；核查发现 `usvfsVirtualLinkDirectoriesStaticBatchSignature` 仍复用构建用 `enumerateBatchRequest`，会为 200,107 个条目分配并保存 `BatchLinkEntry`（`nameU8`/`linkTarget` 等约 40 万次堆字符串分配 + ~30MB 内存），而校验只需要哈希。
- 改动（usvfs `a20d0a8`，`usvfs.cpp` +182/-7）：
  - 新增“仅哈希枚举”路径 `hashBatchRequest → hashDirBatch → hashEnumEntry`：按与构建相同的相对句柄递归/遍历顺序，回调直接在栈缓冲 `char nameBuf[2048]` 做 UTF-16→UTF-8（ASCII/2/3/4 字节手写编码，遇到孤立代理回退 `WideCharToMultiByte`），检查跳过目录/后缀与 `shouldAddToInverseTree` 后直接 `batchHashEntryFields` 喂入请求哈希；不建 `BatchLinkEntry` 向量、不分配字符串。
  - 请求根 `source/dest/flags` 哈希抽成公共 `initRequestHash`，构建与校验共用；条目数改用 `BatchRequestData::hashEntryCount`（构建时 = entries.size()，校验时 = 计数）参与 `computeBatchSignature`，保证与构建路径签名字节级一致。
  - `usvfsVirtualLinkDirectoriesStaticBatchSignature` 的 worker 改调 `hashBatchRequest`。
- 实测（V3test，`MO2_VFS_PREBUILD_TEST_MS=1200`，三轮）：`VFS mapping reused, validated 518 dirs and 5 files in 57 / 58 / 59ms`（改前 107–115ms，约省 50ms）；`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`。
- 正确性：签名与构建路径一致（三轮复用均命中，含非 ASCII 文件名）；内容变化测试：预建 544ms 后向 overwrite 写文件 → Launch 校验不一致正常触发完整重建（769ms），`OPEN_OK` 不变；CLI 正常构建 534ms、`MO2_EXIT=0`。
- 其他小优化（mo2-mod `b1b3f74`，`mainwindow.cpp`）：`refreshProfiles()/addProfile()` 用 `ui->profileBox` 直接访问替代 `findChild<QComboBox*>("profileBox")` 对象树查找，`refreshProfiles 6 → 5ms`。
- zip 重打（11:18:35，142.2 MB，149,055,862 B；`ModOrganizer.exe` 11:14:55、`usvfs_x64.dll` 新仅哈希校验）：`test_zip47` 全新解压干净实例两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 6.07s（新 exe Defender 扫描 + 负载）/ 热启动 0.82s（100ms 轮询，负载波动）。
- 提交：usvfs `a20d0a8`；mo2-mod `b1b3f74`；workspace 报告与 `patches/usvfs/src/usvfs_dll/usvfs.cpp` 同步。清理：`ziptest47` 与旧 staging 入回收站，`test_zip46.ps1` 归档，日志归档。

### 阶段 6 更新 45：WIC 提前解码 splash（纯 OS API，settings 61–66ms → 47–48ms）（2026-12-27 上午）

- 背景：更新 39 之后 splash 已在 `setup()` 读设置后立即显示，但 `settings` 阶段仍有 61–66ms，其中约 16–22ms 是 `setup()` join 后台线程的 Qt `QImage` 解码（`QImage` 在 `QApplication` 之后首次调用有 ~16ms 一次性字体/插件预热开销，本身 PNG 解码仅 ~10ms）。更新 41 曾用 worker 线程在 `QApplication` 前直接调 `QImage` 提前解码，虽有效但被证实与 Qt 初始化存在竞态（间歇 `0xC0000005`/`0xC0000374`）已于更新 42 回退。
- 改动（mo2-mod `5c45e2e`，`moapplication.h/.cpp`、`main.cpp`、`src/CMakeLists.txt`）：
  - 新增纯 COM/WIC 的提前解码路径 `startEarlySplashDecode()`：worker 线程只用 `CoCreateInstance(CLSID_WICImagingFactory)` 解码 `<appdir>/splash.png`，输出 `GUID_WICPixelFormat32bppBGRA` 直通字节缓冲，**不调用任何 Qt API**。
  - `main.cpp` 在构造 `MOApplication` 之前调用 `startEarlySplashDecode()`，解码与 `QApplication` 初始化并行；`MOApplication` 构造函数接管线程（`m_SplashWarm = std::move(early.thread)`），`setup()` join 后用 `QImage(w,h,QImage::Format_ARGB32)` + 逐行 `memcpy` 包装为 QImage（Qt 侧仅内存拷贝）。
  - 健壮性：`GetFileAttributesW` 检查 `<appdir>/splash.png` 缺失/为目录时不起线程、走原资源回退；非便携 dataPath 路径不匹配时清理缓冲走旧路径；`src/CMakeLists.txt` 链接 `windowscodecs Ole32`。
- 探针验证：WIC 解码 8.4–9.8ms（Qt 首次 18.4–22ms）；两种路径输出像素逐字节一致（`diffBytes=0`，`same=1`）；WIC 线程与 `QApplication` 并发 5/5 稳定（`total=app=16.1ms`）。
- 实测（V3test，普通轮次）：`settings 61–66 → 47–48ms`；`splash timing` 日志起点后 62–67 → 47–49ms；`firstPaint` 正常轮 410–412ms（当前负载，plugins 128–135ms；安静时 pre-WIC 为 394ms，绝对值受负载影响）；`bad_lines=0`；CLI 正常/预建 hook 交替 6 轮全部 `MO2_EXIT=0`、`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`，无崩溃。
- zip 重打（11:23:28，142.2 MB，149,057,868 B；`ModOrganizer.exe` 11:21:48 WIC 版、`usvfs_x64.dll` 仅哈希校验版）：`test_zip48` 全新解压干净实例（无 splash.png 走资源回退）两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 2.58s / 热启动 0.57s（100ms 轮询，系统负载波动）。
- 提交：mo2-mod `5c45e2e`；usvfs 保持 `a20d0a8`；workspace 报告同步。清理：本轮日志归档 `install_logs_final6`、`wicbench*` 探针归档 `qtprobe_wicbench`、`vfs_lookup_result.txt(.old)` 归档、`dist\old_MO2-*.zip` 与 `test_zip47.ps1` 归档；`dist\_old_staging_v6_112317` 与 `ziptest48` 入回收站；`qtprobe`、`install\bin\logs`、`dist` 恢复整洁。

### 阶段 6 更新 46：Python 初始化与插件加载并行（plugins 128–135ms → 69–85ms）（2026-12-27 上午）

- 背景：`plugins` 阶段 128–135ms 中，`Python Proxy` 初始化（日志 `tryInit true→false`）占 65–72ms：`Py_InitializeFromConfig` 约 13–17ms，`import mobase`（含 `PyQt6.QtCore/QtGui/QtWidgets` 导入）约 35–50ms，以及流/日志配置。单独探针用审计钩子确认 `import PyQt6` 的包初始化里 `pkgutil.extend_path()` 会拉起 `pkgutil→typing→re` 约 25ms，`mobase` 导入约 35–60ms。
- 改动：
  - **PyQt6 包初始化精简**：MO2 自带 PyQt6 不是 setuptools 命名空间包，删去 `PyQt6/__init__.py` 中 `__import__('pkgutil').extend_path(...)` 一行（保留 `find_qt()`）；`build/python-3.12.3/Lib/site-packages/PyQt6/__init__.py` 与安装目录 `plugins/plugin_python/libs/PyQt6/__init__.py` 两处同步，补丁存 `patches/python/PyQt6/__init__.py`。该项单独收益未严格 A/B（改前/改后 `plugins` 都约 128–135ms），但与下面的并行化一起生效。
  - **plugin_python 提前初始化（`2ae5b33`）**：`runner.dll` 导出 `mo2PythonPreinitStart()`。被调用后启动 worker 线程，按与 `PythonRunner::initialize()` 相同的 isolated `PyConfig` 与搜索路径执行 `Py_InitializeFromConfig`，并接着在**该 worker 线程**完成 `__main__/sys/mobase` 导入与 `configure_python_stream/configure_python_logging`，最后 `PyEval_SaveThread()`，状态存入原子变量。`PythonRunner::initialize()` 只 `join` 该线程并返回结果；若 worker 未初始化成功则回退原有主线程初始化路径。worker 线程持有 CPython 的 main tstate，主线程之后的 Python 调用（`addDllSearchPath`、`load` 插件）走 pybind11 常规 `gil_scoped_acquire` 临时 tstate 路径。
  - **organizer 触发（mo2-mod `4b02fdf`）**：`MOApplication::setup()` 在 splash 显示后、`log and checks` 之前调用新增的 `startEarlyPythonPreinit()`：`LoadLibraryExW(plugins/plugin_python/dlls/runner.dll, LOAD_WITH_ALTERED_SEARCH_PATH)` 并调用 `mo2PythonPreinitStart()`；文件缺失/加载失败只记 debug 日志并回退原路径；`MO2_NO_PYPREINIT` 环境变量可关闭预初始化。
- 调试结论（避免重踩）：
  - 先尝试「worker 只做 `Py_InitializeFromConfig`，主线程用 `py::gil_scoped_acquire`/`PyGILState_Ensure` 做导入」：`PyGILState_Release` 会删除主线程临时 tstate，而 pybind11 TLS 仍保留该悬空指针 → 下一次 `gil_scoped_acquire`/`addDllSearchPath` 时 `python312.dll` 内 `0xC0000005`，更早还出现过 `0xC0000374`。
  - 再尝试 `PyEval_RestoreThread(worker tstate)` 交接到主线程：主线程 CPython gilstate TSS 未绑定，pybind11 内部 `PyGILState_Ensure` 会新建 tstate 并尝试在同线程重入已持有的 GIL → 死锁。最终改为 worker 完成全部 Python 初始化/导入与配置，主线程只 join。
  - 排障提示：预初始化崩溃后 `ModOrganizer.ini` 的 `PluginPersistance/Python%20Proxy\tryInit=true` 会残留，下次启动 `ProxyPython::init` 弹「Python Initialization failed」模态框，日志停在加载 `plugin_python.dll` 之后，看起来像卡死；将该键置回 `false` 并移走 `plugin_loadcheck.tmp` 即可恢复。
- 实测（V3test，连续 5 轮 GUI 探针）：`plugins` **69 / 78 / 71 / 72 / 85 ms**（改前 128–135ms，省约 50–55ms）；`settings` 54–68ms、`OrganizerCore setup` 65–72ms、`MainWindow setup` 80–138ms、Rust 刷新 339–446ms，`0 bad lines`；期间无任何崩溃事件/转储（事件日志里 0xC0000374/0xC0000005 均为修复前的 11:49–11:51）。
- CLI 验证（V3test，`run vfstest`）：正常 2 轮 `MO2_EXIT=0`、`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`、`loadPlugins 75/76ms`、`VFS mappings updated 546/553ms`；预建 2 轮（`MO2_VFS_PREBUILD_TEST_MS=1200`）预建 552/575ms、`VFS mapping reused, validated 518 dirs and 5 files in 59/59ms`、`OPEN_OK`、`MO2_EXIT=0`。
- zip 重打（11:58:34，142.5 MB，149,389,411 B；`ModOrganizer.exe` 11:46:08、新 `runner.dll`/patch 后 `mobase`、精简后的 PyQt6 `__init__.py`）：`test_zip49` 全新解压两轮 `X_EXIT=0`、`alive=True`、标题正常、`bad_lines=0`，冷启动 1.91s / 热启动 0.57s（100ms 轮询）。
- 提交：plugin_python `2ae5b33`；mo2-mod `4b02fdf`；usvfs 保持 `a20d0a8`；workspace 新增 `patches/plugins/plugin_python/src/runner/pythonrunner.cpp`、`patches/python/PyQt6/__init__.py` 并同步本报告。清理：`ziptest49` 与 `dist\_old_staging_v6_115823` 入回收站；旧 `old_MO2-*.zip`、`test_zip48.ps1`、`probe_startup_py.ps1`、`vfs_lookup_result.txt(.old)` 归档；`qtprobe` 探针归档 `qtprobe_pypreinit`；日志归档 `install_logs_final7`；`mod_meta_cache.dat` 归 `cache_backup`；崩溃 dmp 归档。
- 未验证/风险提示：未做 GUI 内交互（DDS 预览懒加载、BAIN Wizard 对话框仅验证到插件加载）；未在真实 V3 实例运行。PyQt6 模块现于 worker 线程导入（`QApplication` 已在主线程创建，Qt 对象仍只在主线程创建）；若个别 Python 插件出现线程亲和问题，可设 `MO2_NO_PYPREINIT=1` 关闭预初始化回退原路径。预初始化失败回退分支未人为触发测试；用户禁用 Python Proxy 时后台仍会预初始化解释器（无界面影响）。

### 阶段 6 更新 47：首帧期 UI 线程临时提权（首个窗口画面 ~413ms → ~365ms）（2026-12-27 中午）

- 背景：首帧前主线程（MainWindow 构造 → show → 首次 paint）与 16 线程 Rust 刷新器（低于普通优先级、运行在 12 逻辑核机器上）重叠；V3test 首帧时间存在明显抖动。
- 本轮试验与结论（均已回退无效项）：
  - 延迟 `tryCreateTaskbar()` 到首帧后：ctor 的 `toolbar` 从 14ms 降到 0ms（其中 13ms 是 `winId()` 提前创建原生窗口、0.9ms 是 COM），但原生窗口创建被 `show()` 吸收；A/B `firstPaint` 中位 ~385 vs ~394ms，配对 6/11 胜，噪声内不成立，已回退。
  - 延迟 `installer_fomod_csharp` 的 `CSharp::init()`（其中的 WinForms `Application::EnableVisualStyles` 看似占 30ms）：独立探针发现 `QPluginLoader::instance()` 加载该 C++/CLI DLL 首次就要 26.46ms（第 2 次 0.11ms），即成本来自 CLR 初始化本身而非 `CSharp::init()`；MO2 内该插件间隙仍 28–45ms，无收益，已回退（`csharp_interface`/`installer_fomod_csharp.cpp` 已还原并重编）。
  - 把初始刷新推迟到首帧之后（env 开关实验）：`firstPaint` 386–439 → 334–346ms（约 −40–50ms），但 `refreshEnd` 602–663 → 727–780ms、`vfsEnd` 1308–1317 → 1363–1402ms（就绪与 VFS 预建晚 ~55–90ms），取舍不佳，未保留。
  - **最终采用**：`MainWindow` 构造函数开头保存并设置主线程 `THREAD_PRIORITY_ABOVE_NORMAL`，在 `paintEvent` 首次绘制后恢复为原优先级（`m_PrevThreadPriority`）；刷新线程维持低于普通优先级。交替 A/B（同一构建、4 对）：`firstPaint` 对照 472/366/413/414ms vs 提权 373/365/366/365ms，`refreshEnd`（579–621 vs 575–604ms）与 `vfsEnd`（1199–1348 vs 1226–1365ms）基本不变。
- 实测（最终构建、无实验环境变量）：GUI 探针 `firstPaint` 353 / 376ms（另一次 413ms，负载波动；重编后首轮 639ms 为新 exe Defender 冷扫描），`bad_lines=0`；CLI 正常 2 轮 `MO2_EXIT=0`、`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`、`VFS mappings updated 546/612ms`；预建复用 `prebuild 580ms` → `VFS mapping reused ... 61ms`、`OPEN_OK`、`MO2_EXIT=0`。
- zip 重打（12:23:01，142.5 MB，149,063,967 B；`ModOrganizer.exe` 12:22:50）：`test_zip51` 全新解压两轮 `X_EXIT=0`、`alive=True`、标题正常、`bad_lines=0`，冷启动 1.82s / 热启动 0.65s。
- 提交：mo2-mod 新提交（`mainwindow.h/.cpp` 提权与恢复）；workspace 同步本报告。清理：`ziptest51`、`dist\_old_staging_v6_122249` 入回收站；`test_zip49/50.ps1`、旧 `old_MO2-*.zip`、探针、`vfs_lookup_result.txt(.old)`、日志（`install_logs_final9`）、`mod_meta_cache.dat` 归档。
- 方向记录：用户确认“本来就是局部重写，用 Rust 重写最慢的部分就行”——维持原版 MO2 C++ 外壳 + Rust 热路径路线；后续优先用 Rust 覆盖剩余最慢模块（本轮插桩确认：`toolbar` 内 14ms 为 `tryCreateTaskbar`；`show()` 与首帧前 22–31ms 主要为 Qt 事件循环/布局/绘制，无单点大头）。

### 阶段 6 更新 48：Rust mo2core 的 merge 热点优化（FileNode 紧凑 origins + FxHash + 预分配）（2026-12-27 中午）

- 方向记录：用户确认“本来就是局部重写，用 Rust 重写最慢的部分就行”，继续维持原版 MO2 C++ 外壳 + Rust 热路径路线，后续优先用 Rust 覆盖剩余最慢部分。
- Rust 内部 trace（`MO2CORE_TRACE_FILE`，V3test 一次刷新）：`binary export total 159.4ms（build_tree 131.9 = walk 78.1 + merge 47.7 + sort/clean ~6，serialize 11.3，drop 16.1），files 185408, bytes 14934682`；其中 merge 串行 24.8ms（204,462 raw 条目遍历 + fnv1a 分片 + 目录 display 表）、并行 20.8ms（8 线程 HashMap 合并，默认 SipHash + 每文件 `Vec<u32>` 与 display `String` 分配）。C++ 侧 `tree 102ms（lines 81.2 + rebuild origins 21.0）`、`steal+bsa 74ms`。
- 改动（rust-mo2 `fffa00d`，`src/scan.rs` +142/-34）：
  - `FileNode.origins: Vec<u32>` 改为 `primary: u32` 内联 + `alts: Vec<u32>`（`FileNode::single()` 不分配；仅多来源冲突文件 push alts；`sort_origins()` 在 `has_alts()` 时排序并令 `primary` 为最高优先级、`alts` 升序），消除约 185k 次 per-file Vec 堆分配及其释放。
  - merge 相关 HashMap（`dir_disp`、`merge_bucket` 结果、`TreeBuild.files` 等）改用 `FxBuildHasher`（8 字节分块 rotate-multiply），替代 std 默认 SipHash。
  - `merge_walked` 预先统计 `raw_entries`，对 `buckets` 与 `dir_disp` 预先 reserve，减少扩容搬移。
- 正确性验证：`cargo test --release` 4/4 通过；用 V3test `modlist.txt` 启用且存在的 518 个来源生成 manifest，`mo2core_cli scan --threads 16` 输出 31,015,824 B 文本报告，剔除 T 行后改前/改后 SHA256 完全一致（`0E4018D7…`）；应用内 V3test 探针 `185408 files ... 0 bad lines`、无 `bad binary/truncated/empty tree`；CLI VFS `OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`、`MO2_EXIT=0`。
- 实测：
  - CLI 交替 A/B（同 manifest、16 线程、同机交替，`MO2CORE_TRACE_FILE`）：**merge 33.9 / 36.9 → 28.0 / 29.0 ms**（serial 18.5 / 20.4 → 14.8 / 14.9ms，parallel 14.0 / 15.2 → 11.6 / 12.5ms）；walk 不变（74.8/73.6 → 75.6/75.1ms）。
  - CLI `add_ms` 3 组 × 4 轮：旧 103.1–113.7（一次 158 毛刺）vs 新 94.8–111.1，中位数约 105 → 100ms，降幅小于 trace 中 merge 的下降，受负载噪声影响。
  - 应用内本轮 V3test 探针：`scan 139.1 / 171.0 / 168.2ms`（改前同环境基线 160–222ms，负载波动大，未严格隔离）；serialize 10.6–19.4ms、drop 14.4–18.8ms 与基线 11.3 / 16.1ms 相当（处于噪声内）；`DirectoryRefresher::refresh()` 384–400ms。
- zip 重打（12:28:57，142.5 MB，149,063,438 B；新 `mo2core.dll` 343,552 B，`ModOrganizer.exe` 12:22:50 为更新 47 的 UI 提权版）：`test_zip52` 全新解压两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 7.39s（新 `mo2core.dll` Defender 扫描）/ 热启动 0.54s。
- 提交：rust-mo2 `fffa00d`；mo2-mod `4c17694`（更新 47）；workspace 同步本报告。清理：临时 `oldrust` git worktree 移除、`rust-mo2/target` 入回收站；`qtprobe` 报告/trace/脚本归档 `qtprobe_rust_merge`；日志归档 `install_logs_final10`；`test_zip51.ps1`、旧 `old_MO2-*.zip`、`vfs_lookup_result.txt(.old)` 归档；`ziptest52`、`dist\_old_staging_v6_122845` 入回收站。

### 阶段 6 更新 49：Rust mo2core 显示路径改用分片字节 arena（parallel merge −2ms，binary drop 16.1 → ~11ms）（2026-12-27 中午）

- 背景：更新 48 把 origins 改为内联 primary + 懒分配 alts 后，Rust merge 阶段仍有每文件一次显示路径 `String` 分配（约 185k 次），并在 binary export 完成后的 drop 阶段逐条释放。改前 trace：`drop 16.1ms`、CLI parallel merge 12.4–13.3ms。
- 改动（rust-mo2 `a8e60f7`，`src/scan.rs` +89/-56）：
  - 新增 `FileShard { files, arena: Vec<u8> }`；`FileNode` 的显示路径改为 `disp_off/disp_len`（相对本分片 arena 的偏移/长度），移除 `disp: String`。
  - `merge_bucket` 用 `append_display()` 直接把父目录显示名 + '/' + 文件名写入 arena（不再构造中间 String）；仍按原规则：目录大小写取全局 `dir_disp`（首个来源），文件名大小写取首个提供该文件的来源，缺失父目录时回退原始 disp。
  - `run_scan_binary` 直接从 arena 拷贝路径字节（输出布局不变）；`run_scan` 用 `shard.disp_str(node)` 生成 F 行；`clean_structure`/`compute_conflicts`/分片排序与并行 drop 适配 `FileShard`（drop 时 arena 整块随分片释放）。
- 正确性：`cargo test --release` 4/4；V3 518-origin manifest 报告正文 SHA256 仍为 `0E4018D7…3505`（与改前一致）；应用内 V3test 探针 `185408 files ... 0 bad lines`、binary 输出字节数 14,934,682 不变、无 `bad binary/truncated/empty tree`；CLI VFS `OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`、`MO2_EXIT=0`。
- 实测：
  - CLI 交替 A/B（对照 `fffa00d`，同 manifest、16 线程、同机交替）：**parallel merge 12.4 / 13.3 → 10.2 / 11.0 ms**，merge 总计 28.6 / 30.1 → 26.5 / 27.9 ms；serial 14.7 / 15.1 vs 14.2 / 14.6 ms（噪声内）；walk 不变（69–80ms）。
  - 应用内 `MO2CORE_TRACE_FILE`（3 轮）：**drop 10.7 / 12.2 / 11.3 ms**（改前 16.1ms，更新 48 时 14.4–18.8ms）；binary export total 147.1 / 146.0 / 159.6ms（改前 159.4ms，负载噪声大，仅记录）；serialize 12.5–13.2ms；探针 `scan 146.6–160.5ms`、`DirectoryRefresher::refresh()` 360–414ms（噪声内）。
- zip 重打（12:34:20，142.5 MB，149,063,855 B；含 arena 版 `mo2core.dll` 344,064 B）：`test_zip53` 全新解压两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 1.73s / 热启动 0.65s。
- 提交：rust-mo2 `a8e60f7`；workspace 同步本报告。清理：`qtprobe` 报告/trace/脚本归档 `qtprobe_rust_arena`；日志归档 `install_logs_final11`；`test_zip52.ps1`、旧 `old_MO2-*.zip`、`vfs_lookup_result.txt(.old)` 归档；`ziptest53`、`dist\_old_staging_v6_123409`、`rust-mo2/target` 入回收站；临时 `oldrust2` worktree 移除。
- 下一步候选（按剩余耗时）：Rust walk ~70–80ms（每文件两条路径 `String` 分配）、C++ `lines` ~80ms 与 `finishRustTree` ~21ms、`steal+bsa` ~74ms（239 个 BSA / 13GB、0 个 BA2，如迁 Rust 解析需实现 BSA 目录读取并严格匹配 bsatk 语义，风险较高）、Rust serialize ~12ms。

### 阶段 6 更新 50：Rust mo2core binary export 按分片并行序列化（serialize 12.5–13.2 → 5.8/5.9/7.6ms）（2026-12-27 中午）

- 背景：更新 49 后 Rust 内部 trace 显示 `serialize 12.5–13.2ms`（单线程遍历 8 个分片拷贝 ~15MB 显示路径、写 185k 条 table 与 alt pool）；各分片 `FileShard` 彼此独立，天然可并行。
- 改动（rust-mo2 `e260023`，`src/scan.rs` +50/-8）：`run_scan_binary` 先统计每个分片的 `(file_count, alt_pool_count, blob_bytes)`，按分片顺序把输出缓冲的 table / pool / blob 三个区域切成互不重叠的区间；`std::thread::scope` 每分片一个线程通过单一 raw base pointer 直接写入各自区间（offsets 仍相对全局 table/pool/blob 起点计算，分片顺序与原串行循环一致，因此输出逐字节不变）。单分片或文件数 ≤8192 时保持串行路径。
- 正确性：
  - `cargo test --release` 4/4。
  - 用 Python ctypes 直接调用 `mo2core_scan_manifest_binary` 对 518-origin 测试 manifest 导出 binary（13,815,160 B），改前/改后 SHA256 完全一致：`B40AA6EB89899670A56BD591E4898174925AF788D8F91BCDCDA64748FAB8F400`。
  - 文本报告正文哈希不变（`0E4018D7…3505`）；应用内 V3test 探针 `185408 files ... 0 bad lines`、binary 输出 14,934,682 B 不变；CLI VFS `OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`、`MO2_EXIT=0`。
- 实测（应用内 `MO2CORE_TRACE_FILE` 3 轮）：**serialize 5.8 / 5.9 / 7.6 ms**（改前 12.5–13.2ms，省约 6–7ms）；drop 11.3 / 10.8 / 12.9ms；binary export total 181.7 / 126.9 / 148.3ms（第 1 轮出现 build_tree 164.6ms 的负载毛刺，其余 walk 68–75ms、merge 34–43ms）；探针 `scan 182.4 / 127.7 / 149.1ms`、`DirectoryRefresher::refresh()` 422 / 339 / 366ms（负载波动大，仅记录）。
- zip 重打（12:37:34，142.5 MB，149,065,861 B；含并行序列化版 `mo2core.dll` 351,232 B）：`test_zip54` 全新解压两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 1.72s / 热启动 0.54s。
- 提交：rust-mo2 `e260023`；workspace 同步本报告。清理：`qtprobe` 归 archive `qtprobe_rust_parserialize`（含 binary 对照 base/new、报告、trace）；日志归档 `install_logs_final12`；`test_zip53.ps1`、旧 `old_MO2-*.zip`、`vfs_lookup_result.txt(.old)` 归档；`ziptest54`、`dist\_old_staging_v6_123723`、`rust-mo2/target` 入回收站。

### 阶段 6 更新 51：Rust mo2core walk 内联原始文件名（walk 74.4 → 71.7ms，merge 29.0 → 25.4ms）（2026-12-27 中午）

- 背景：`walk` 阶段原为每个文件生成两条完整路径 `String`（`lc` 小写路径 + `disp` 原始大小写完整路径，约 37 万次堆分配）；merge 只用 `disp` 取文件名大小写后即丢弃，且丢弃发生在并行 merge 内部。
- 改动（rust-mo2 `f743fa9`，`src/scan.rs` +71/-26）：
  - 新增 `DispName`：短文件名（≤22 字节）内联在 `RawEntry` 内（`len + [u8;22]` 小缓冲），长名回退 `Heap(String)`。
  - 文件条目 `RawEntry.disp` 只存原始文件名（不再存完整路径），目录条目仍存完整原始路径（数量少）；`walk` 的 NT 快速路径直接从 UTF-16 单元填内联缓冲；std 回退 walker 同步适配。
  - `append_display()` 改为接收文件名，路径拼装仍按原规则（目录大小写取全局 `dir_disp`，文件名取首个提供该文件的来源）；merge 不再为每个文件释放/分配完整显示路径字符串。
- 正确性：`cargo test --release` 4/4；V3 518-origin 测试 manifest：文本报告正文 SHA256 不变（`0E4018D7…3505`），ctypes 导出的 binary 13,815,160 B SHA256 不变（`B40AA6EB89899670A56BD591E4898174925AF788D8F91BCDCDA64748FAB8F400`）；应用内 V3test 探针 3 轮 `185408 files ... 0 bad lines`、binary 14,934,682 B 不变、无错误；CLI VFS `OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`、`MO2_EXIT=0`。
- 实测：
  - CLI 交替 A/B（对照 `e260023`，4 组干净样本）：**walk 均值 74.4 → 71.7ms**（76.9/75.8/72.9/72.0 → 72.1/76.7/67.8/70.3）；**merge 均值 29.0 → 25.4ms**（27.5/30.8/28.6/28.9 → 24.5/27.2/25.7/24.3，其中 parallel 11.5→9.3ms、serial 15.4→14.4ms）；合计约 −6.3ms。（另有一轮出现 146ms walk 的系统负载毛刺，未计入。）
  - 应用内 `MO2CORE_TRACE_FILE` 3 轮：binary export total **122.6 / 150.7 / 124.6ms**（build_tree 107.9/132.4/107.8，serialize 6.0/7.2/7.2，drop 8.7/11.2/9.6）；walk 66.2 / 70.8 / 69.4ms；merge 35.6 / 46.4 / 28.8ms；探针 `scan 123.3 / 151.4 / 125.3ms`、`DirectoryRefresher::refresh()` 369 / 374 / 369ms、`steal+bsa` 75–83ms。
- zip 重打（12:41:18，142.5 MB，149,066,754 B；含 `f743fa9` 版 `mo2core.dll` 352,768 B）：`test_zip55` 全新解压两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 1.76s / 热启动 0.54s。
- 提交：rust-mo2 `f743fa9`（更新 48–50 依次为 `fffa00d`/`a8e60f7`/`e260023`）；workspace 同步本报告。清理：`qtprobe` 归档 `qtprobe_rust_dispname`；日志归档 `install_logs_final13`；`test_zip54.ps1`、旧 `old_MO2-*.zip`、`vfs_lookup_result.txt(.old)` 归档；`ziptest55`、`dist\_old_staging_v6_124107`、`rust-mo2/target` 入回收站；临时 `oldrust3` worktree 移除。

### 阶段 6 更新 52：BSA 阶段测量与调度实验（负结果，已回退；决定不迁 Rust 解析）（2026-12-27 中午）

- 目的：评估剩余最大 C++ 块 `steal+bsa`（约 69–83ms）是否适合“用 Rust 重写最慢部分”。
- 临时插桩（已全部回退）测量：`steal 0.1ms`；BSA 段墙钟约 59–69ms；239 个归档作业的总 CPU 时间中 **解析 82.2ms、插入 166.8ms**。最大作业：`unofficial skyrim special edition patch.bsa`（fileCount 6607：parse 11 + insert 20ms）、`NaughtyVoices.bsa` 24ms、`PC Head Tracking - MCM.bsa` 18ms、`Grass Cache.bsa` 17ms 等；BSA 头部偏移 20 确认是 fileCount（USSEP=6607）。
- 并发分析：按 5ms 桶的平均并发仅 2.2–7.6（均值约 4.2/10 线程），慢作业几乎同时在尾部（20.153–20.167）结束。
- 实验：按 BSA 头部 fileCount 降序做 LPT 调度（预读 239 个头约 24 字节），3 轮探针 `steal+bsa` 71.1 / 72.0 / 75.8ms（改前 68.8ms），**无改善**，已回退。判断实际瓶颈为并行插入的共享目录锁竞争/归档元数据随机读取，而非作业调度。
- 结论：BSA 解析只占总 CPU 约 1/3（82ms vs 插入 167ms），用 Rust 重写解析器收益有限且需严格兼容 BSA 语义/风险高，不纳入下一步。剩余刷新慢点主要是 C++ 目录树插入（loose `lines` ~100–115ms 与 BSA 插入 ~167ms CPU）与 Rust walk ~70ms。
- 收尾校验：回退后重编 organizer 探针 `185408 files, 0 bad lines, DirectoryRefresher::refresh() 341ms`；构建源码与 mo2-mod `4c17694` 逐文件哈希一致；`mo2core` 仍为 `f743fa9`；zip55（149,066,754 B）保持有效无需重打。清理：`qtprobe` → archive `qtprobe_bsa_probe`，日志 → `install_logs_final14`，`mod_meta_cache.dat` 归 `cache_backup`。

### 阶段 6 更新 53：Rust mo2core 将 cleanStructure 排除前移到 merge 插入（clean_ms 3.6–6.1 → 0）（2026-12-27 中午）

- 背景：`build_tree()` 在 merge 之后单独扫描 8 个分片共约 18.5 万个 map key，过滤 `meta.ini` / `readme.txt` / `fomod/` 前缀（clean_ms 3.6–6.1ms，实测 T 行与 trace）。
- 改动（rust-mo2 `b01b303`，`src/scan.rs` +10/-23）：在 `merge_bucket` 的 Vacant 分支插入前直接跳过 `meta.ini`、`readme.txt` 与 `starts_with("fomod/")` 的键（与 `DirectoryRefresher::cleanStructure` 语义一致：仅根级这些条目）；删除独立 `clean_structure()` 扫描，`Timing.clean_ms` 记为 0（`total_ms` 相应减少）。
- 正确性：`cargo test --release` 4/4；V3 518-origin manifest：文本报告正文 SHA256 仍为 `0E4018D7…3505`，ctypes 导出的 binary 13,815,160 B SHA256 仍为 `B40AA6EB89899670A56BD591E4898174925AF788D8F91BCDCDA64748FAB8F400`；应用内探针 2 轮 `185408 files ... 0 bad lines`、binary 14,934,682 B、无错误；CLI VFS `OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`、`MO2_EXIT=0`。
- 实测：CLI `T` 行 3 轮 `clean_ms=0.000`，`add_ms 93.9 / 93.8 / 91.3`、`total_ms 95.5 / 95.2 / 92.7ms`；应用内 `MO2CORE_TRACE_FILE` 2 轮：`binary export total 115.3 / 119.2ms`（build_tree 100.3 / 103.5，walk 65.4 / 68.0，merge 31.7 / 32.2，serialize 5.8 / 6.1，drop 9.2 / 9.6）；探针 `scan 116.0 / 120.1ms`、`tree 101.2 / 98.8ms`、`steal+bsa 70.3 / 72.8ms`、`refresh 451 / 324ms`（第 1 轮 refresh 含负载毛刺，rust 内部合计 287.5 / 291.7ms）。
- zip 重打（12:49:44，142.5 MB，149,065,212 B；含 `b01b303` 版 `mo2core.dll` 349,184 B）：`test_zip56` 全新解压两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 1.76s / 热启动 0.55s。
- 提交：rust-mo2 `b01b303`；workspace 同步本报告。清理：`qtprobe` 归档 `qtprobe_rust_skipclean`；日志归档 `install_logs_final15`；`test_zip55.ps1`、旧 `old_MO2-*.zip`、`vfs_lookup_result.txt(.old)` 归档；`ziptest56`、`dist\_old_staging_v6_124927`、`rust-mo2/target` 入回收站。

### 阶段 6 更新 54：VFS 预建提前到首帧后的实验（被刷新锁阻塞，无收益，已回退）（2026-12-27 中午）

- 全链路时间线（归档探针日志）：首帧约 0.36–0.55s、刷新完成约 0.54–0.75s、VFS 预建约在刷新后 50–80ms 启动、完成约 1.17–1.39s；**VFS 预建 537–575ms 是启动到“可点击 Launch（校验复用）”最大的剩余等待**。
- 实验：新增 `MO2_VFS_EARLY` 开关，在 `MainWindow::paintEvent` 首次绘制后 `singleShot(0)` 直接调用 `prebuildVfsMapping()`，并让 `directoryStructureReady` 的 50ms 定时器跳过，期望预建与刷新尾部重叠（刷新基于 16 线程低于普通优先级，预建 12 线程）。
- 测量（带临时日志）：`firstPaint 35.804` → 环境变量判断为 true → 0ms 定时器直到 `35.884` 才触发（+80ms 事件循环延后）→ `prebuildVfsMapping()` 内的 `fileMapping()` 阻塞到 `36.068`（+184ms，直到 rust refresher `35.998` / refresh 结束 `36.000` 才返回）→ `Updating VFS mappings... 36.069` → 完成 `36.631`。对比正常路径（refresh 结束后 50ms 定时器：vfsStart ≈ +50–80ms、完成 ≈ 36.58s），**没有任何提前，反而把主线程首帧后阻塞约 184ms**。原因：`fileMapping()` 访问 profile/ModInfo 状态时与进行中的目录刷新共享锁，被刷新阻塞。
- 结论：VFS 预建不能在目录刷新完成前启动；已全部回退（`mainwindow.cpp` 恢复为 mo2-mod `4c17694` 版本并 touch 强制重编，确认新 exe 不含 `MO2_VFS_EARLY` 字符串；探针 `185408 files, 0 bad lines, refresh 327ms, prebuild 537ms`）。
- 状态：无代码提交；zip56（149,065,212 B，mo2core `b01b303`）保持有效；清理：日志 → `install_logs_final16`，qtprobe → `qtprobe_vfs_early`，`mod_meta_cache.dat` 归 `cache_backup`。后续若要压缩“启动→Launch 就绪”，只剩 VFS 预建内部（usvfs 共享内存树 537–575ms；历史尝试并行插入/父节点缓存均无收益）或进一步降低刷新耗时。

### 阶段 6 更新 55：VFS 空闲预建的触发延迟 50ms → 0ms（refreshEnd→vfsStart 间隔 70–85 → 55–59ms）（2026-12-27 中午）

- 背景：更新 54 已证明 VFS 预建不能提前到目录刷新完成之前（`fileMapping()` 会被刷新锁阻塞）。刷新完成后，`directoryStructureReady` 触发 VFS 预建仍固定等 50ms 定时器；这段时间没有依赖，纯属延后 Launch 就绪。
- 改动（mo2-mod `00a166b`，`mainwindow.cpp` +5/-1）：把 `QTimer::singleShot(50, ...)` 改为 `QTimer::singleShot(0, ...)`；`singleShot(0)` 在事件循环中触发，仍排在 `directoryStructureReady` 其余直连槽（ESP/BSA 列表刷新、列表重填）之后，不改变既有顺序。
- 实测（V3test 探针 3 轮）：`refreshEnd → vfsStart` 间隔 **58 / 59 / 55ms**（改前同类日志 70–85ms），即 VFS 预建开始提前约 15–25ms；`vfsStart=769/647/630ms`、`vfsEnd=1351/1238/1218ms`（负载波动，首帧 523/379/375ms），`onDirectoryRefreshed` 正常、`bad=0`。
- zip 重打（12:59:51，142.5 MB，149,065,337 B；含 `00a166b` 版 `ModOrganizer.exe` 与 `b01b303` 版 `mo2core.dll`）：`test_zip57` 全新解压两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 1.75s / 热启动 0.44s。
- 提交：mo2-mod `00a166b`；workspace 同步本报告。清理：`qtprobe` → `qtprobe_vfs0`，日志 → `install_logs_final17`，`test_zip56.ps1`、旧 `old_MO2-*.zip`、`vfs_lookup_result.txt(.old)` 归档，`ziptest57` 与 `dist\_old_staging_v6_125939` 入回收站。

### 阶段 6 更新 56：Python 预初始化提前到读 settings 之前 + C# Fomod 插件 CLR 后台预热（plugins 65–78ms → 43–53ms）（2026-12-27 中午）

- 背景：更新 47 之后 `plugins` 主要剩 Python Proxy 等待（Python worker 启动于 splash 显示后 ≈settings 完成 +45ms，`pyReady` 比插件链到达点晚约 9–27ms）和 `installer_fomod_csharp` 加载间隙 28–45ms。后者经原型验证：worker 线程先触发 CLR（23.23ms）后，主线程 `QPluginLoader::instance()` 冷启动 26.46ms → **2.71ms**。
- 改动：
  - **Python 预初始化提前（mo2-mod `5526c0b`，`moapplication.cpp`）**：`startEarlyPythonPreinit()` 从 splash 显示后移到启动日志之后、`tt.start(settings)` 之前（此时 QApplication 已创建、`MOBase::details::setPluginDataPath()` 已设置），让 ~75ms 的 Python worker 与 settings 读取、splash 显示并行。实测 `pyStart≈0–1ms`（改前 44–60ms）、`pyReady≈77–91ms`；插件链到达 Python Proxy 时不再等待（`pyProxy=109–136ms`），`plugins` 65–78 → 单此后约 65–66ms。
  - **CLR 后台预热（`installer_fomod_csharp` `6b3d9f0` + mo2-mod `5526c0b`）**：插件导出 `mo2WarmClr()`（只访问 `BaseScript` 类型触发 CLR，不创建插件 QObject，避免 Qt 线程亲和问题）；organizer 新增 `startEarlyClrWarm()`，在 `startEarlyPythonPreinit()` 之后启动 detached worker：`LoadLibraryExW(plugins/installer_fomod_csharp.dll, LOAD_WITH_ALTERED_SEARCH_PATH)` 后调用 `mo2WarmClr()`；`MO2_NO_CLRWARM` 可关闭。
  - 顺序说明：在 Python 预初始化尚未提前时单独加 CLR 预热实测**净收益为 0**（fomod C# 间隙 28–45→8–12ms，但主线程提前到 Python Proxy 等待从 9ms 变 27ms，总耗时不变 ~69–73ms）；Python 提前后 CLR 预热才落到关键路径上，两者组合生效。
- 实测（5 轮 GUI 探针）：`plugins 45 / 44 / 47 / 47 / 53ms`、`pyReady 87 / 80 / 78 / 82 / 77ms`、`fomodCSharp 91 / 88 / 92 / 104 / 97ms`、`pyProxy 110 / 108 / 113 / 124 / 124ms`、`firstPaint 407 / 405 / 406 / 417 / 428ms`，`clr warm: done` 每轮 1 次，`bad_lines=0`。
- CLI 回归：正常 `MO2_EXIT=0`、`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`；预建复用 `MO2_EXIT=0`、`OPEN_OK`、`plugins 42ms`、`VFS mapping reused, validated 518 dirs and 5 files in 58ms`。
- zip 重打（13:08:01，142.5 MB，149,065,763 B；含新版 `ModOrganizer.exe`、`installer_fomod_csharp.dll`、`mo2core.dll` `b01b303`）：`test_zip58` 全新解压两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 1.98s / 热启动 0.58s。
- 提交：installer_fomod_csharp `6b3d9f0`；mo2-mod `5526c0b`；workspace 报告与 `patches/plugins/installer_fomod_csharp/csharp_interface.cpp` 同步。清理：`qtprobe` → `qtprobe_clr_pyearly`，日志 → `install_logs_final18`，`test_zip57.ps1`、旧 `old_MO2-*.zip`、`vfs_lookup_result.txt(.old)` 归档，`ziptest58`、`dist\_old_staging_v6_130749` 入回收站。
- 风险/未验证：C# Fomod 安装流程未实机测试（仅验证插件加载与 `CSharp::init` 正常、5 轮启动稳定）；CLR 在 worker 线程初始化、主线程后加载插件已 5 轮 + CLI 验证；`MO2_NO_CLRWARM`/`MO2_NO_PYPREINIT` 可分别关闭两项预热。

### 阶段 6 更新 57：updateFromDisc 的 create 阶段拆解（QDateTime/分类解析前移无收益，已回退）（2026-12-27 中午）

- 目标：拆解 `ModInfo::updateFromDisc` 的 create 阶段（近期稳定在 48–53ms，主线程 778 个 mod 逐个构造）。
- 假设与实验：`applyPreReadMeta` 仍在主线程对每个 mod 做 3 次 `QDateTime::fromString(..., Qt::ISODate)` 及 `categoriesString.split` / `toInt` / `CategoryFactory::categoryExists`。把这些纯解析移入 worker 的 `preReadMeta`（`ModInfoPreRead` 新增预解析 QDateTime 与 parsedCategories/primary 字段，`applyPreReadMeta` 只做拷贝）。
- 实测：改后 6 轮 `create = 51 / 49 / 53 / 53 / 48 / 51 ms`（改前 51 / 53ms），**没有可测收益**；这些解析成本很低（合计约 1–2ms 量级），create 主要花在 `ModInfoRegular`/`ModInfoWithConflictInfo` 构造、`NexusBridge` 与 4 个信号连接、QString 拷贝及对象分配上。
- 结论：已全部回退（`modinforegular.h/.cpp` 恢复，逐文件哈希与 mo2-mod `5526c0b` 一致）。回退后重编并 sanity：`create 49ms`、`DirectoryRefresher::refresh() 298ms（scan 107.4 / tree 98.9 / steal+bsa 60.2，0 bad lines）`、`bad=0`（该轮 plugins 175ms 为新 exe 冷启动波动，此前 5 轮为 43–53ms）。
- 状态：无新代码提交；zip58（149,065,763 B，mo2core `b01b303` + mo2-mod `5526c0b` + installer_fomod_csharp `6b3d9f0`）保持有效。清理：qtprobe → `qtprobe_create_meta`，日志 → `install_logs_final19`，`mod_meta_cache.dat` 归 `cache_backup`。

### 阶段 6 更新 58：首帧后 300ms 的列宽校准卡顿消除（74ms → 10–11ms）（2026-12-27 下午）

- 背景：首帧后约 300ms 的延迟列宽校准（`deferred column widths computed`）实测 **74ms**：回调内才启动 4 个冲突预热线程（`getConflictFlags()` 惰性计算 778 个 mod 的冲突标志），与主线程宽度扫描同时抢跑，形成启动后约 0.7s 的一次明显 UI 卡顿。
- 改动（mo2-mod `58eb010`，`mainwindow.h/.cpp` +52/-27）：
  - 新增成员 `m_ConflictWarmers` 与 `startConflictWarm()/joinConflictWarmers()`：4 个 worker 线程按共享原子索引遍历 778 个 mod 调用 `getConflictFlags()`（线程只捕获 `shared_ptr<atomic>` 与 modCount，不捕获 MainWindow）。
  - 在 `directoryStructureReady` 的 0ms 定时器回调（与 VFS 预建同一回调）最开始调用 `startConflictWarm()`，让冲突预热在刷新结束瞬间启动（比原来提前约 100ms，且 VFS 预建开始抢占前先铺开）。
  - 延迟列宽回调改为复用同一批线程（若未启动则兜底启动），宽度计算结束后 `joinConflictWarmers()`；`cleanup()` 开头也先 join，避免关闭窗口时线程悬空。
- 实测（5 轮 GUI 探针）：`deferred column widths computed in` **26 / 10 / 44 / 11 / 11 ms**（基线 74ms），多数轮 10–11ms；耗时点距首帧 `sincePaint` 327/315/344/311/312ms（基线 374ms）；列宽逐项一致 `modList=[263,120,80,0,64,0,0,159,0,53,0]`、`espList=[322,40,53,74]`；`bad=0`。
- CLI VFS 回归：`MO2_EXIT=0`、`OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`。
- zip 重打（13:18:27，142.5 MB，149,066,356 B；含 `58eb010` 版 `ModOrganizer.exe`、`mo2core.dll` `b01b303`、`installer_fomod_csharp.dll` `6b3d9f0`）：`test_zip59` 全新解压两轮 `X_EXIT=0`、`alive=True`、`bad_lines=0`，冷启动 1.76s / 热启动 0.46s。
- 提交：mo2-mod `58eb010`；workspace 同步本报告。清理：`qtprobe` → `qtprobe_conflict_warm`，日志 → `install_logs_final20`，`test_zip58.ps1`、旧 `old_MO2-*.zip`、`vfs_lookup_result.txt(.old)` 归档，`ziptest59`、`dist\_old_staging_v6_131816` 入回收站。

### 阶段 6 更新 59：仓库整理与文档（单仓库合并全部源码）（2026-12-27 下午）

- 背景：之前推送到 GitHub 的仓库只包含工作区跟踪的 39 个文件（README/REBUILD-REPORT/patches/scripts），实际改动的源码分散在工作区（内嵌 git 仓库 `mo2-mod`、`rust-mo2`）与构建根 `E:/Modding/projects/mo2-rust-rebuild`（`usvfs`、`plugin_python`、`installer_fomod_csharp`、`preview_dds`、`installer_wizard`、构建/探针脚本）。
- 整理内容：
  - `mo2-mod/`：MO2 2.5.2 organizer 完整源码（609 文件，含全部本项目修改）；原内嵌 `.git` 元数据归档到 `E:/Modding/_archive/mo2-rust-cleanup-20261227/nested_git_repos/`。
  - `rust-mo2/`：Rust `mo2core` 完整 crate（Cargo.toml/src/tests/Cargo.lock）。
  - `usvfs/`：`git archive HEAD` 快照（267 跟踪文件）+ `asmjit`/`spdlog`/`udis86` 子模块源码，含本项目批量建树/签名校验修改。
  - `plugins/`：`plugin_python`、`installer_fomod_csharp`、`preview_dds`（同步补丁版 `DDSPreview.py` + `src/data/DDSPreviewImpl.py`）、`installer_wizard`（同步补丁版 `src/installer.py`）。
  - `tools/`：构建/打包/探针脚本（`dep_build.ps1`、`build_usvfs2.bat`、`rebuild_zip3.ps1`、`probe_startup.ps1`、`run_vfstest.ps1` 等 12 个，参考布局为 `E:/Modding/projects/mo2-rust-rebuild`）。
  - `docs/BUILD.md`（依赖、目录布局、构建/打包/测试步骤、踩坑）、`docs/ARCHITECTURE.md`（组件边界、启动时间线、刷新/VFS/插件/UI 关键实现与文件索引）、根 `README.md` 重写（项目总览、结构、优化摘要、环境变量、已知限制、许可致谢）、`LICENSE`（GPLv3，取自 organizer）；`.gitignore` 改为仅忽略构建产物/二进制/本地参考目录，不再忽略 `mo2-mod`、`rust-mo2` 等源码。
  - 暂存总计约 1400+ 文件 / 10.4MB（全部为源码与文档，无 exe/dll/pdb/zip/日志）。
- 后续：提交并推送到 `origin/main`（https://github.com/yaojunneng/rs-ModOrganizer2.git）。

### 阶段 6 更新 60：负结果——splash 提前到 Settings 读取之前（2026-12-27 下午）

- 动机：启动日志中 `settings` 段显示约 45–68ms，尝试把 splash 的创建/显示进一步提前到读取 Settings 之前。
- 尝试：新增早期 `MOSplash` 构造路径（直接接收预解码图像）、`recenter(settings)`、`init(...)`，在 `MOApplication::setup` 用 QSettings 快速读 `Settings/use_splash` 后先显示 splash，再读完整 Settings；主屏居中与光标处理相应调整。
- 实测：日志 `splash timing` 仍为 ~47–48ms（count=1），没有提前；对照归档日志发现 Settings 读取本身仅约 1–2ms，旧“settings 45–68ms”实际包含 splash `show()`（8–11ms）与 `activateWindow`（30–33ms）。提前仅让可见时间从约 20ms 变为约 17ms，无实际收益且增加早期状态复杂度。
- 处理：已回退（`moapplication.cpp/.h` 从仓库提交态恢复并 touch 重编，`DEP_OK modorganizer`；核对 4 个文件哈希与仓库一致）。未重打 zip（仍为更新 58/59 的 13:18:27 版本）。

### 阶段 6 更新 61：仓库结构重构（分层目录、去重、脚本参数化、文档同步）（2026-12-27 下午）

- 背景：更新 59 合并后的单仓库仍为扁平堆叠（`mo2-mod/`、`rust-mo2/`、`usvfs/`、`plugins/`、`patches/`、`scripts/`、`tools/` 并存）：`patches/` 中 14 个文件里 13 个与组件内源码逐字节重复；`scripts/` 与 `tools/` 新旧脚本混杂；脚本硬编码本机路径。外部读者难以分辨入口与目录职责。
- 新布局：
  - `rust/mo2core/` ← 原 `rust-mo2/`（Cargo 包名本就为 `mo2core`）。
  - `components/organizer/` ← `mo2-mod/`；`components/usvfs/` ← `usvfs/`；`components/plugins/{plugin_python,installer_fomod_csharp,preview_dds,installer_wizard}/` ← `plugins/*`。
  - `overrides/PyQt6/__init__.py` ← `patches/python/PyQt6/__init__.py`（唯一保留的第三方覆盖文件）。
  - 移除顶层 `patches/`（重复补丁）与旧 `scripts/`、`tools/`；旧目录整体移到 `E:/Modding/_archive/mo2-rust-cleanup-20261227/repo_reorg_20261227/{old_patches,old_tools,old_scripts}/` 保留可恢复副本（移动前已逐文件 SHA256 确认 14 个补丁副本中有 13 个与组件源码完全相同）。
  - 新 `scripts/` 分层：`scripts/build/{dep_build.ps1,build_usvfs2.bat,build_vfstest.bat}`、`scripts/package/{make_portable3.ps1,pack_portable.ps1,rebuild_zip3.ps1}`、`scripts/test/{probe_startup.ps1,probe_startup_cpp.ps1,measure_startup.ps1,measure_mem.ps1,run_vfstest.ps1,run_shot.ps1}`、`scripts/assets/portable/`（原 `scripts/portable_assets/`）；新增 `scripts/README.md`。
- 脚本参数化：
  - 构建根改用 `$env:MO2_BUILD_ROOT` / `-BuildRoot`（未设置时明确报错并以退出码 2 结束）；`dep_build.ps1` 新增 `-QtRoot`（`MO2_QT_ROOT`）、`-Generator`（`MO2_CMAKE_GENERATOR`，默认 `Visual Studio 18 2026`）、`-Jobs`；`.bat` 使用 `MO2_BUILD_ROOT`、`MO2_VCVARS64`、`MO2_PLATFORM_TOOLSET`。
  - `pack_portable.ps1` 的 zip 输出默认 `<BuildRoot>\dist\MO2-2.5.2-Rust-Portable.zip`（`MO2_PORTABLE_ZIP` / `-ZipPath` 可覆盖）；7-Zip 用 `MO2_7ZIP` / `-SevenZip`（默认 `C:\Program Files\7-Zip\7z.exe`）；`make_portable3.ps1` 模板路径改为脚本相对 `..\assets\portable`，初始 `gamePath` 由 `-GamePath` 参数生成；`run_vfstest.ps1` 参数化 profile 与可选 `-SourceFile` 并检查 `vfstest.exe`；`probe_startup.ps1` 缺 splash.png 时跳过复制。
- 文档：
  - 新增 `docs/COMPONENTS.md`：组件上游仓库与基线（usvfs、plugin_python `e11d5ec`、installer_fomod_csharp `4928105`、preview_dds `028af7e`、installer_wizard `e510e1c`、PyQt6 6.7.1）、改动摘要、仓库↔构建根路径映射、上游拉取方式。
  - 重写 `README.md`、`docs/BUILD.md`、`docs/ARCHITECTURE.md` 的目录树、路径、快速命令与说明；`.gitignore` 移除 `!tools/**`、增加 `!overrides/**`。
- 验证：全部 `.ps1` 通过 PowerShell 语法解析；未设 `MO2_BUILD_ROOT` 时 `dep_build.ps1` / `rebuild_zip3.ps1` / `probe_startup.ps1` 均按预期报错退出码 2；文档/脚本内已无旧路径残留；未重新执行完整构建与打包（脚本逻辑与整理前一致，仅路径改为参数/环境变量，构建根产物与交付 zip 未变动）。
- 复核修正：`build_vfstest.bat` 支持 `MO2_VFSTEST_SRC`（默认 `<BuildRoot>\qtprobe\vfstest.cpp`，探针源码为本地文件不随仓库分发）；`make_portable3.ps1` 默认 `-GamePath` 与便携 README 对齐回 `E:\SteamLibrary\steamapps\common\Skyrim Special Edition`；`components/organizer/src/directoryrefresher.cpp` 注释中的旧 crate 路径同步为 `rust/mo2core`；用 `-BuildRoot E:\Modding\projects\mo2-rust-rebuild` 实跑 `scripts\test\probe_startup.ps1` 通过（正常输出 settings/plugins/updateFromDisc/rust refresher 185408 files ... 0 bad lines 等日志行）。

### 阶段 6 更新 62：首个测试版本发行（v2.5.2-rs-beta.1）（2026-12-27 下午）

- 发行：GitHub 预发行（Pre-release）`v2.5.2-rs-beta.1`，标题「v2.5.2-rs-beta.1 — MO2 2.5.2 Rust 加速版 · 首个测试版」；发布页 https://github.com/yaojunneng/rs-ModOrganizer2/releases/tag/v2.5.2-rs-beta.1 。
- 仓库侧：新增发行说明 `docs/releases/v2.5.2-rs-beta.1.md`、README 增加“发行版本”入口（提交 `7f43d9e`）；在该提交打附注标签 `v2.5.2-rs-beta.1`（tag 对象 `f0ee913`）并推送。
- 资产：`MO2-2.5.2-Rust-Portable.zip`，149,066,356 B（asset id 950573158）；上传后 GitHub 计算的 digest `sha256:370a079b779bea3e5910b506107c3e8533538e98a98efbc647c0fb9968169bc8` 与本地一致；下载链接 HEAD 返回 200，Content-Length 一致。
- 发布方式：本机无 `gh` CLI，使用已缓存的 GitHub HTTPS 凭据调用 REST API（`POST /releases` + `POST uploads.github.com/.../assets`）创建 release 并上传；API 校验 `draft=False`、`prerelease=True`、资产 `state=uploaded`。
- 说明：资产为更新 58/59 验证过的便携包（`ModOrganizer.exe` `58eb010`、`mo2core.dll` `b01b303`、`installer_fomod_csharp.dll` `6b3d9f0`、`usvfs_x64.dll` `a20d0a8`），与当前 main 源码仅差注释/目录布局/文档，无行为差异；未重新打包。

### 阶段 6 更新 63：修复游戏内 SKSE/SkyrimSE 启动崩溃（USVFS 共享内存节点名跨进程指针）（2026-12-27 下午）

- 现象：本地 `E:\MO2-Rust-Portable` 更新到 beta.1 后运行 SKSE，游戏未能启动。新日志显示 SKSE loader 正常拉起 SkyrimSE 且 USVFS 注入成功，但 `skse64.log` 为 0 字节（初初始化阶段崩溃），`d3dx9_42.log` 停在 `hook triggered, loading skse plugins`；`crashDumps` 生成 3 个 minidump（13:56:29/13:56:44/13:57:09，对应 PID 7312/5808/6592）。
- 定位：解析 minidump 得异常 `0xC0000005`（主线程读取地址 `0x174805e5371`），异常地址 `usvfs_x64.dll+0x13A620`（`memcpy+0x50`）；dbghelp 符号化调用栈：`DirectoryTree::findLocal`（`directory_tree.h:686` → `iter->second->name()` 构造 `std::string`）← `findNode`/`find` ← `gatherVirtualEntries`（`ntdll.cpp:627`）← `hook_NtQueryDirectoryFileEx`（`ntdll.cpp:951`）。
- 根因：提交 `4da511a` 为省一次共享内存字符串分配把 `DirectoryTree::m_Name` 改成 `std::string_view` 指向父节点 map key；该原始指针只在写入它的 MO2 进程地址空间有效。USVFS 目录树映射在各注入进程中的基址不同，游戏进程枚举虚拟目录时解引用失效指针即崩。
- 修复：`components/usvfs/src/shared/directory_tree.h` 与 `tree_container.h` 将 `m_Name` 恢复为共享内存 `StringT`（跨进程安全，恢复构造拷贝 / `copyTree` / `set` 原逻辑），保留其它 VFS 优化；补充注释禁止再改为 `std::string_view` 等原始指针。
- 验证：重建 `usvfs_x64.dll`（`build_usvfs2.bat`，SHA256 `3BDA735CDF8EADDA575CAE676D1B459B6A6617A63E8FFE0DFA13B85F5CDBEB60`）；新增跨进程目录枚举探针 `dirprobe.exe`（通过 `-p V3test run` 注入）：`Data\scripts\*.pex` 枚举 1451 个文件、直连 `NtQueryDirectoryFileEx` 正常返回，`OPEN_OK` 字节一致；`run_vfstest.ps1` 通过，预建 578 ms、复用校验 59 ms。VFS 映射（CLI）约 642 ms（比原 545–580 ms 增加约 60ms，为跨进程安全拷贝节点名的代价）。
- 便携包与本地：重打包 `MO2-2.5.2-Rust-Portable.zip`（149,066,514 B，SHA256 `936F87E3749600FDCF442453923C98EECBDF097042595BB89C3CF721AA8E51F4`）；全新解压两轮启动 alive=True、`bad_lines=0`（冷 1.85 s / 热 0.53 s）；本地 `E:\MO2-Rust-Portable` 已仅替换 `usvfs_x64.dll`（坏 DLL 归档到 `E:\Modding\_archive\MO2-Rust-Portable-beta1-broken-usvfs-20261227`），配置与数据未动。
- 发行：将 beta.1 标注为已废弃并发布修复版 `v2.5.2-rs-beta.2`（tag 与资产见 GitHub Release）。

### 阶段 6 更新 64：实验性“启动游戏后 MO2 退居后台”模式（2026-12-27 下午）

- 需求：类似现代游戏启动器，启动游戏后 MO2 不再占前台，挂在后台并略微降低内存/CPU 占用。
- 实现（`components/organizer/src/processrunner.cpp`）：新增 `BackgroundLauncherGuard`；在 `ProcessRunner::postRun()` 的等待段（`withLock` 锁会话已建立之后、进入 `waitForProcess` 之前）调用 `enter()`：
  - 记录主窗口是否最小化/最大化与 `GetPriorityClass`；`showMinimized()` 最小化到后台；
  - 进程优先级设为 `BELOW_NORMAL_PRIORITY_CLASS`，并调用 `SetProcessWorkingSetSize(-1,-1)` 修剪工作集；
  - 等待结束（析构）时恢复原优先级，若窗口仍为最小化则按原状态 `showMaximized()/showNormal()` + `raise()/activateWindow()`；
  - 默认开启；`MO2_NO_BACKGROUND_ON_RUN=1` 或 `MO2_BACKGROUND_ON_RUN=0` 关闭；仅 GUI 主窗口可见时生效（CLI 无窗口不触发）；日志输出 `background run mode: minimized=..., priority ... -> below normal, working set trimmed` / `background run mode: restored window and priority`。
- 进度条说明：用户澄清只需要“心安”的进度提示、不要求恢复逐条映射；临时修改（恢复原版逐条 `QProgressDialog`、移除预建/缓存）已全部 `git restore` 回退，保留批处理/后台预建/签名复用与 >2048 映射时的进度框。
- 验证：`dep_build.ps1 -Dep modorganizer` 构建 `DEP_OK`；GUI 启动探针正常（MainWindow setup 122ms、rust refresher 185408 files 0 bad lines）；CLI VFS 回归 `OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31`（VFS mapping 633ms）；本地 `E:\MO2-Rust-Portable\ModOrganizer.exe` 已更新为含此功能的构建（SHA256 `AA99D7E28085E8C859253E407D5B863BDAC8ED50049EA981EBA01EEE3411AED2`）。该模式尚未做 GUI 自动化点击 Run 的端到端验证，需用户实测启动 SKSE 时观察 MO2 是否最小化、游戏退出后恢复。

### 阶段 6 更新 65：回退“启动游戏后 MO2 退居后台”实验功能（2026-12-27 下午）

- 实测：加入后台驻留功能后，V3 SKSE 启动在加载阶段（约 20–25 s）自动崩回桌面，连续两次 Dump Diver 捕获同一签名：`0x40000015` pure virtual call 于 `NiSourceTexture::__vecDtor+0x3c`，崩溃线程（主线程）栈为 `exit → execute_onexit_table → SkyrimSE+0xe56bfa → NiSourceTexture::__vecDtor`，无 `usvfs_x64.dll`；`PGLite.log` 同刻报 18 条 `textures\mn_footprints\*.dds` 处理失败，但正常启动时也有同样 18 条，不是区别因素。
- A/B 隔离：保持同一 `usvfs_x64.dll`（修复版）、同一 `ModOrganizer.ini` 与 V3 数据，将本地 `E:\MO2-Rust-Portable\ModOrganizer.exe` 换回无后台功能的 `v2.5.2-rs-beta.2` 版本（SHA256 `7BE71B2087A32037...`）后，SKSE 正常加载到主菜单（PGLite ready、`The main menu was held for 650 ms`），不再崩溃。
- 处理：按用户“做不了就算了”的要求整体回退该实验功能；`components/organizer/src/processrunner.cpp` 恢复到 `f5642ad` 状态（移除 `BackgroundLauncherGuard`），README / ARCHITECTURE 移除 `MO2_NO_BACKGROUND_ON_RUN` 与后台驻留说明；本地 `E:\MO2-Rust-Portable\ModOrganizer.exe` 保持 beta.2 无后台版本（稳定，可正常进游戏）。具体是“最小化窗口/降优先级/修剪工作集”哪一项触发启动崩未继续深究。

### 阶段 6 更新 66：重新定位并启用“轻量后台驻留”（trim+priority，不最小化窗口）（2026-12-27 下午）

- 复盘：更新 65 的回退中“第一次成功/第二、三次崩溃”存在混淆变量（第几次启动）。补充 A/B 测试：
  - beta.2 无后台功能 exe：同一 MO2 会话连续两次启动 SKSE 均正常；
  - 测试变体 B（仅降优先级，无最小化、无工作集修剪）：正常加载；
  - 测试变体 A（工作集修剪 + 降优先级，无最小化）：同一 MO2 会话连续两次启动均正常，任务管理器内存仍降到约 30 MB 级；
  - 原始三动作版本（含 `showMinimized()`）：第 2/3 次启动在加载阶段自动崩回桌面（Dump Diver `0x40000015` pure virtual call at `NiSourceTexture::__vecDtor`，`exit`/`execute_onexit_table` 路径，无 usvfs）。
- 结论：触发因素是启动游戏后立即 `showMinimized()` 最小化 MO2 主窗口（很可能改变了前台/窗口/交换链时序或与 UILocker 叠加）；工作集修剪与降优先级安全。
- 最终实现：`components/organizer/src/processrunner.cpp` 的 `BackgroundLauncherGuard` 只保留 `SetPriorityClass(BELOW_NORMAL_PRIORITY_CLASS)` + `SetProcessWorkingSetSize(-1,-1)` 与退出/等待结束后恢复优先级，不最小化窗口（游戏窗口本身会盖住 MO2，不占前台）；`MO2_NO_BACKGROUND_ON_RUN=1` / `MO2_BACKGROUND_ON_RUN=0` 可关闭；测试用 `MO2_BG_TRIM/MO2_BG_PRIORITY` 环境开关已清除。README、`docs/ARCHITECTURE.md` 已更新。
- 验证/产物：`dep_build.ps1 -Dep modorganizer` `DEP_OK`；本地 `E:\MO2-Rust-Portable\ModOrganizer.exe` 更新为最终构建（5,191,168 B，SHA256 `34507527C67AA6083D6D99955C15FDFBFCE426DD98BE04C26C53796A09EAC1F9`）。GitHub 的 `v2.5.2-rs-beta.2` 资产暂未包含本功能。

### 阶段 6 更新 67：发布 v2.5.2-rs-beta.3（含轻量后台驻留）（2026-12-27 下午）

- 打包：将最终 `ModOrganizer.exe`（SHA256 `34507527C67AA6083D6D99955C15FDFBFCE426DD98BE04C26C53796A09EAC1F9`，含 trim+priority、不最小化）与修复版 `usvfs_x64.dll`（`3BDA735C...`）重新打为 `MO2-2.5.2-Rust-Portable.zip`：149,067,149 B，SHA256 `7E18A482EBA925C7127047E42D57CB4BD725CF2F57179F5D2AC5ABF0BFDC6BDC`。
- 验证：全新解压到 `ziptest_beta3` 两轮启动 `alive=True`、`bad_lines=0`（就绪 4.08 s / 0.79 s）；zip 内 exe/usvfs 哈希与构建产物一致。
- 文档：新增 `docs/releases/v2.5.2-rs-beta.3.md`，README“发行版本”将 beta.3 标为推荐、beta.2 保留、beta.1 已废弃。
- 发行：打附注标签 `v2.5.2-rs-beta.3` 并创建 GitHub Pre-release，上传 zip 资产；保持 beta.2 不动。

### 阶段 6 更新 68：v2.5.2-rs-beta.3 后期崩溃，再次回退后台驻留功能（2026-12-27 下午）

- 复测：最终“trim+priority、不最小化”构建在 15:07 又出现一次加载期自动崩溃（Dump Diver `DumpDiver_Skyrim_20261227_150729_Crash`：`0x40000015` pure virtual call at `NiSourceTexture::__vecDtor`，`exit`/`execute_onexit_table` 路径，无 usvfs；崩溃时 PGLite 正完成 mesh/texture 分类）。同一逻辑此前在 14:56 同一 MO2 会话曾连续两次正常，说明该崩溃是概率性触发，trim+priority 也不能保证稳定。
- 处理：再次移除后台驻留功能（`processrunner.cpp` 回到 `f5642ad` 状态，README/ARCHITECTURE 去掉相关说明/环境变量），本地 `E:\MO2-Rust-Portable\ModOrganizer.exe` 换回稳定的 beta.2 版本（SHA256 `7BE71B20...`）。
- 发行状态：将 `v2.5.2-rs-beta.3` 标记为已废弃（GitHub Release 说明顶部加警告、README 改为推荐 beta.2、`docs/releases/v2.5.2-rs-beta.3.md` 加废弃提示）；beta.3 的源码快照与 zip 保留但不再推荐。后台驻留（降内存/CPU）实验到此停止，后续若要再做需先定位该概率性崩溃根因（疑似与 PGLite/CommunityShaders 启动时序或 MO2 进程资源状态改变有关）。</
