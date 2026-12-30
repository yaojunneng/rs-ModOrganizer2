# MO2 2.5.2 Rust 加速版（rs-ModOrganizer2）

以 **Mod Organizer 2 (MO2) 2.5.2** 为基础、在关键热路径上侵入式引入 **Rust** 的混合重写版：
- 保留 MO2 2.5.2 的 C++/Qt 外壳与完整插件/实例/整合包兼容性；
- 把最慢的热路径——**目录刷新（185k+ 文件扫描、去重、来源/冲突合并、二进制树导出）**——用 Rust 重写为 `mo2core.dll`；
- 同步优化 **USVFS 虚拟文件系统构建/校验**、**启动关键路径**（splash、插件加载、Python/CLR 预热、刷新与 VFS 预建衔接）与**首帧后体验**；
- 在真实大型整合包实例（V3：769 个 mod 目录、约 185,408 个松散文件、239 个 BSA、约 13 GB 归档）上持续用探针/基准验证正确性与耗时。

> 说明：本仓库是单仓库布局，按“Rust 内核 / 上游组件 / 覆盖文件 / 脚本 / 文档”分层组织（见下）。第三方预编译依赖（Qt、Boost、Python、OpenSSL 等，约数十 GB）与打包好的便携 zip 不在仓库内，获取与布局见 [docs/BUILD.md](docs/BUILD.md)；各组件上游来源与改动摘要见 [docs/COMPONENTS.md](docs/COMPONENTS.md)。

## 发行版本

- **`v2.5.2-rs-beta.5`（预发行，推荐）**：[GitHub Release](https://github.com/yaojunneng/rs-ModOrganizer2/releases/tag/v2.5.2-rs-beta.5) · [发行说明](docs/releases/v2.5.2-rs-beta.5.md) —— 便携测试包 `MO2-2.5.2-Rust-Portable.zip`（197,031,586 B，SHA256 `3D73FA30608FF73018928186FF096292613EA37C5C4BA2E7D69CAE9E4D27DC15`）；在 beta.4 基础上带入 `basic_games` Python 预热（`loadPlugins` 热态中位 253.5→201.5 ms）、BSA `loadOrder` 前缀预计算与窗口翻译器加载去重（`MainWindow setup` 中位 141→125.5 ms）。
- **`v2.5.2-rs-beta.4`（预发行，上一版）**：[GitHub Release](https://github.com/yaojunneng/rs-ModOrganizer2/releases/tag/v2.5.2-rs-beta.4) · [发行说明](docs/releases/v2.5.2-rs-beta.4.md) —— 便携测试包 `MO2-2.5.2-Rust-Portable.zip`（196,708,946 B，SHA256 `EC59520AFE77C77DAA639811F6B1E3178E9C20B4532667F7C05DC2CC622B00B4`）；含 USVFS/扫描提速、Rust meta/cmdline 模块、官方 106 插件（含 PythonRunner 导入修复）与 35 语言/23 主题。
- **`v2.5.2-rs-beta.2`（预发行，上一稳定版）**：[GitHub Release](https://github.com/yaojunneng/rs-ModOrganizer2/releases/tag/v2.5.2-rs-beta.2) · [发行说明](docs/releases/v2.5.2-rs-beta.2.md) —— 便携测试包 `MO2-2.5.2-Rust-Portable.zip`（149,066,514 B）；修复 USVFS 共享内存节点名跨进程失效导致的游戏内启动崩溃。
- **`v2.5.2-rs-beta.3`（已废弃）**：[GitHub Release](https://github.com/yaojunneng/rs-ModOrganizer2/releases/tag/v2.5.2-rs-beta.3) · [发行说明](docs/releases/v2.5.2-rs-beta.3.md) —— 已知问题：实验性“轻量后台驻留”会在部分启动中导致游戏加载期崩溃（`NiSourceTexture` 纯虚调用），请勿使用。
- **`v2.5.2-rs-beta.1`（已废弃）**：[GitHub Release](https://github.com/yaojunneng/rs-ModOrganizer2/releases/tag/v2.5.2-rs-beta.1) · [发行说明](docs/releases/v2.5.2-rs-beta.1.md) —— 已知问题：游戏内 SKSE/SkyrimSE 枚举目录会崩溃，请勿使用。

## 多语言与主题

- **主题**：已从官方 2.5.2 发行包补齐至 **23 套 QSS**（含 `1809 Dark Mode`、`Paper Automata/Dark/Light/White Mono/Black Mono`、`Transparent-Style-*` 与原有 12 套）+ 完整图标资源目录 + Qt 内置风格；设置 → Theme 自动发现，Rust 内核不涉及样式。
- **多语言**：已从官方 2.5.2 发行包导入 **663 个非空 `.qm`（35 种语言码，含 `organizer_zh_CN.qm` 274,567 B、`organizer_zh_TW.qm` 261,258 B）**；Qt `QTranslator` + 设置 → General → Language 自动扫描 `translations/organizer_<lang>.qm` 并按同名语言码加载插件 `.qm`。构建根实测 `language=zh_CN` 日志 `loaded language zh-Hans-CN`，`style=Paper Dark.qss` 启动正常。
- **复现导入**：`scripts/package/install_i18n_themes.ps1 -SourceDir <官方 2.5.2 解压目录> -BuildRoot <构建根> -LocalRoot <便携版> -Apply` 校验 QM 魔数并增量导入，不改 `ModOrganizer.ini`。
- **自带插件（全游戏通用）**：已与官方 2.5.2 对齐为 **106 个插件**（含 15 个游戏支持 DLL、`basic_games` 100+ 游戏、全部工具/安装器/Python 插件），只补缺不覆盖本项目定制插件；`scripts/package/install_official_plugins.ps1 -Apply` 可复现，`-SkyrimOnly` 可选 22 插件轻量子集。
- **插件加载预热优化**：Python 预初始化 worker 顺带预导入 `basic_games` 包及其 `games.*` 子模块并缓存 `BasicGame.setup()` 商店扫描结果（插件对象仍由主线程实例化，加载插件集合一致）：官方 106 插件配置下 `loadPlugins()` 热态中位约 227 → 181 ms（省约 46 ms）；`MO2_NO_BASICGAMES_PREWARM=1` 可关闭预热。注：性能表中 43–53 ms 为早期精简 22 插件配置数值。
- **上游缺陷修复**：`PythonRunner::load` 单文件 `.py` 分支补上 `ensureFolderInPath(QFileInfo(identifier).absolutePath())`，解决 `FNISPatches.py`/`FNISToolReset.py` 导入同级 `FNISTool` 报 `ModuleNotFoundError` 的问题；全量 106 插件 0 错误，稳态 `loadPlugins()` 241–248ms。

## 仓库结构

```
.
├─ README.md                    本文件：项目总览
├─ REBUILD-REPORT.md            阶段 1–6 的完整工程日志（追加式，含实测数据与回退记录）
├─ LICENSE                      GPLv3（源自 Mod Organizer 2）
├─ docs/
│  ├─ BUILD.md                  依赖、构建根布局、各组件构建/打包/测试步骤
│  ├─ ARCHITECTURE.md           数据流与各组件改动说明
│  └─ COMPONENTS.md             各组件上游来源/基线提交、改动摘要、仓库↔构建根路径映射
├─ rust/
│  └─ mo2core/                  Rust crate `mo2core`（cdylib + CLI + 合成测试）
├─ components/
│  ├─ organizer/                MO2 2.5.2 organizer C++/Qt 源码（含本项目全部启动/UI/刷新集成改动）
│  ├─ usvfs/                    ModOrganizer USVFS 源码（含批量建树/签名校验改动；asmjit/spdlog/udis86 一并纳入）
│  └─ plugins/
│     ├─ plugin_python/          Python 插件代理（含 mo2PythonPreinitStart 提前初始化）
│     ├─ installer_fomod_csharp/ C# Fomod 安装器插件（含 mo2WarmClr CLR 预热导出）
│     ├─ preview_dds/            DDS 预览插件（轻量壳 DDSPreview.py + 延迟实现 DDSPreviewImpl.py）
│     └─ installer_wizard/       BAIN Wizard 安装器（延迟导入的 installer.py）
├─ overrides/
│  └─ PyQt6/__init__.py         第三方覆盖文件：移除 pkgutil.extend_path 链的 PyQt6 6.7.1 __init__.py
├─ scripts/
│  ├─ README.md                 脚本与环境变量说明
│  ├─ build/                    dep_build.ps1、build_usvfs2.bat、build_vfstest.bat
│  ├─ package/                  make_portable3.ps1、pack_portable.ps1、rebuild_zip3.ps1
│  ├─ test/                     probe_startup*.ps1、measure_startup.ps1、measure_mem.ps1、run_vfstest.ps1、run_shot.ps1
│  └─ assets/portable/          便携包模板（README.txt、Run_V3_Dataset.cmd、profile_default INI 模板）
└─ .gitignore
```

构建根（参考 `E:\Modding\projects\mo2-rust-rebuild`）不在仓库内，用于存放第三方依赖与构建产物；脚本通过 `MO2_BUILD_ROOT`、`MO2_QT_ROOT` 等环境变量或同名参数定位，详见 [scripts/README.md](scripts/README.md) 与 [docs/BUILD.md](docs/BUILD.md)。

## 核心组件与上游来源

| 仓库内路径 | 上游来源 | 本项目改动要点 |
|---|---|---|
| `components/organizer/` | Mod Organizer 2 v2.5.2（`ModOrganizer2/modorganizer`） | Rust refresher 集成（`directoryrefresher.cpp` 等）、启动优化（splash WIC 提前解码、Python/CLR 预热、UI 线程提权、VFS 预建 0ms 触发、冲突预热）、`ModInfo` 预读缓存/并行刷新、列宽冻结与延迟校正、诊断延后等 |
| `rust/mo2core/` | 本项目独立 crate（无第三方 crate 依赖） | `mo2core.dll`：NT 原生遍历（相对句柄+NtQueryDirectoryFile）、分片并行 merge（内联文件名、字节 arena、FxHash）、并行二进制序列化、cleanStructure 前移；C ABI `mo2core_scan_manifest_binary` / `mo2core_free_buffer` / `mo2core_set_worker_priority` / `mo2core_version` |
| `components/usvfs/` | ModOrganizer2/usvfs（MO2 2.5.2 配套版本，含 asmjit/spdlog/udis86 子模块） | 目录映射批量 API `usvfsVirtualLinkDirectoriesStaticBatch`（并行枚举+串行插入、节点数据移动构造、名字单份）、128-bit 内容签名与树代次、仅哈希校验枚举 `usvfsVirtualLinkDirectoriesStaticBatchSignature`、`usvfsGetLastBatchSignature`、`usvfsMappingGeneration` |
| `components/plugins/plugin_python/` | ModOrganizer2/modorganizer-plugin_python（上游 `e11d5ec`） | `runner.dll` 导出 `mo2PythonPreinitStart()`：worker 线程完成 CPython 初始化 + `mobase`/PyQt6 导入 + 流/日志配置；`PythonRunner::initialize()` 只 join/回退 |
| `components/plugins/installer_fomod_csharp/` | ModOrganizer2/modorganizer-installer_fomod_csharp（上游 `4928105`） | 导出 `mo2WarmClr()`，供 organizer 后台预触发 CLR 初始化（不创建插件 QObject） |
| `components/plugins/preview_dds/` | ModOrganizer2/modorganizer-preview_dds（上游 `028af7e`） | 拆分轻量插件壳 `DDSPreview.py` + 延迟加载的 `data/DDSPreviewImpl.py`，避免启动时导入 QtOpenGL/DDS 解析器（约 200ms） |
| `components/plugins/installer_wizard/` | ModOrganizer2/modorganizer-installer_wizard（上游 `e510e1c`） | `installer.py` 将 Qt/ANTLR 等重导入延迟到实际安装时 |
| `overrides/PyQt6/__init__.py` | PyQt6 6.7.1（随自编译 Python 3.12.3 提供） | 移除 setuptools `pkgutil.extend_path` 导入链（启动约节省 ~25ms 级别的包初始化） |

各组件更详细的上游基线提交、改动摘要与仓库↔构建根路径映射见 [docs/COMPONENTS.md](docs/COMPONENTS.md)。

## 性能与优化摘要（本机实测，数值随机器负载波动）

| 环节 | 优化前 | 当前（代表性数值） | 说明 |
|---|---|---|---|
| 目录刷新总体（V3test 185,408 文件 / 518 来源） | 原版 C++ 路径约 1.6s 级（单次刷新） | Rust 刷新内核 `binary export 115–125 ms`，应用内 `scan 107–125 ms`、`refresh 约 290–330 ms` | Rust 并行遍历 + 分片 merge + 并行序列化 + 零分配校验；BSA 解析仍走 C++ bsatk |
| 启动 `plugins` 阶段 | 128–135 ms | 43–53 ms | Python 预初始化提前 + `installer_fomod_csharp` CLR 后台预热（`~23ms -> ~3ms`） |
| 首帧（日志起点→MainWindow first paint） | 500ms 级 | 约 350–420 ms（负载相关） | splash 提前显示 + WIC 提前解码 splash + 主线程首帧前临时提权 + 插件/核心阶段优化 |
| 首帧后延迟列宽校准（UI 卡顿） | 74 ms | 10–11 ms | `directoryStructureReady` 立即预热 778 个 mod 冲突标志 |
| VFS 映射预建（空闲后台） | 2700 ms 级（早期批次实现） | 约 530–580 ms | USVFS 共享内存树批量建树：节点数据移动构造、单份名字、相对句柄枚举、批量哈希签名 |
| 启动/切 mod 后 Launch 校验复用 | 107–143 ms | 57–59 ms | 仅哈希枚举 + 128-bit 内容签名 + 树代次，无需改动时直接复用共享映射 |

更完整的逐轮记录、每次实验与负结果见 [REBUILD-REPORT.md](REBUILD-REPORT.md)；架构与关键实现说明见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。

## 环境变量开关

| 变量 | 作用 |
|---|---|
| `MO2_RUST_REFRESHER=0` | 强制回退原 C++ 目录刷新（缺省或为 1 时优先 Rust 后端，`mo2core.dll` 缺失/失败自动回退） |
| `MO2_META_RUST` | `meta.ini` 键值提取后端：`0`=C++、`1`（缺省）=Rust+回退、`compare`=双跑逐键值比对 |
| `MO2_ENV_RUST` | 命令行拆分后端：`0`=C++、`1`（缺省）=Rust+回退、`compare`=双跑+7 样本自检 |
| `MO2_NO_PYPREINIT` | 关闭 Python 提前初始化（回退为 Python Proxy 加载时在主线程初始化） |
| `MO2_NO_CLRWARM` | 关闭 C# Fomod 插件 CLR 后台预热 |
| `MO2_NO_FONTWARM` / `MO2_NO_MIMEWARM` / `MO2_NO_SPLASH_WARM` | 关闭对应的后台预热线程（调试用） |
| `MO2_EVENTPROF` | 开启 `show()` 期间按事件类型的耗时统计日志（诊断用） |
| `MO2_VFS_PREBUILD_TEST_MS` | CLI 测试钩子：`beforeRun` 先触发 VFS 预建并等待指定毫秒，用于验证复用校验路径 |
| `MO2_REFRESH_TEST_MS` | 测试钩子：启动后指定毫秒触发一次额外刷新 |
| `MO2CORE_TRACE` / `MO2CORE_TRACE_FILE` | 输出 Rust 扫描内部阶段（walk/merge/serialize/drop）耗时 |

脚本使用的环境变量（`MO2_BUILD_ROOT`、`MO2_QT_ROOT`、`MO2_CMAKE_GENERATOR`、`MO2_VCVARS64`、`MO2_PLATFORM_TOOLSET`、`MO2_PORTABLE_ZIP`、`MO2_7ZIP`、`MO2_VFSTEST_SOURCE_FILE`）见 [scripts/README.md](scripts/README.md)。

## 快速构建/测试

完整步骤（依赖版本、目录布局、各组件命令、便携包打包、回归测试）见 **[docs/BUILD.md](docs/BUILD.md)**。最常用命令：

```powershell
# 先指向你的构建根与 Qt 安装目录
$env:MO2_BUILD_ROOT = 'E:\Modding\projects\mo2-rust-rebuild'
$env:MO2_QT_ROOT    = 'E:\Modding\_deps\qt-6.7.1\6.7.1\msvc2019_64'

# Rust 内核 + 测试（产物复制到 <BuildRoot>\mo2\install\bin\mo2core.dll）
cd rust\mo2core; cargo test --release; cargo build --release

# 主要组件构建
powershell -File scripts\build\dep_build.ps1 -Dep modorganizer
powershell -File scripts\build\dep_build.ps1 -Dep plugin_python
powershell -File scripts\build\dep_build.ps1 -Dep installer_fomod_csharp
cmd /c scripts\build\build_usvfs2.bat

# 验证
powershell -File scripts\test\probe_startup.ps1      # 启动探针 + 分段耗时日志
powershell -File scripts\test\run_vfstest.ps1        # CLI VFS 重定向验证（期望 OPEN_OK n=16 bytes=FA57...）
```

## 已实现的主要优化（按主题）

- **刷新（Rust 热路径）**：并行 NT 遍历（相对句柄递归、每 worker 复用 256KB 枚举缓冲区）、目录大小写首源规则、分片并行 merge（单来源文件零堆分配 origins、短文件名内联、分片字节 arena、FxHash）、并行二进制序列化（逐字节与串行一致）、cleanStructure 排除前移、并行释放、`FileNode` 紧凑布局。结果：Rust 扫描 160ms → 约 107–125ms（视负载），应用内 `refresh` 约 290–330ms。
- **刷新（C++ 集成）**：`ModInfoRegular::preReadMeta` 后台线程并行预读（meta.ini、时间、BSA 列表），主线程只做快照应用；`meta.ini` 原始字节缓存 `mod_meta_cache.dat`；`cleanStructure` 语义前移；Rust 建树后使用 `finishRustTree` 批量重建 origins/文件列表。
- **VFS（USVFS）**：目录树构建改为批量枚举 + 按请求顺序插入（保持覆盖语义）；节点数据移动构造、节点名只存一份、相对句柄枚举；128-bit 内容签名（只哈希请求根 + 条目名/父槽/标志，校验与构建签名一致）；仅哈希枚举校验路径（栈缓冲 UTF-16→UTF-8，不分配字符串）；树修改代次递增（任何增删/扩容都会使缓存失效）。空闲时在后台预建映射，Launch 时 57–59ms 校验复用，内容变化则完整重建。
- **启动/插件**：`splash.png` 在 `QApplication` 构造前由 worker 通过纯 COM/WIC 提前解码（不碰 Qt API，避免 Qt 初始化竞态），`setup()` 立即显示轻量 QLabel splash；Python 代理预初始化在 settings 读取前于 worker 完成解释器+导入；C# Fomod 插件 CLR 后台预热；PyQt6/Python 插件延迟导入；`MainWindow` 构造到首帧期间主线程临时 `ABOVE_NORMAL`；`QPluginLoader` 静态插件的 NXM handler 注册延后；WebEngine/诊断/版本检查延后或按需创建。
- **首帧体验**：列宽冻结为占位宽度，首帧绘制后计算精确列宽；`directoryStructureReady` 立即在后台预热 778 个 mod 的冲突标志（列宽校准 74ms → 10–11ms）；字体/MIME/meta 缓存后台预热；减少 `show()` 内布局/尺寸计算。

## 已知限制与未验证项

- **游戏内实机启动/运行未自动化验证**：已验证 CLI VFS 重定向（`OPEN_OK`）、GUI 启动/插件加载/VFS 预建与校验复用、内容变化触发重建；未做真实 SkyrimSE 游戏内长时运行验证。
- **C# Fomod 安装流程未实机测试**：仅验证 CLR 预热后插件正常加载与 `CSharp::init`（WinForms 默认值）正常；实际脚本安装建议在真实 Fomod 包上回归一次。
- **BSA/BA2 解析仍在 C++ bsatk**：解析+插入约 60–70ms（239 个归档），已测量解析仅占 CPU 约 1/3，迁移 Rust 风险/收益不划算（见 REBUILD-REPORT 更新 52）。
- **VFS 预建约 530–580ms 是单线程共享内存树插入限制**：并行插入（共享内存分配器竞争）与提前到刷新前均经实验否定（更新 54）。
- 性能数字来自开发机（12 逻辑核 Windows 10、Defender 实时扫描开启），会随机器/负载波动，尤其是新编译 exe 的首次启动（Defender 冷扫描可额外增加数秒）。
- 脚本默认配置面向原始开发布局（VS 18 2026 生成器与工具集 v145、Qt 6.7.1 等），换机器需按 `scripts/README.md` 设置环境变量或调整参数。

## 许可与致谢

本项目基于 **Mod Organizer 2**（GPLv3）及其生态组件修改，按 **GNU GPL v3** 分发（见 [LICENSE](LICENSE)）。各组件的上游项目与作者版权归其各自所有者：

- [ModOrganizer2/modorganizer](https://github.com/ModOrganizer2/modorganizer)（MO2 2.5.2 organizer、uibase、game plugins 等）
- [ModOrganizer2/usvfs](https://github.com/ModOrganizer2/usvfs)（虚拟文件系统；含 asmjit/spdlog/udis86 子模块，其许可证见 `components/usvfs/` 下对应目录）
- [ModOrganizer2/modorganizer-plugin_python](https://github.com/ModOrganizer2/modorganizer-plugin_python)、[modorganizer-installer_fomod_csharp](https://github.com/ModOrganizer2/modorganizer-installer_fomod_csharp)、[modorganizer-preview_dds](https://github.com/ModOrganizer2/modorganizer-preview_dds)、[modorganizer-installer_wizard](https://github.com/ModOrganizer2/modorganizer-installer_wizard)
- PyQt6 / Qt 6.7.1（GPLv3 版）、CPython 3.12.3、Boost、spdlog、OpenSSL 等第三方依赖

开发规范、风险分级与可提交证明见 [AGENTS.md](AGENTS.md)；模块台账见 [docs/RUST-MIGRATION.md](docs/RUST-MIGRATION.md)；构建与修改历史见 [REBUILD-REPORT.md](REBUILD-REPORT.md)。
