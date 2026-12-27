# scripts/ 说明

本目录包含项目开发期使用的构建、打包与测试探针脚本。所有脚本都**不再写死本机路径**，而是通过参数或环境变量定位构建根与工具；脚本可直接从仓库内运行，不需要再复制到构建根。

## 环境变量

| 变量 | 用途 | 示例 / 默认 |
|---|---|---|
| `MO2_BUILD_ROOT` | 构建根目录（`mo2\build`、`mo2\install`、`dist` 所在处），**多数脚本必需** | `E:\Modding\projects\mo2-rust-rebuild` |
| `MO2_QT_ROOT` | Qt 6.7.1 MSVC 2019 64 位安装目录，`dep_build.ps1` 必需 | `<deps>\qt-6.7.1\6.7.1\msvc2019_64` |
| `MO2_CMAKE_GENERATOR` | CMake 生成器，默认 `Visual Studio 18 2026` | `Visual Studio 17 2022`（配 VS 2022 时） |
| `MO2_VCVARS64` | `.bat` 使用的 `vcvars64.bat` 路径 | 默认 VS 18 Insiders 安装路径 |
| `MO2_PLATFORM_TOOLSET` | `build_usvfs2.bat` 的 msbuild 平台工具集，默认 `v145` | `v143`（VS 2022） |
| `MO2_PORTABLE_ZIP` | 便携 zip 输出路径（可选，`pack_portable.ps1`） | 默认 `<BuildRoot>\dist\MO2-2.5.2-Rust-Portable.zip` |
| `MO2_7ZIP` | 7-Zip 可执行文件路径 | 默认 `C:\Program Files\7-Zip\7z.exe` |
| `MO2_VFSTEST_SOURCE_FILE` | `run_vfstest.ps1` 用来对照字节的 mod 源文件（可选） | 任意解压后应由 VFS 命中的文件 |
| `MO2_VFSTEST_SRC` | `build_vfstest.bat` 的 vfstest 源码路径（可选） | 默认 `<BuildRoot>\qtprobe\vfstest.cpp` |

PowerShell 示例（当前会话生效）：

```powershell
$env:MO2_BUILD_ROOT = 'E:\Modding\projects\mo2-rust-rebuild'
$env:MO2_QT_ROOT    = 'E:\Modding\_deps\qt-6.7.1\6.7.1\msvc2019_64'
```

所有 `.ps1` 也支持同名参数（`-BuildRoot`、`-QtRoot` 等），未设置必需变量时脚本会打印明确错误并以退出码 2 结束。

## 目录与脚本

### build/
- `dep_build.ps1 -Dep <name>`：CMake 配置 + `RelWithDebInfo --target INSTALL` 构建安装 `<BuildRoot>\mo2\build\modorganizer_super\<name>`（如 `modorganizer`、`plugin_python`、`installer_fomod_csharp`、`preview_dds`、`installer_wizard`）。可选 `-Generator`、`-Jobs`（默认 8）。
- `build_usvfs2.bat`：用 msbuild 构建 `<BuildRoot>\mo2\build\usvfs\vsbuild\usvfs.sln` 的 `usvfs_dll`（Release|x64）。
- `build_vfstest.bat`：用 `cl` 把本地探针源码（默认 `<BuildRoot>\qtprobe\vfstest.cpp`，可用 `MO2_VFSTEST_SRC` 指定）编译为 `<BuildRoot>\vfstest.exe`。探针源码不随仓库分发。

### package/
- `make_portable3.ps1`：从 `mo2\install\bin` 生成便携 staging 目录 `dist\MO2-Rust-Portable`；模板文件取自 `scripts\assets\portable`。可选 `-GamePath`（写入初始 `ModOrganizer.ini`，默认 `E:\SteamLibrary\steamapps\common\Skyrim Special Edition`，与 `assets/portable/README.txt` 一致；仅初始值，可在 MO2 中更改）。
- `pack_portable.ps1`：用 7-Zip 把 staging 打成便携 zip（旧 zip 改名归档为 `dist\old_MO2-*.zip`）。
- `rebuild_zip3.ps1`：串联上面两步（旧 staging 改名为 `dist\_old_staging_v6_*`）。

### test/
- `probe_startup.ps1` / `probe_startup_cpp.ps1`：启动测试实例（`install\bin\ModOrganizer.exe`）9 秒后终止，从 `logs\mo_interface.log` 提取启动/刷新阶段耗时（Rust / 原 C++ 刷新路径）。
- `measure_startup.ps1` / `measure_mem.ps1`：Rust 与 C++ 刷新路径的启动/内存对照（各 2 轮）。
- `run_vfstest.ps1`：通过 `-p <Profile> run <vfstest.exe>` 验证 VFS 重定向结果（默认 profile `V3test`；可选 `-SourceFile` 对照源文件字节）。
- `run_dirprobe.ps1`：跨进程目录枚举探针（期望 `FIND_FIRST_OK` / `NTQUERY_OK` / `DIRPROBE_DONE` / `DIRPROBE_PASS`），用于验证 USVFS 共享内存布局安全。
- `run_shot.ps1`：启动 4 秒后截屏到 `<BuildRoot>\qtprobe\shot.png` 并输出关键启动日志。
- `diff_harness.py` / `run_diff.ps1`：差分对拍框架与一键入口。从 V3test 生成 518-origin manifest，导出 `mo2core` 文本/二进制快照，与 `docs/diff-baselines/` 黄金基线逐字节比对；另提供通用 `snapshot --kind tree` 与 `compare`（文本逐行 / 二进制逐字节）。仅在语义确认变更后使用 `-UpdateBaseline`。
- `run_meta_diff.ps1`：M-01 `meta.ini` C++/Rust 双跑对拍（`MO2_META_RUST=compare`，期望 `compare mismatches=0` / `META_DIFF_PASS`）。
- `run_env_diff.ps1`：M-08a 命令行拆分 C++/Rust 双跑对拍 + 7 样本自检（`MO2_ENV_RUST=compare`，期望 `ENV_DIFF_PASS`）。
- `commit_proof.py`：可提交证明校验器（`--proof docs/proofs/<id>.json`，规则见 `AGENTS.md`），缺项即 `PROOF_BLOCKED`（退出码 1）。
- `release_gate.ps1`：发布门禁一键脚本（构建根卫生、cargo test、差分基线、meta/env 双跑、Rust/C++ 启动探针、CLI VFS + dirprobe），输出报告到 `<BuildRoot>\diff\release_gate_*.txt`。
- `run_skse_smoke.ps1`：L4 手工验证辅助（需设 `MO2_LOCAL_ROOT` / `MO2_SKSE_LOADER`；默认连开 5 次 SKSE，监控新崩溃转储并输出 `SKSE_SMOKE_PASS/FAIL` 报告）。不修改任何 mod/ini/存档。

## 注意

- 测试脚本会启动/结束 `ModOrganizer.exe`（`run_shot.ps1` 会结束所有同名进程），并移动 `logs\mo_interface.log` 为 `prev_*.log` 归档；请勿在有未保存会话时运行。
- `run_vfstest.ps1` 依赖本地 `vfstest.exe`（它会把查询结果写入 `<BuildRoot>\vfs_lookup_result.txt`，该路径为本地探针约定）。
- 更完整的构建说明见 [docs/BUILD.md](../docs/BUILD.md)。
