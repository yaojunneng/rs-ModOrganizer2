MO2 2.5.2 + Rust 刷新后端 便携版（解压即用）
================================================

【启动】双击 ModOrganizer.exe。
本包是便携（portable）实例：配置、日志、mods、profiles、overwrite 都在本目录内，不写注册表，不依赖构建目录 E:\Modding\projects\mo2-rust-rebuild。
已附带 Rust 后端 mo2core.dll（默认启用，刷新走 Rust 路径）。

【与 C++ 原版对比】
在同一 exe 上关闭 Rust 后端即可走原版 C++ 刷新：在命令行执行
  cmd /c "set MO2_RUST_REFRESHER=0 && ModOrganizer.exe"
（或在系统环境变量里设置 MO2_RUST_REFRESHER=0）。

【首次启动】
- 默认 gamePath 写的是本机的 Skyrim Special Edition：E:\SteamLibrary\steamapps\common\Skyrim Special Edition。
  如果游戏不在这个位置，MO2 启动时会提示重新选择游戏目录（也可在 Settings 里改）。
- 默认 profile 是 Default（空 mod 列表）；要加载自己的整合包，把 mods/profiles 放进本目录并在 MO2 的 profile 里选择即可。

【可选：试玩本机 V3 数据（只读）】
双击 Run_V3_Dataset.cmd：它会把 E:\Maiden Journey V3\mods 下的 mod 目录做成只读 junction 放进本目录的 mods\，复制 V3 的 modlist/loadorder/plugins/archives 到 profiles\V3test，并把默认 profile 切到 V3test 后启动 MO2。不会修改 V3 实例。
想用原版 C++ 路径加载同一套 V3 数据：Run_V3_Dataset.cmd cpp

【说明】
- 本包只包含程序运行时（ModOrganizer.exe、uibase/helper/nxmhandler、USVFS、Qt6、Python 插件、Skyrim SE 游戏插件、Rust mo2core.dll 等），不包含任何 mod 数据。
- 本轮实测：空闲态刷新 Rust 中位 312 ms vs 原版 C++ 346 ms；首轮刷新 Rust 中位 348.5 ms vs C++ 630 ms。
