# 架构与关键实现说明（ARCHITECTURE）

本文件说明 MO2 2.5.2 Rust 加速版的组件边界、启动数据流与各热路径的实现要点，便于二次开发和回归定位。逐轮实测与回退记录见 [REBUILD-REPORT.md](../REBUILD-REPORT.md)。

## 1. 组件边界

```
┌──────────────────────────── ModOrganizer.exe (C++/Qt, components/organizer) ───────────────────────────┐
│  main.cpp / MOApplication / MainWindow / OrganizerCore / PluginContainer / ModInfo ...       │
│  ├─ 加载 mo2core.dll（Rust cdylib）：mo2core_scan_manifest_binary → 二进制文件树            │
│  ├─ DirectoryRefresher：生成 manifest → 调 Rust → 构建 DirectoryEntry/FileEntry 树          │
│  ├─ UsvfsConnector：批量映射 API / 预建 / 校验复用                                          │
│  └─ 插件(DLL + Python + C# Fomod)                                                          │
└──────────────┬───────────────────────────────┬──────────────────────────────┬──────────────┘
               │ C ABI                          │ C ABI (usvfs_x64.dll)         │ 插件 ABI
        mo2core.dll (Rust)              usvfs_x64.dll (C++, 注入游戏进程)   components/plugins/*
   walk/merge/serialize/export        批量建树/签名/校验/共享内存重定向树      plugin_python / installer_fomod_csharp 等
```

- **Rust 只负责目录刷新热路径**（最大的性能瓶颈）：没有把整个 MO2 重写成 Rust，也无需改动插件 ABI/整合包兼容性。
- **组织层仍是原版 MO2 2.5.2 C++/Qt**，在其上做了启动/体验优化与 Rust/USVFS 衔接。
- **USVFS 仍为注入式 C++ 共享内存 VFS**，但把建树/校验路径改写为批量接口并加入内容签名缓存。

## 2. 启动时间线（GUI 启动）

当前实现的关键路径（时间为 V3test 实测量级，随负载波动）：

1. `main()`：设置 `AA_EnableHighDpiScaling` / `AA_ShareOpenGLContexts`；在构造 `MOApplication` 前调用 `startEarlySplashDecode()` —— worker 线程只用 **COM/WIC** 解码 `<appdir>/splash.png` 到 BGRA 字节缓冲（绝不调用 QtGui API，避开 `QApplication` 构造前 QtGui 竞态）。
2. `MOApplication::setup()`：
   - 顶部日志/检查后立即 `startEarlyPythonPreinit()`（如果 `plugins/plugin_python/dlls/runner.dll` 存在）：worker 线程用 isolated `PyConfig` 完成 `Py_InitializeFromConfig` + `__main__/sys/mobase` 导入 + `configure_python_stream/logging`，随后 `PyEval_SaveThread()`；再 `startEarlyClrWarm()` 启动 worker 加载 `plugins/installer_fomod_csharp.dll` 并调用导出 `mo2WarmClr()`（只触碰托管类型，不创建 QObject）。
   - 读 `Settings`（约 45–65ms），随后立即用预解码的 WIC 图像构造并显示设好 topmost/半透明/居中的轻量 `MOSplash`（`splash@~47–49ms`，`pixmap 3–4ms` 无同步解码）。
   - `log and checks`（2–3ms，环境/模块扫描延后）、`NexusInterface`（0ms）、`OrganizerCore`（~17ms）、`PluginContainer::loadPlugins()`（`plugins` 43–53ms：Python preinit 在到达 Python Proxy 前已完成；C# 插件 CLR 已预热，`QPluginLoader::instance()` 仅 ~3ms）。
   - `OrganizerCore setup`（~65–80ms）：`updateModInfoFromDisc()` 中 `ModInfoRegular::preReadMeta` 用 worker 线程并行预读 778 个 mod 的 meta.ini（原始字节缓存 `mod_meta_cache.dat`）、birthTime、*.bsa/*.ba2 列表；主线程 `createFrom()` 只应用 `ModInfoPreRead` 快照并创建对象（create ~48–53ms）。
   - `run()`：显示 splash → `m_core->startDeferredRefresh()` 启动目录刷新（background）→ tutorials/style → `MainWindow` 构造（~55–70ms：setupUi ~17ms、toolbar ~14ms（其中 `TaskProgressManager::tryCreateTaskbar` 的 winId 原生窗口创建 ~13ms）、setupModList 3ms、refreshProfiles ~5ms、post ~7ms）→ `show()`（~45–60ms：Qt 布局/样式/窗口映射）→ 首次 `paintEvent`（首帧；日志 `MainWindow first paint`）。
   - 首帧期间 `MainWindow` 构造函数把主线程临时设为 `THREAD_PRIORITY_ABOVE_NORMAL`，在 `paintEvent` 首次绘制后恢复（与低于普通优先级的刷新 worker 竞争时降低首帧抖动）。
3. 首帧后：
   - `directoryStructureReady`（刷新完成）→ `QTimer::singleShot(0)`：`startConflictWarm()`（4 个 worker 预热 778 个 mod 的冲突标志，立即复用）+ `prebuildVfsMapping()`（后台构建 VFS 映射，~530–580ms）。
   - 首帧后 300ms：`deferred column widths` 精确列宽扫描（复用已预热的冲突缓存，10–11ms），完成后 `joinConflictWarmers()`。
   - 3500ms：延迟诊断（env dump、OpenSSL 版本等）。

> 重要约束：所有“在 `QApplication` 构造前的后台工作”只能使用纯 OS/COM API；QtGui 对象（QImage/QPixmap 等）只能在主线程或 `QApplication` 之后安全使用。

## 3. 目录刷新（Rust `mo2core` + C++ 集成）

入口：`OrganizerCore::refreshDirectoryStructure()` → `DirectoryRefresher::refresh()` → `refreshLooseFilesWithRust()`（默认；`MO2_RUST_REFRESHER=0` 或 `mo2core.dll` 加载失败时回退原 C++ 遍历）。

### 3.1 manifest
C++ 构造 active origins（game Data 优先 + enabled mods 按优先级 + Overwrite）：每行 `priority\tname\tpath`（`path` 用 `GetFinalPathNameByHandleW` 解析 junction 真实目录并静态缓存），UTF-8。

### 3.2 Rust 扫描（`rust/mo2core/src/scan.rs`）
- **walk**：`NtOpenFile` 打开 origin 根 → `NtQueryDirectoryFile` 流式枚举（每 worker 每深度复用 256KB 缓冲）；子目录用相对父句柄打开（`RootDirectory`，`NtOpenFile` + `FILE_GENERIC_READ`/`SYNCHRONOUS_IO_NONALERT|OPEN_FOR_BACKUP_INTENT`），DFS 递归。每个条目生成 `RawEntry { lc: String(小写完整相对路径), disp: DispName, is_dir }`；`DispName` 对短文件名（≤22 字节）内联存储原始大小写文件名（目录存完整路径），避免每文件两次路径 `String` 分配。
- **merge**（`merge_walked`）：串行遍历所有 `RawEntry`：目录按“首源优先”写入全局 `dir_disp`；文件按父目录路径 FNV-1a 分配到最多 8 个 bucket；随后每 bucket 一个线程并行合并到 `FastMap<String, FileNode>`（自定义 FxHash 风格 hasher）：首次出现时用父目录显示名 + 内联文件名组成显示路径追加到分片 `arena: Vec<u8>`，`FileNode { disp_off, disp_len, primary, alts }`（单来源文件 `alts` 为空、不分配）；出现多次时 `alts.push(origin)`。`cleanStructure` 排除（根级 `meta.ini`/`readme.txt` 与 `fomod/` 前缀）直接在插入前跳过，无需二次扫描。
- **sort**：仅对有多来源的 `FileNode` 按 origin 优先级排序（`primary` = 最高优先级来源，`alts` 升序）。
- **binary export**（`run_scan_binary`）：布局（小端 u32）：header `{magic 0x4D4F3243, version=1, originCount, fileCount, altPoolCount}` → table `{dispOffset, dispLen, primaryOrigin, altCount, altStart}`（每项 20B）→ pool（alt origin 索引）→ blob（UTF-8 显示路径）。输出缓冲按分片切出互不重叠的 table/pool/blob 区间，每分片一个线程通过 raw base pointer 并行写入（与串行逐字节一致，CLI 校验 sha256 不变）；随后分片并行 drop。
- C ABI（`abi.rs`）：`mo2core_scan_manifest_binary(manifest, threads, &len)`、`mo2core_free_buffer`、`mo2core_set_worker_priority`（启动/空闲刷新 worker 优先级 ±1）、`mo2core_version`；文本接口（`mo2core_scan_manifest_text` 等）保留给 CLI/对照。
- 线程数：`max(refresh_thread_count, min(hw*4/3, 16))`；`MO2CORE_TRACE_FILE` 输出 `walk/merge/serialize/drop` 细项耗时。

### 3.3 C++ 建树（`directoryrefresher.cpp` / `shared/directoryentry.cpp` 等）
- 解析 binary header，创建 `FilesOrigin`（顺序与 manifest 一致）。

- `FileRegister::reserveFiles(fileCount)` 预分配 `deque<shared_ptr<FileEntry>>`；`buildShard` 按 FNV(父目录) 分 shard（`<=16` 线程）并行处理记录：`dirCache<string_view, DirectoryEntry*>` 缓存父目录；`subDirectoryFromRust` 递归建目录并加锁；`addFileFromRust/addFileWithOrigins` 中计算小写名，`createFileConcurrent` 占用预分配槽位 + 建 `FileEntry`，并把文件名插入 `DirectoryEntry::m_Files`（`std::map<wstring, FileIndex>`）与 `m_FilesLookup`（`unordered_map<wstring_view, FileIndex>`，view 指向 map key）；同时累积目录直系来源位图 `m_RustOriginBits` 与延迟 `origin.addFile()` 列表 `m_RustOriginAdds`。
- `finishRustTree(originCount)`：一次递归用位图 OR 计算每个目录子树来源并写入 `m_Origins`，同时按来源批量 `addFiles()` 填 `FilesOrigin` 文件列表（替代逐文件 `propagateOrigin`）。
- steal（unmanaged DLC/CC）→ BSA（若开启 `archive_parsing_experimental`，bsatk 解析并 `addFiles`）→ `sortMarkedOrigins()`（BSA/steal 触碰条目按优先级规范化）→ 发射 `m_lastFileCount` 与刷新结束信号。

### 3.4 C++ 侧 `ModInfo` 预读（`modinfo.cpp` / `modinforegular.cpp`）
- `ModInfoPreRead` 快照 + `ModInfoRegular::preReadMeta`：worker 线程用相同 QSettings 调用序列读 meta 字段、`QFileInfo.birthTime()`、`FindFirstFileW` 扫描根目录 `*.bsa/*.ba2`；`meta.ini` 原始内容按 (mtime,size,dirMtime) 缓存到 `mod_meta_cache.dat`（内存快速 INI 解析，若失败回退 QSettings），后台预加载缓存线程在启动早期读入。
- `ModInfo::updateFromDisc`：先并行 preReadMeta（`refreshThreadCount` 线程），再主线程按序 `createFrom(dir, core, &pre[i])`；`createFrom` 内部用 `ModInfoRegular(path, core, pre)` 应用快照；unmanaged (DLC/CC) 对象创建移到 treeJoin 等待重叠窗口。

## 4. VFS（USVFS：批量建树 + 签名校验复用）

### 4.1 批量建树 API
- `usvfsVirtualLinkDirectoriesStaticBatch(requests, count, threadCount)`：
  - **Stage 1（worker 池并行）**：对每个 directory request 用相对句柄流式枚举源目录（`openRoot` + `openRelativeDirectoryForEnumeration` + 64KB `NtQueryDirectoryFile` 循环）生成内存条目 `{nameU8, linkTarget, inverseDest, parentSlot, isDir/inverse}`；枚举时同步累积该请求的 128-bit 内容签名（请求根 `source/dest/flags` 哈希一次，条目只哈希 `nameU8/parentSlot/isDir/inverse` 与条目数；`linkTarget/inverseDest` 由根+父链推出，不重复哈希）。
  - **Stage 2（主线程，按请求原顺序插入）**：等相应请求 `ready` 后，在共享内存 `redirectionTable` 中为请求根 `addChildNode`，然后按枚举顺序把每个条目作为直接子节点插入（`parentSlot` 数组保存父 `NodePtr`），文件用 `RedirectionDataView`（不产生临时 `std::string`），目录用 `RedirectionDataLocal`；覆盖语义与原逐请求路径一致；`bad_alloc` 时 `grow()` 后整批重试。
  - 节点构造优化：`DirectoryTree` 数据移动构造（避免共享字符串二次分配/拷贝）、`m_Name` 使用 `std::string_view` 指向 map key（不存两份名字）。

### 4.2 校验复用
- **签名校验 API**：`usvfsVirtualLinkDirectoriesStaticBatchSignature(requests, count, threadCount, &lo, &hi)` 使用“仅哈希枚举”路径 `hashBatchRequest → hashDirBatch → hashEnumEntry`：栈缓冲 `char nameBuf[2048]` 直接 UTF-16→UTF-8（ASCII/2/3/4 字节手写，孤立代理回退 `WideCharToMultiByte`），不建 `BatchLinkEntry`、不分配字符串；结果与构建路径签名逐位一致（`hashEntryCount` 参与）。
- **树代次**：`TreeContainer::m_TreeMeta->generation`（atomic）在 `addFile/addDirectory/addChildNode/clear` 时递增；`grow()/activateSHM` 新共享块保留 `prev+1`；`maptracker::removeFromTree` 与 `usvfsClearVirtualMappings` 也递增；`usvfsMappingGeneration()` 暴露给控制器。
- **控制器（`UsvfsConnector`，`usvfsconnector.cpp`）**：缓存上次构建的 `MappingType`、映射列表哈希、树代次、内容签名（sum/xor）。`updateMapping(mapping)` 若列表与代次匹配，先调签名 API 重枚举磁盘（~57–59ms），签名一致直接 `VFS mapping reused, validated ...` 复用共享树；任何映射/内容/代次变化则 `usvfsClearVirtualMappings()` + 批量重建并更新缓存。映射数 > 2048 禁用缓存。
- **空闲预建**：`OrganizerCore::prebuildVfsMapping(customOverwrite)` 检查无运行中的 USVFS 进程后，用当前 profile + 选中 exe 的 `custom_overwrites` 生成映射列表交给 `UsvfsConnector::prebuildMapping`（独立 `m_PrebuildThread`，受 `m_UpdateMutex` 串行化）；`beforeRun` 中 `updateMapping` 会 `joinPrebuild()` 再做校验。`MO2_VFS_PREBUILD_TEST_MS` 钩子仅用于 CLI 测试。
- **触发时机**：`MainWindow` 连接 `OrganizerCore::directoryStructureReady` → `QTimer::singleShot(0)` → 先 `startConflictWarm()` 再 `prebuildVfsMapping()`。不能提前到刷新完成之前：`fileMapping()` 访问 profile/ModInfo 时与刷新共享锁会阻塞（实测阻塞 ~170–184ms，见更新 54）。

## 5. 插件侧提前初始化

### 5.1 Python（`components/plugins/plugin_python/src/runner/pythonrunner.cpp`）
- `runner.dll` 导出 `mo2PythonPreinitStart()`：由 organizer 在日志初始化后（settings 读取前）调用。首次调用创建 `g_PreinitThread`：在 worker 线程用与 `PythonRunner::initialize` 相同的 isolated `PyConfig`（`parse_argv=0, install_signal_handlers=0, site_import=1, optimization_level=2`，搜索路径 `libs/pythoncore.zip`, `libs`, pluginDataPath）执行 `py::initialize_interpreter`，然后在该线程 import `__main__/sys/mobase` 并 `configure_python_stream/logging`，最后 `PyEval_SaveThread()`；状态存 `g_PreinitState`（0 none/1 running/2 ok/3 failed）。
- `PythonRunner::initialize()`：若 `g_PreinitState!=0`，`joinPreinit()` 并返回状态；失败时回退原主线程初始化路径。worker 线程持有 CPython 主 tstate，后续主线程 Python 调用走 pybind11 常规 `gil_scoped_acquire`（创建临时 tstate）。
- **踩坑记录**：不要在主线程用 `PyGILState_Ensure/Release` 或 `PyEval_RestoreThread(worker tstate)` 去接管 worker 初始化的解释器——前者会删除临时 tstate 致 pybind11 TLS 悬空指针崩溃（0xC0000005/0xC0000374），后者主线程 gilstate TSS 未绑定导致 `PyGILState_Ensure` 重入已持有的 GIL 而死锁。
- `overrides/PyQt6/__init__.py`：去掉 `pkgutil.extend_path` 导入链。

### 5.2 C# Fomod 插件（`components/plugins/installer_fomod_csharp/src/csharp_interface.cpp`）
- `installer_fomod_csharp.dll` 是 C++/CLI 混合程序集；首次 `QPluginLoader::instance()` 触发 ~23ms CLR 初始化。导出 `mo2WarmClr()`（访问 `System::Reflection::Assembly::GetAssembly(BaseScript::typeid)` + `GC::KeepAlive`）只让 CLR 启动，不创建插件 QObject。
- organizer 的 `startEarlyClrWarm()` 在 worker 线程 `LoadLibraryExW(..., LOAD_WITH_ALTERED_SEARCH_PATH)` 后调用该导出；之后主线程正常创建插件对象（~3ms）。`MO2_NO_CLRWARM` 可关闭。

### 5.3 DDS Preview / BAIN Wizard
- `components/plugins/preview_dds/src/DDSPreview.py` 为轻量壳，首次真正需要预览时 import `plugins/data/DDSPreviewImpl.py`（源码 `components/plugins/preview_dds/src/data/DDSPreviewImpl.py`）；`components/plugins/installer_wizard/src/installer.py` 将 Qt/ANTLR 等重导入延迟到 `install()` 内。

## 6. UI 启动体验优化

- **列宽冻结/延迟校正**：`MainWindow` 构造期将 `ResizeToContents` 列切为固定占位宽度（避免 `show()` 期间反复扫描 778 行），`paintEvent` 首帧后（`m_DeferredWidthColumns`）在首帧绘制后 300ms 计算真实内容宽度；`ModListView::contentWidthHint(col)` 封装 `QTreeView::sizeHintForColumn`；`finalizeFrozenModListWidths()` 仅在需要时应用。
- **冲突预热**：`MainWindow::startConflictWarm()`/`joinConflictWarmers()`：4 个 worker 按共享原子索引遍历所有 mod 调用 `getConflictFlags()`；在 `directoryStructureReady` 的 0ms 定时器里立即启动，延迟列宽回调复用并 join；`cleanup()` 开头也会 join。
- **splash 提前显示**：`MOApplication::setup()` 读完 settings 后即用预解码 WIC 图显示 `MOSplash`（`QLabel` 半透明 topmost 居中，`activateWindow` 保持原样）；`run()` 复用该 splash。
- **延后诊断/注册**：`registerAsNXMHandler(false)` 延后 200ms；环境/OpenSSL 版本诊断延后 3500ms；`QProgressDialog` 仅在 mapping>2048 构造；WebEngine `defaultProfile()` 延迟到首次真正创建 WebEngine 视图前（`webengineprofileconfig.h`）。
- **主线程提权**：`MainWindow` 构造开始保存 `GetThreadPriority` 并设为 `THREAD_PRIORITY_ABOVE_NORMAL`，首帧 `paintEvent` 恢复；刷新 worker 在启动期保持低于普通优先级（`mo2core_set_worker_priority(-1)` / usvfs 不抢主线程）。
- **后台驻留（实验性，默认开启）**：`ProcessRunner::postRun()` 在等待游戏进程期间用 `BackgroundLauncherGuard`（`processrunner.cpp`）记录主窗口状态与 `GetPriorityClass`，在 UILocker 锁会话建立后、进入等待前调用 `showMinimized()` 把 MO2 退到后台，设置 `BELOW_NORMAL_PRIORITY_CLASS` 并调用 `SetProcessWorkingSetSize(-1,-1)` 修剪工作集；等待结束后恢复原优先级，并按之前状态 `showMaximized()`/`showNormal()` + `raise()`/`activateWindow()`。仅当 GUI 主窗口可见时生效（CLI 无窗口不触发）；`MO2_NO_BACKGROUND_ON_RUN=1` 或 `MO2_BACKGROUND_ON_RUN=0` 关闭。

## 7. 关键文件索引

| 功能 | 位置 |
|---|---|
| Rust 扫描/合并/导出 | `rust/mo2core/src/scan.rs`, `abi.rs`, `manifest.rs`, `lib.rs`；测试 `rust/mo2core/tests/synthetic.rs` |
| 刷新集成/BSA/steal/建树 | `components/organizer/src/directoryrefresher.cpp`, `shared/directoryentry.cpp/.h`, `shared/fileentry.cpp/.h`, `shared/fileregister.cpp/.h`, `shared/filesorigin.*` |
| ModInfo 预读/缓存 | `components/organizer/src/modinfo.cpp`, `modinforegular.cpp/.h` |
| 启动/主窗口/splash/插件预热 | `components/organizer/src/main.cpp`, `moapplication.cpp/.h`, `mainwindow.cpp/.h`, `plugincontainer.cpp` |
| VFS 连接器/预建/复用 | `components/organizer/src/usvfsconnector.cpp/.h`, `organizercore.cpp`（`prebuildVfsMapping`, `beforeRun`） |
| USVFS 批量/签名/枚举 | `components/usvfs/src/usvfs_dll/usvfs.cpp`, `components/usvfs/src/shared/tree_container.h`, `directory_tree.h`, `winapi.*`, `maptracker.h`, `redirectiontree.h` |
| Python 预初始化 | `components/plugins/plugin_python/src/runner/pythonrunner.cpp` |
| C# CLR 预热 | `components/plugins/installer_fomod_csharp/src/csharp_interface.cpp` |
| 插件补丁 | `components/plugins/preview_dds/...`, `components/plugins/installer_wizard/src/installer.py` |
| PyQt6 覆盖文件 | `overrides/PyQt6/__init__.py` |
| 构建/打包/探针脚本 | `scripts/`（说明见 `scripts/README.md`） |
