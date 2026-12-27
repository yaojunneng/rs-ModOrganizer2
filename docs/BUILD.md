# 构建指南（BUILD）

本文记录如何从本仓库源码重建整套 MO2 2.5.2 Rust 加速版。项目最初在 Windows 10 x64 上开发，使用固定的第三方依赖目录与 `E:\Modding\projects\mo2-rust-rebuild` 作为构建根；仓库内的 `tools\*.ps1` / `*.bat` 按该参考布局写死了路径，**换机器时请先把脚本里的构建根/依赖路径改成你的路径**。

> 第三方预编译依赖（Qt 6.7.1、Boost 1.85、Python 3.12.3、PyQt6 6.7.1、OpenSSL 3.3、7-Zip、libloot、libbsarch、spdlog、DirectXTex、googletest、tomlplusplus 等，合计数十 GB）**不随本仓库分发**；仓库也不含便携 zip 与构建产物。

## 1. 环境要求

- Windows 10/11 x64
- Visual Studio（原始构建使用 **VS 18 2026 Insiders**，平台工具集 v145；VS 2022 v143 通常也可，但需同步调整 `dep_build.ps1` 里的 `-G` 生成器与工具链）
  - 需要 “使用 C++ 的桌面开发” 工作负载；
  - `plugins/installer_fomod_csharp` 是 **C++/CLI（混合模式）** 工程，需要 .NET Framework 4.x 目标包 / C++/CLI 支持。
- CMake ≥ 4.5（或匹配 VS 版本的 CMake）、Git、7-Zip
- Rust 工具链（测试版本 `rustc 1.99.1`；crate 无第三方 crates.io 依赖，可直接离线构建）
- 自编译的 **CPython 3.12.3** 源码树（`PCBuild/amd64/python.exe`、`Include`、`PCBuild/amd64/python312.lib` 等），并在其 `Lib/site-packages` 安装 **PyQt6 6.7.1** 与 **sip 6.8.6**
- Qt 6.7.1 MSVC 2019 64 位（含 WebEngine / WebEngineWidgets / WebChannel / WebSockets / Positioning / SerialPort / ImageFormats 等，原始路径 `E:\Modding\_deps\qt-6.7.1\6.7.1\msvc2019_64`）

## 2. 参考构建根布局

```text
<BuildRoot>  (参考: E:\Modding\projects\mo2-rust-rebuild)
├─ dep_build.ps1 / make_portable3.ps1 / pack_portable.ps1 / probe_startup.ps1 ...   # 本仓库 tools/ 的对应文件
├─ deps\tomlplusplus
├─ dl\                                   # 下载的依赖源码压缩包
└─ mo2\
   ├─ build\
   │  ├─ boost_1_85_0\
   │  ├─ python-3.12.3\                  # 自编译 Python 源码树
   │  ├─ PyQt6-6.7.1 / sip-6.8.6\
   │  ├─ openssl-3.3.0 / libloot-0.23.0-win64 / lz4-v1.9.4 / zlib-v1.3.1
   │  ├─ libbsarch-0.0.12-release-x64 / 7zip-24.05 / spdlog-v1.14.1 / DirectXTex
   │  ├─ googletest / di / explorer++ / pybind11
   │  ├─ modorganizer_super\              # 33 个上游组件源码仓库（见第 3 节对应关系）
   │  └─ usvfs\                           # USVFS 源码（本仓库 usvfs/ 对应）
   ├─ install\
   │  ├─ bin\                             # 最终便携目录内容（ModOrganizer.exe、mo2core.dll、dlls\、plugins\ ...）
   │  ├─ libs\ / pdb\
   └─ install\bin\logs\                   # 运行日志
```

### 仓库目录 ↔ 构建根对应关系

| 本仓库 | 构建根 / 安装目标 |
|---|---|
| `mo2-mod/` | `mo2\build\modorganizer_super\modorganizer\`（organizer 源码） |
| `rust-mo2/` | `cargo build --release` → `target\release\mo2core.dll` → `mo2\install\bin\mo2core.dll` |
| `usvfs/`（含 asmjit/spdlog/udis86） | `mo2\build\usvfs\` |
| `plugins\plugin_python\` | `mo2\build\modorganizer_super\plugin_python\` |
| `plugins\installer_fomod_csharp\` | `mo2\build\modorganizer_super\installer_fomod_csharp\` |
| `plugins\preview_dds\` | `mo2\build\modorganizer_super\preview_dds\`（并需把 `src\DDSPreview.py` 装到 `plugins\DDSPreview.py`、`src\data\DDSPreviewImpl.py` 装到 `plugins\data\DDSPreviewImpl.py`） |
| `plugins\installer_wizard\` | `mo2\build\modorganizer_super\installer_wizard\`（`src\installer.py` 会安装为 `plugins\installer_wizard\installer.py`） |
| `patches\python\PyQt6\__init__.py` | 替换 `python-3.12.3\Lib\site-packages\PyQt6\__init__.py` 与 `install\bin\plugins\plugin_python\libs\PyQt6\__init__.py` |
| `tools\*.ps1 / *.bat` | 复制到 `<BuildRoot>\`（如 `dep_build.ps1`、`build_usvfs2.bat`、`probe_startup.ps1`...） |
| `scripts\` | 早期阶段脚本/便携资源（参考） |

构建根中的其余上游组件（`uibase`、`bsatk`、`esptk`、`archive`、`game_gamebryo`、`game_skyrimse`、`installer_bain/bundle/fomod/manual/quick`、`preview_base/bsa`、`bsa_extractor/packer`、`check_fnis`、`diagnose_basic`、`nxmhandler`、`helper`、`lootcli`、`cmake_common`、`githubpp`、`tool_inibakery/inieditor` 等）取自上游 ModOrganizer2 组织，MO2 2.5.2 兼容性建议使用 **2024-08-05 之前** 的提交（`scripts\clone_plugins*.ps1` 记录了拉取方式；`tools\dep_build.ps1 -Dep <name>` 可按名构建并安装）。

## 3. 构建步骤

### 3.1 Rust 内核 `mo2core`

```powershell
cd rust-mo2
cargo test --release          # 4 个合成测试
cargo build --release         # 生成 target\release\mo2core.dll 与 mo2core_cli.exe
Copy-Item .\target\release\mo2core.dll <BuildRoot>\mo2\install\bin\mo2core.dll -Force
```

无需 CMake；`mo2core.dll` 放在 `ModOrganizer.exe` 同目录即会被 `directoryrefresher.cpp` 自动加载（失败/缺失自动回退原 C++ 实现）。

### 3.2 Organizer（`mo2-mod`）

先将 `mo2-mod\` 同步到 `<BuildRoot>\mo2\build\modorganizer_super\modorganizer\`（保留构建根已有依赖/构建目录），再运行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File <BuildRoot>\dep_build.ps1 -Dep modorganizer
```

`dep_build.ps1` 里的 `$proj`、`$install`、Boost/Qt/Python/OpenSSL 等路径为参考布局；按本机修改。脚本执行 `cmake -S <src> -B <src>\vsbuild ...` + `cmake --build ... --config RelWithDebInfo --target INSTALL -j 8`，产物安装到 `mo2\install\bin\ModOrganizer.exe` 等。

### 3.3 USVFS

```bat
rem 将仓库 usvfs\ 同步到 <BuildRoot>\mo2\build\usvfs\（含 asmjit/spdlog/udis86 子模块源码）
call <BuildRoot>\build_usvfs2.bat
```

脚本用 CMake 构建 `usvfs_x64.dll`、`usvfs_x86.dll`、`usvfs_proxy_x64/x86.exe` 到 `mo2\install\bin\`。若 VS/STL 版本不同，可能需要在 `usvfs\src\shared\formatters.h` 中处理 MSVC 14.52 STL 对 `char*/wchar_t*` formatter 的冲突（旧环境补丁曾涉及）。

### 3.4 Python 代理与 C# Fomod 插件

```powershell
powershell -File <BuildRoot>\dep_build.ps1 -Dep plugin_python
powershell -File <BuildRoot>\dep_build.ps1 -Dep installer_fomod_csharp
```

- `plugin_python` 产物：`install\bin\plugins\plugin_python.dll`、`plugins\plugin_python\dlls\runner.dll`、`libs\mobase.cp312-win_amd64.pyd`、`libs\PyQt6\` 等。确认 `runner.dll` 导出 `mo2PythonPreinitStart`（`dumpbin /exports`）。
- `installer_fomod_csharp` 产物：`install\bin\plugins\installer_fomod_csharp.dll`，确认导出 `mo2WarmClr`。

### 3.5 DDS Preview / BAIN Wizard 补丁文件

- `plugins\preview_dds\src\DDSPreview.py`（轻量壳）→ 安装为 `install\bin\plugins\DDSPreview.py`；
- `plugins\preview_dds\src\data\DDSPreviewImpl.py` → 安装为 `install\bin\plugins\data\DDSPreviewImpl.py`（与上游 `src\DDS\` 一起复制到 `plugins\data\`）；
- `plugins\installer_wizard\src\installer.py` → 安装为 `install\bin\plugins\installer_wizard\installer.py`。

若通过 `dep_build.ps1 -Dep preview_dds` / `-Dep installer_wizard` 重编，请确认安装后的这三处文件为补丁版本（Python 文件不编译，直接覆盖即可）。

### 3.6 PyQt6 补丁

将 `patches\python\PyQt6\__init__.py` 覆盖到：

1. `python-3.12.3\Lib\site-packages\PyQt6\__init__.py`（否则重编 `plugin_python` 时会把旧版重新安装回来）；
2. `mo2\install\bin\plugins\plugin_python\libs\PyQt6\__init__.py`。

改动的只是移除 `pkgutil.extend_path(...)` 导入链，保留原有 `find_qt()`。

### 3.7 打包便携 zip

```powershell
powershell -File <BuildRoot>\rebuild_zip3.ps1
```

流程：`dist\MO2-Rust-Portable` 旧 staging 改名归档 → `make_portable3.ps1` 从 `install\bin` 生成干净便携目录（含 `README.txt` 等）→ `pack_portable.ps1` 用 7-Zip 打成 `MO2-2.5.2-Rust-Portable.zip`（默认输出到工作区/桌面路径，见脚本内变量）。注意打包前把 `install\bin\mod_meta_cache*.dat` 移出，不要打进包。

## 4. 验证与测试

```powershell
# 1) Rust 单元测试（不需要 Windows 布局）
cd rust-mo2; cargo test --release

# 2) GUI 启动探针（V3test 测试实例；会复制 splash.png、等待 9s、读日志并汇总分段耗时）
powershell -File <BuildRoot>\probe_startup.ps1
# 关注日志: "timing: MOApplication::doOneRun() settings/plugins/OrganizerCore setup/MainWindow setup"
#          "rust refresher: 185408 files ... 0 bad lines"
#          "deferred column widths computed in ... ms"
#          "VFS mappings updated (prebuild)"

# 3) CLI 虚拟文件系统验证（需自备 vfstest.exe 与 V3test profile；期望输出）
powershell -File <BuildRoot>\run_vfstest.ps1
#   MO2_EXIT=0
#   OPEN_OK n=16 bytes=FA57C0DE03020001000000006A3F7F31
#   VFS mappings updated, linked 518 dirs and 5 files in ~540-580ms

# 4) VFS 预建 + 校验复用路径
$env:MO2_VFS_PREBUILD_TEST_MS='1200'; powershell -File <BuildRoot>\run_vfstest.ps1
# 日志应出现 VFS mappings updated (prebuild) 与 VFS mapping reused, validated ... in 57-59ms
```

环境变量开关（`MO2_RUST_REFRESHER`、`MO2_NO_PYPREINIT`、`MO2_NO_CLRWARM`、`MO2_NO_FONTWARM`、`MO2_NO_MIMEWARM`、`MO2_NO_SPLASH_WARM`、`MO2_EVENTPROF`、`MO2_VFS_PREBUILD_TEST_MS`、`MO2_REFRESH_TEST_MS`、`MO2CORE_TRACE*`）含义见根目录 README。

## 5. 构建注意事项/踩坑

- 依赖仓库要钉在 **2024-08-05 之前** 的 master 提交，避免 2026 年上游 cmake 体系与 MO2 2.5.2 不兼容。
- 原始环境使用 **VS 18 Insiders + CMake 4.5**，生成的工程为 `.slnx`；`mob` 工具硬编码找 `.sln`，因此构建统一走 `dep_build.ps1`（`cmake --build --target INSTALL`）而不是 `mob`。
- zlib 若需 nmake，设置 `CL=/wd4865` 抑制警告。
- `plugin_python` 的 `runner.dll` 编译输出放在 `plugins\plugin_python\dlls`，`mobase` 在 `plugins\plugin_python\libs`；改动 `pythonrunner.cpp` 后如果增量构建没重编，touch 一下源文件时间。
- `installer_fomod_csharp` 的 CLR 预热导出位于 `src/csharp_interface.cpp`；只触碰托管类型，绝不能在 worker 线程创建插件 QObject（Qt 线程亲和）。
- 再次强调：**不要在 `QApplication` 构造前于 worker 线程调用任何 QtGui API**（即便 QImage 解码）；提前解码 splash 使用纯 COM/WIC（见 `mo2-mod/src/moapplication.cpp` 的 `startEarlySplashDecode`）。
