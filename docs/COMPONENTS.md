# 组件来源与改动（COMPONENTS）

本仓库是单仓库形式的“Mod Organizer 2 2.5.2 + Rust 热路径 + USVFS/插件优化”。各组件在 `components/`、`rust/`、`overrides/` 下保存的是**完整可构建源码（含本项目修改）**；本文件记录它们各自的上游来源、基线提交与改动摘要。

## 1. 组件一览

| 仓库路径 | 上游仓库 | 上游基线 | 本项目本地状态 |
|---|---|---|---|
| `components/organizer/` | https://github.com/ModOrganizer2/modorganizer （v2.5.2） | MO2 2.5.2 源码快照 + 本项目改动 | 集成 Rust 刷新、启动/UI 优化、VFS 连接器 |
| `rust/mo2core/` | 本项目原创 crate | 无上游 | `mo2core.dll` + CLI + 合成测试 |
| `components/usvfs/` | https://github.com/ModOrganizer2/usvfs | 上游 `9f7fd96`（含 asmjit/spdlog/udis86 源码） | 批量建树 / 签名校验 / 树代次 |
| `components/plugins/plugin_python/` | https://github.com/ModOrganizer2/modorganizer-plugin_python | 上游 `e11d5ec` | `mo2PythonPreinitStart` 提前初始化 |
| `components/plugins/installer_fomod_csharp/` | https://github.com/ModOrganizer2/modorganizer-installer_fomod_csharp | 上游 `4928105` | `mo2WarmClr` CLR 预热导出 |
| `components/plugins/preview_dds/` | https://github.com/ModOrganizer2/modorganizer-preview_dds | 上游 `028af7e` | 轻量壳 `DDSPreview.py` + 延迟实现 `data/DDSPreviewImpl.py` |
| `components/plugins/installer_wizard/` | https://github.com/ModOrganizer2/modorganizer-installer_wizard | 上游 `e510e1c` | `src/installer.py` 重导入延迟 |
| `overrides/PyQt6/__init__.py` | PyQt6 6.7.1（随自编译 Python 3.12.3 安装） | PyQt6 6.7.1 | 移除 `pkgutil.extend_path` 导入链 |

> 说明：`components/` 中各目录是从对应源码树复制进来的快照（自带的上游 `.gitignore`、`vsbuild/*.vcxproj` 等一并保留以支持构建）；完整文件历史在本仓库 Git 历史中。`components/usvfs/` 包含 `asmjit`、`spdlog`、`udis86` 子模块源码，其许可证见各自目录。

## 2. 与构建根的路径映射

构建根（`MO2_BUILD_ROOT`，参考 `E:\Modding\projects\mo2-rust-rebuild`）保存第三方依赖（Qt、Boost、Python、OpenSSL 等，不随仓库分发）与构建中间产物。同步源码时的对应关系：

| 本仓库 | 构建根位置 / 用途 |
|---|---|
| `components/organizer/` | `mo2\build\modorganizer_super\modorganizer\`（由 `scripts\build\dep_build.ps1 -Dep modorganizer` 构建） |
| `rust/mo2core/` | 在仓库内 `cargo build --release`，把 `target\release\mo2core.dll` 复制到 `mo2\install\bin\mo2core.dll` |
| `components/usvfs/` | `mo2\build\usvfs\`（由 `scripts\build\build_usvfs2.bat` 构建） |
| `components/plugins/plugin_python/` | `mo2\build\modorganizer_super\plugin_python\` |
| `components/plugins/installer_fomod_csharp/` | `mo2\build\modorganizer_super\installer_fomod_csharp\` |
| `components/plugins/preview_dds/` | `mo2\build\modorganizer_super\preview_dds\`（并安装 `src\DDSPreview.py` → `plugins\DDSPreview.py`、`src\data\DDSPreviewImpl.py` → `plugins\data\DDSPreviewImpl.py`） |
| `components/plugins/installer_wizard/` | `mo2\build\modorganizer_super\installer_wizard\`（安装 `src\installer.py` → `plugins\installer_wizard\installer.py`） |
| `overrides/PyQt6/__init__.py` | 覆盖 `python-3.12.3\Lib\site-packages\PyQt6\__init__.py` 与 `mo2\install\bin\plugins\plugin_python\libs\PyQt6\__init__.py` |
| `scripts/` | 直接在本仓库内运行；通过 `MO2_BUILD_ROOT` / `MO2_QT_ROOT` 等定位构建根（见 `scripts/README.md`） |

## 3. 各组件改动摘要

### 3.1 `components/organizer/`（MO2 2.5.2 C++/Qt）
- 刷新热路径集成 `mo2core.dll`：`src/directoryrefresher.cpp`、`src/shared/directoryentry.*`、`fileentry.*`、`fileregister.*`、`filesorigin.*`（Rust 二进制树解析、分片并行建树、`finishRustTree`）。
- `ModInfo` 元数据并行预读与缓存：`src/modinfo.cpp`、`modinforegular.cpp/.h`（`ModInfoPreRead`、`mod_meta_cache.dat`）。
- 启动/UI：`src/main.cpp`、`src/moapplication.cpp/.h`（WIC 提前解码 splash、Python 预初始化与 CLR 预热调度）、`src/mainwindow.cpp/.h`（首帧线程提权、延迟列宽、冲突预热、VFS 预建 0ms 触发）、`src/plugincontainer.cpp`。
- VFS 衔接：`src/usvfsconnector.cpp/.h`、`src/organizercore.cpp`（批量映射、预建、签名校验复用）。
- 详见 [docs/ARCHITECTURE.md](ARCHITECTURE.md) 与 [REBUILD-REPORT.md](../REBUILD-REPORT.md)。

### 3.2 `rust/mo2core/`（Rust cdylib）
- NT 原生并行遍历、分片并行 merge（内联短文件名、分片字节 arena、FxHash）、并行二进制序列化、cleanStructure 前移；C ABI：`mo2core_scan_manifest_binary`、`mo2core_free_buffer`、`mo2core_set_worker_priority`、`mo2core_version`。
- 主要文件：`src/scan.rs`、`src/abi.rs`、`src/manifest.rs`、`src/main.rs`、`tests/synthetic.rs`。

### 3.3 `components/usvfs/`
- `src/usvfs_dll/usvfs.cpp`：`usvfsVirtualLinkDirectoriesStaticBatch`（并行枚举 + 串行插入）、`usvfsVirtualLinkDirectoriesStaticBatchSignature`（仅哈希校验）、`usvfsGetLastBatchSignature`、`usvfsMappingGeneration`。
- `src/shared/tree_container.h`、`directory_tree.h`、`winapi.*`、`redirectiontree.h`、`maptracker.h`、`hookcontext.cpp`、`include/usvfs.h`：节点移动构造、单份名字、相对句柄枚举、树代次递增、栈缓冲哈希枚举。

### 3.4 插件
- `plugin_python/src/runner/pythonrunner.cpp`：`mo2PythonPreinitStart()` + 后台线程完成 CPython 初始化/导入/流配置；`PythonRunner::initialize()` 仅 join。
- `installer_fomod_csharp/src/csharp_interface.cpp`：导出 `mo2WarmClr()` 预热 CLR。
- `preview_dds/src/DDSPreview.py` + `src/data/DDSPreviewImpl.py`：延迟导入。
- `installer_wizard/src/installer.py`：Qt/ANTLR 等重导入延迟到 `install()`。

### 3.5 `overrides/PyQt6/__init__.py`
- 仅移除 `pkgutil.extend_path(...)` 调用链，保留 `find_qt()` 等原有逻辑。

## 4. 获取/更新上游快照

若需对照或更新上游代码，可直接克隆上游仓库并检出基线提交：

```powershell
git clone https://github.com/ModOrganizer2/usvfs.git
git -C usvfs checkout <upstream-commit>
# organizer / plugins 同理；注意 organizer 与各插件需与 MO2 2.5.2 兼容的提交
```

当前仓库内各组件已是项目实际构建所用版本（包含全部改动），通常无需重新拉取上游。
