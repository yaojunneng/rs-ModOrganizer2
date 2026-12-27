# 构建指南（BUILD）

本文说明如何从本仓库源码重建整套 MO2 2.5.2 Rust 加速版。项目在 Windows 10 x64 上开发，使用一个独立的**构建根目录**（`MO2_BUILD_ROOT`，原始环境为 `E:\Modding\projects\mo2-rust-rebuild`）放置第三方依赖与构建产物。

仓库内的脚本已参数化，不再写死本机路径：在仓库内直接运行即可，通过环境变量（或同名参数）提供构建根与工具路径，详见 [scripts/README.md](../scripts/README.md)。

> 第三方预编译依赖（Qt 6.7.1、Boost 1.85、Python 3.12.3、PyQt6 6.7.1、OpenSSL 3.3、7-Zip、libloot、libbsarch、spdlog、DirectXTex、googletest、tomlplusplus 等，合计数十 GB）**不随本仓库分发**；仓库也不含便携 zip 与构建产物。

## 1. 环境要求

- Windows 10/11 x64
- Visual Studio（原始构建使用 **VS 18 2026 Insiders**，平台工具集 v145；VS 2022 v143 通常也可，需设置 `MO2_CMAKE_GENERATOR` / `MO2_PLATFORM_TOOLSET` / `MO2_VCVARS64`）
  - 需要 “使用 C++ 的桌面开发” 工作负载；
  - `components/plugins/installer_fomod_csharp` 是 **C++/CLI（混合模式）** 工程，需要 .NET Framework 4.x 目标包 / C++/CLI 支持。
- CMake ≥ 4.5（或匹配 VS 版本的 CMake）、Git、7-Zip
- Rust 工具链（测试版本 `rustc 1.99.1`；crate 无第三方 crates.io 依赖，可直接离线构建）
- 自编译的 **CPython 3.12.3** 源码树（`PCBuild/amd64/python.exe`、`Include`、`PCBuild/amd64/python312.lib` 等），并在其 `Lib/site-packages` 安装 **PyQt6 6.7.1** 与 **sip 6.8.6**
- Qt 6.7.1 MSVC 2019 64 位（含 WebEngine / WebEngineWidgets / WebChannel / WebSockets / Positioning / SerialPort / ImageFormats 等；设置 `MO2_QT_ROOT`）

## 2. 参考构建根布局

```text
<BuildRoot>  (参考: E:\Modding\projects\mo2-rust-rebuild; 由环境变量 MO2_BUILD_ROOT 指定)
├─ deps\tomlplusplus
├─ dl\                                   # 下载的依赖源码压缩包
├─ qtprobe\                              # 本地开发探针源（含 vfstest.cpp）与探针产物
├─ dist\                                 # 便携打包 staging 与 zip 输出
└─ mo2\
   ├─ build\
   │  ├─ boost_1_85_0\
   │  ├─ python-3.12.3\                  # 自编译 Python 源码树
   │  ├─ PyQt6-6.7.1 / sip-6.8.6\
   │  ├─ openssl-3.3.0 / libloot-0.23.0-win64 / lz4-v1.9.4 / zlib-v1.3.1
   │  ├─ libbsarch-0.0.12-release-x64 / 7zip-24.05 / spdlog-v1.14.1 / DirectXTex
   │  ├─ googletest / di / explorer++ / pybind11
   │  ├─ modorganizer_super\              # 上游组件源码仓库（见下表与 docs/COMPONENTS.md）
   │  └─ usvfs\                           # USVFS 源码（本仓库 components/usvfs 对应）
   ├─ install\
   │  ├─ bin\                             # 最终便携目录内容（ModOrganizer.exe、mo2core.dll、dlls\、plugins\ ...）
   │  ├─ libs\ / pdb\
   └─ install\bin\logs\                   # 运行日志
```

### 仓库目录 ↔ 构建根对应关系

| 本仓库 | 构建根 / 安装目标 |
|---|---|
| `components/organizer/` | `mo2\build\modorganizer_super\modorganizer\`（organizer 源码，由 `dep_build.ps1 -Dep modorganizer` 构建） |
| `rust/mo2core/` | 在仓库内 `cargo build --release` → `target\release\mo2core.dll` → `mo2\install\bin\mo2core.dll` |
| `components/usvfs/`（含 asmjit/spdlog/udis86） | `mo2\build\usvfs\` |
| `components/plugins/plugin_python/` | `mo2\build\modorganizer_super\plugin_python\` |
| `components/plugins/installer_fomod_csharp/` | `mo2\build\modorganizer_super\installer_fomod_csharp\` |
| `components/plugins/preview_dds/` | `mo2\build\modorganizer_super\preview_dds\`（并需把 `src\DDSPreview.py` 装到 `plugins\DDSPreview.py`、`src\data\DDSPreviewImpl.py` 装到 `plugins\data\DDSPreviewImpl.py`） |
| `components/plugins/installer_wizard/` | `mo2\build\modorganizer_super\installer_wizard\`（`src\installer.py` 会安装为 `plugins\installer_wizard\installer.py`） |
| `overrides/PyQt6/__init__.py` | 替换 `python-3.12.3\Lib\site-packages\PyQt6\__init__.py` 与 `install\bin\plugins\plugin_python\libs\PyQt6\__init__.py` |
| `scripts/` | 在仓库内直接运行（`MO2_BUILD_ROOT`、`MO2_QT_ROOT` 等环境变量或参数定位构建根） |

构建根中的其余上游组件（`uibase`、`bsatk`、`esptk`、`archive`、`game_gamebryo`、`game_skyrimse`、`installer_bain/bundle/fomod/manual/quick`、`preview_base/bsa`、`bsa_extractor/packer`、`check_fnis`、`diagnose_basic`、`nxmhandler`、`helper`、`lootcli`、`cmake_common`、`githubpp`、`tool_inibakery/inieditor` 等）取自上游 ModOrganizer2 组织，MO2 2.5.2 兼容性建议使用 **2024-08-05 之前** 的提交；`scripts\build\dep_build.ps1 -Dep <name>` 可按名构建并安装。各组件上游来源见 [COMPONENTS.md](COMPONENTS.md)。

### 脚本环境变量（PowerShell 会话示例）

```powershell
$env:MO2_BUILD_ROOT = 'E:\Modding\projects\mo2-rust-rebuild'
$env:MO2_QT_ROOT    = 'E:\Modding\_deps\qt-6.7.1\6.7.1\msvc2019_64'
# 可选（非默认环境）：
# $env:MO2_CMAKE_GENERATOR = 'Visual Studio 17 2022'
# $env:MO2_VCVARS64 = 'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'
# $env:MO2_PLATFORM_TOOLSET = 'v143'
```

## 3. 构建步骤

### 3.1 Rust 内核 `mo2core`

```powershell
cd rust\mo2core
cargo test --release          # 4 个合成测试
cargo build --release         # 生成 target\release\mo2core.dll 与 mo2core_cli.exe
Copy-Item .\target\release\mo2core.dll <BuildRoot>\mo2\install\bin\mo2core.dll -Force
```

无需 CMake；`mo2core.dll` 放在 `ModOrganizer.exe` 同目录即会被 organizer 的 `directoryrefresher.cpp` 自动加载（失败/缺失自动回退原 C++ 实现）。

### 3.2 Organizer（`components/organizer`）

先将 `components\organizer\` 同步到 `<BuildRoot>\mo2\build\modorganizer_super\modorganizer\`（保留构建根已有依赖/构建目录），再运行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build\dep_build.ps1 -Dep modorganizer
```

`dep_build.ps1` 通过 `MO2_BUILD_ROOT` / `MO2_QT_ROOT` 定位（也可用 `-BuildRoot` / `-QtRoot` 参数）；Boost/Python/OpenSSL 等依赖目录按第 2 节参考布局放在 `<BuildRoot>\mo2\build\` 下，若目录名不同请修改脚本中的 `$defs`。脚本执行 `cmake -S <src> -B <src>\vsbuild ...` + `cmake --build ... --config RelWithDebInfo --target INSTALL -j 8`，产物安装到 `mo2\install\bin\ModOrganizer.exe` 等。

### 3.3 USVFS（`components/usvfs`）

```bat
rem 将仓库 components\usvfs\ 同步到 <BuildRoot>\mo2\build\usvfs\（含 asmjit/spdlog/udis86 子模块源码）
set MO2_BUILD_ROOT=E:\Modding\projects\mo2-rust-rebuild
call scripts\build\build_usvfs2.bat
```

脚本用 msbuild 构建 `usvfs_x64.dll`（Release|x64，默认平台工具集 v145，可用 `MO2_PLATFORM_TOOLSET` 覆盖）到 `mo2\install\bin\`。若 VS/STL 版本不同，可能需要在 `components\usvfs\src\shared\formatters.h` 中处理 MSVC 14.52 STL 对 `char*/wchar_t*` formatter 的冲突（旧环境补丁曾涉及）。

### 3.4 Python 代理与 C# Fomod 插件

```powershell
powershell -File scripts\build\dep_build.ps1 -Dep plugin_python
powershell -File scripts\build\dep_build.ps1 -Dep installer_fomod_csharp
```

- `plugin_python` 产物：`install\bin\plugins\plugin_python.dll`、`plugins\plugin_python\dlls\runner.dll`、`libs\mobase.cp312-win_amd64.pyd`、`libs\PyQt6\` 等。确认 `runner.dll` 导出 `mo2PythonPreinitStart`（`dumpbin /exports`）。
- `installer_fomod_csharp` 产物：`install\bin\plugins\installer_fomod_csharp.dll`，确认导出 `mo2WarmClr`。

### 3.5 DDS Preview / BAIN Wizard 补丁文件

- `components\plugins\preview_dds\src\DDSPreview.py`（轻量壳）→ 安装为 `install\bin\plugins\DDSPreview.py`；
- `components\plugins\preview_dds\src\data\DDSPreviewImpl.py` → 安装为 `install\bin\plugins\data\DDSPreviewImpl.py`（与上游 `src\DDS\` 一起复制到 `plugins\data\`）；
- `components\plugins\installer_wizard\src\installer.py` → 安装为 `install\bin\plugins\installer_wizard\installer.py`。

若通过 `dep_build.ps1 -Dep preview_dds` / `-Dep installer_wizard` 重编，请确认安装后的这三处文件为补丁版本（Python 文件不编译，直接覆盖即可）。

### 3.6 PyQt6 覆盖文件

将 `overrides\PyQt6\__init__.py` 覆盖到：

1. `<BuildRoot>\mo2\build\python-3.12.3\Lib\site-packages\PyQt6\__init__.py`（否则重编 `plugin_python` 时会把旧版重新安装回来）；
2. `mo2\install\bin\plugins\plugin_python\libs\PyQt6\__init__.py`。

改动的只是移除 `pkgutil.extend_path(...)` 导入链，保留原有 `find_qt()`。

### 3.7 打包便携 zip

```powershell
powershell -File scripts\package\rebuild_zip3.ps1
```

流程：`dist\MO2-Rust-Portable` 旧 staging 改名归档 → `scripts\package\make_portable3.ps1` 从 `install\bin` 生成干净便携目录（模板取自 `scripts\assets\portable`，初始 `gamePath` 可用 `-GamePath` 覆盖）→ `scripts\package\pack_portable.ps1` 用 7-Zip 打成便携 zip（默认输出 `<BuildRoot>\dist\MO2-2.5.2-Rust-Portable.zip`，可用 `MO2_PORTABLE_ZIP` / `-ZipPath` 覆盖；7-Zip 路径用 `MO2_7ZIP` / `-SevenZip` 覆盖）。注意打包前把 `install\bin\mod_meta_cache*.dat` 移出，不要打进包。

## 4. 验证与测试

```powershell
# 1) Rust 单元测试（不需要 Windows 布局）
cd rust\mo2core; cargo test --release

# 2) GUI 启动探针（会复制 splash.png、等待 9s、读日志并汇总分段耗时）
powershell -File scripts\test\probe_startup.ps1
# 关注日志: "timing: MOApplication::doOneRun() settings/plugins/OrganizerCore setup/MainWindow setup"
#          "rust refresher: 185408 files ... 0 bad lines"
#          "deferred column widths computed in ... ms"
#          "VFS mappings updated (prebuild)"

# 3) CLI 虚拟文件系统验证（需自备 vfstest.exe 与目标 profile；期望输出）
powershell -File scripts\test\run_vfstest.ps1
#   MO2_EXIT=0
#   OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31
#   VFS mappings updated, linked 518 dirs and 5 files in ~540-580ms

# 4) VFS 预建 + 校验复用路径
$env:MO2_VFS_PREBUILD_TEST_MS='1200'; powershell -File scripts\test\run_vfstest.ps1
# 日志应出现 VFS mappings updated (prebuild) 与 VFS mapping reused, validated ... in 57-59ms
```

环境变量开关（`MO2_RUST_REFRESHER`、`MO2_NO_PYPREINIT`、`MO2_NO_CLRWARM`、`MO2_NO_FONTWARM`、`MO2_NO_MIMEWARM`、`MO2_NO_SPLASH_WARM`、`MO2_EVENTPROF`、`MO2_VFS_PREBUILD_TEST_MS`、`MO2_REFRESH_TEST_MS`、`MO2CORE_TRACE*`）含义见根目录 README；脚本变量见 [scripts/README.md](../scripts/README.md)。

`vfstest.exe` 是本地开发验证程序（源码不随仓库分发；本地源码默认放 `<BuildRoot>\qtprobe\vfstest.cpp`，可用 `MO2_VFSTEST_SRC` 指定，用 `scripts\build\build_vfstest.bat` 编译）。

## 5. 构建注意事项/踩坑

- 依赖仓库要钉在 **2024-08-05 之前** 的 master 提交，避免 2026 年上游 cmake 体系与 MO2 2.5.2 不兼容。
- 原始环境使用 **VS 18 Insiders + CMake 4.5**，生成的工程为 `.slnx`；`mob` 工具硬编码找 `.sln`，因此构建统一走 `dep_build.ps1`（`cmake --build --target INSTALL`）而不是 `mob`。
- zlib 若需 nmake，设置 `CL=/wd4865` 抑制警告。
- `plugin_python` 的 `runner.dll` 编译输出放在 `plugins\plugin_python\dlls`，`mobase` 在 `plugins\plugin_python\libs`；改动 `pythonrunner.cpp` 后如果增量构建没重编，touch 一下源文件时间。
- `installer_fomod_csharp` 的 CLR 预热导出位于 `src/csharp_interface.cpp`；只触碰托管类型，绝不能在 worker 线程创建插件 QObject（Qt 线程亲和）。
- 再次强调：**不要在 `QApplication` 构造前于 worker 线程调用任何 QtGui API**（即便 QImage 解码）；提前解码 splash 使用纯 COM/WIC（见 `components\organizer\src\moapplication.cpp` 的 `startEarlySplashDecode`）。
