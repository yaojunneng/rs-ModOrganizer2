# MO2 目录刷新热点 Rust 移植（实测报告）

> 回答的问题：「用 Rust 重写 MO2 后端、让 MO2 更快/性能翻倍可行吗？」→ 上一轮结论是整包重写不做、局部热点可行。
> 这份工作把**可行的那部分做出来了**：MO2 2.5.2 启动/刷新最重的一块（目录树构建 + 松散文件冲突判定）用 Rust 重写为可加载的 `mo2core.dll`（C ABI）+ CLI，
> 并用**原始 MO2 C++ 源码**编译出的基线在真实 V3 实例数据上逐行对照、计时。

## 结论（TL;DR）

| 项目 | 结果 |
|---|---|
| 数据范围 | V3 profile：517 个启用 mod + **Overwrite 伪 mod**（实例根 `overwrite\`，13,189 文件 / 1.27 GB）+ 游戏 Data |
| 正确性（全量） | **185,405 个唯一文件 / 518 个 origin（517 mods + Overwrite）：F（路径→主源+备选）/M（冲突状态）/S（汇总）逐行一致**，含显示路径大小写；Rust 单线程、8 线程、C ABI DLL 三条路径均 IDENTICAL |
| 正确性（25-mod 冒烟，不含 Overwrite） | 27,550 文件 / 25 mod 全一致 |
| 冲突分布（基线输出） | NONE 428 / OVERWRITE 41 / OVERWRITTEN 35 / MIXED 14（Overwrite 行本身是 OVERWRITE，压过 CRDW AE 等） |
| 单元测试 | `cargo test --release` 4/4 通过（冲突状态、显示大小写、cleanStructure、manifest 解析） |
| 活体交叉验证（运行中的 V3 MO2 2.5.0，只读 `get_mod_conflicts`） | 抽 6 个 mod：4 个 overrides/overridden_by/unique 完全一致；2 个差异 100% 来自 USSEP 的 BSA（磁盘上无散文件，V3 开着 `archive_parsing_experimental=true`）；**不可解释差异 0** |
| 速度（单线程） | C++ 基线 1673 ms → Rust 599 ms = **2.79×** |
| 速度（8 线程） | C++ 基线 459 ms → Rust 190 ms = **2.42×** |
| 速度（10 线程，MO2 默认 `refresh_thread_count`） | C++ 基线 447 ms → Rust 182 ms = **2.46×**（Rust 12 线程 172 ms = 2.60×） |

**「翻倍」只在模块级成立**：没有重编/改动 MO2 本体，因此**没有**「整个 MO2 启动快一倍」的证据。
按 C++ 基线估算，这个松散文件阶段在 MO2 里约 0.45 s/次刷新；换成 Rust 约省 0.26 s/次。端到端提升取决于刷新占 MO2 启动/操作时间的比例（未测）；其余启动开销（Qt 初始化、插件加载、BSA 归档解析、UI）不在这个模块里——而且 V3 开启了 `archive_parsing_experimental=true`，真实 MO2 刷新还要额外解析 BSA 内容（见“已知限制”）。

## 移植范围与保真度

Rust 侧（`rust-mo2/src/scan.rs`）逐条对齐 MO2 2.5.2 的原始语义：

- `DirectoryEntry` 文件树构建：`addFromOrigin`（data 优先、mods 按优先级升序、Overwrite 最高）、遍历器回调（目录先建节点、空目录也定显示大小写）、`insert`（按小写名去重、首建者定文件名大小写）、`getSubDirectory`；
- `FileEntry` 源/备选：`addOrigin` 优先级比较、`FileRegister::sortOrigins`（备选升序、主源为最高优先级）；
- `FilesOrigin` / `OriginConnection` 的优先级/来源语义；
- `DirectoryRefresher::cleanStructure`：只删根级 `meta.ini`、`readme.txt` 与根级 `fomod/`（子目录里的同名文件保留）；
- `ModInfoWithConflictInfo::doConflictCheck` 松散分支：NONE / REDUNDANT / OVERWRITE / OVERWRITTEN / MIXED 与 overwrite/overwritten 集合（“覆盖基础游戏 Data 不算冲突”、`data` 作为最低优先级备选时的边界）。

**origin 清单（与 `Profile::refreshModStatus` / `getActiveMods` 对应）**：

| origin | priority（传给 DirectoryEntry 的值） | 说明 |
|---|---|---|
| `data` | 0（固定） | 游戏 Data 目录（V3 里 37 文件 + 3 目录） |
| 517 个启用 mod | file 顺序反转后 +1（值 1..769，互不相同） | 目录 `<instance>\\mods\\<name>` |
| `Overwrite` | 最高（生成器给 770；MO2 里是 `numMods-1`+1） | `ModInfoOverwrite`：`alwaysEnabled`、`internalName()="Overwrite"`、`absolutePath=<instance>\\overwrite` |

**未移植（不在本次范围）**：

- BSA/BA2 归档解析（`archiveParsing`；V3 开启后会往树里加归档内容，见“活体交叉验证”与“已知限制”）；
- `.mohidden` 隐藏标记 / `FLAG_HIDDEN_FILES`、插件/加载顺序、下载/安装、USVFS、Qt UI、profile 簿记；
- **DLC/CC 未托管 mod（`ModInfoForeign`，modlist 里 8 行 `*`）**：它们 `alwaysEnabled`、优先级为负，`stealFiles()` 只是把 Data 里已有的 esm/bsa 文件“认领”为备选源。分析后确认它们不新增路径、不改变普通 mod 的主源/状态（只会在那十几个 Data 文件的备选里多出外国源名字），故未纳入；因此 M 行是 518（517+Overwrite），而 MO2 活体 `allMods` 还会多 8 个未托管项。

### C++ 基线是怎么来的

`baseline-cpp/` 直接用**未修改的** MO2 2.5.2 源码编译：

- 原版源码（原样参与编译）：`src/shared/directoryentry.cpp`、`fileentry.cpp`、`filesorigin.cpp`、`originconnection.cpp`、`fileregister.cpp`、`src/envfs.cpp`（原版 `NtQueryDirectoryFile` 遍历器与 `ThreadPool`/`HandleCloserThread`）。
- 垫片（`shims/`，仅补 MO2 构建体系的传递依赖 / 未用到的外部库接口）：`bsatk.h`（BSA 桩，归档功能关闭不调用）、`log.h`（空实现 + 拉入 QtCore `QString`/`QObject`）、`utility.h`（`formatNtMessage`、`Guard`）、`versioninfo.h`、`prelude.h`（强制包含）。
- `harness_util.cpp`：只重实现了几个非核心 helper（`ToLowerCopy`=`CharLowerBuffW`、`CaseInsensitiveEqual`=`CompareStringOrdinal`、`ToString/ToWString`、`SetThisThreadName`、`DirectoryStats` 构造），签名取自 `src/shared/util.h`。
- `harness.cpp` 只做三件事：(1) 调原版 `DirectoryEntry::addFromOrigin` 逐 origin/多线程构建；(2) 调原版 `sortOrigins`、`cleanStructure`；(3) 输出与 Rust 同格式的 F/M/S，并按原版 `ModInfoWithConflictInfo::doConflictCheck` 松散分支统计冲突（这部分是等价重写，不是原版目标文件——见下方“活体交叉验证”作为独立佐证）。
- 多线程模式与 `OrganizerCore` 一致：先 `env::setHandleCloserThreadCount(threads)`（**实测过漏掉它会怎样：C++ 8 线程反而从 1.8 s 恶化到 2.27 s**，8 个 walker 抢 1 个 handle-closer 线程 + 1 ms 轮询；补上后 8 线程约 0.46 s）。

> 说明：安装的 V3 实例是 MO2 2.5.0（revision 22714e5c），基线用工作区里的 2.5.2 源码（与本次移植对象同版本，不是从 2.5.0 二进制反推）。

## 基准数据（9 轮交替，热缓存，每轮每配置独立进程单跑）

机器：AMD Ryzen 5 5600（6C/12T）、23.9 GB RAM、Windows 10 19044 x64；数据：manifest `bench/out/v3-full.tsv`（518 origin，扫描 259,796 个 mod 物理文件 + Data）。原始数据见 `bench/out/bench/bench_results.json`，表见 `bench/out/bench/bench_table.md`。

| 配置 | 中位总耗时 ms | min | max | add 中位 ms |
|---|---|---|---|---|
| C++ 基线 threads=1 | 1673.2 | 1633.2 | 1734.9 | 1643.9 |
| Rust mo2core threads=1 | 599.2 | 587.5 | 613.5 | 595.4 |
| C++ 基线 threads=8 | 459.2 | 433.8 | 476.0 | 421.0 |
| Rust mo2core threads=8 | 190.0 | 186.0 | 205.3 | 186.6 |
| C++ 基线 threads=10 | 446.9 | 434.0 | 461.1 | 407.0 |
| Rust mo2core threads=4 | 244.2 | 235.8 | 251.1 | 240.6 |
| Rust mo2core threads=10 | 181.7 | 177.0 | 190.2 | 178.3 |
| Rust mo2core threads=12 | 171.9 | 170.0 | 179.7 | 168.2 |

加速比（中位数）：Rust t1 / C++ t1 = **2.79×**；Rust t8 / C++ t8 = **2.42×**；Rust t10 / C++ t10 = **2.46×**；Rust t12 / C++ t10 = **2.60×**。
注意反向：**Rust 单线程（599 ms）慢于 C++ 8 线程（459 ms）**，所以“换语言”本身不够，线程数要跟上（MO2 默认 10 线程）。

其他测量事实：

- C++ 多线程输出存在**显示大小写竞争**（线程建目录先后不定）：C++ t8 对比 Rust t8 有约 2,905/172,217 条仅显示路径大小写不同的差异（此前无 Overwrite 数据集测量；语义字段全一致）；Rust 合并按 origin 优先级串行定大小写，输出确定（t1/t8/t10/t12 完全一致）。
- Rust 扫描未跳过任何文件（非 UTF-8 名/重解析点计数 = 0）。
- `harness.exe --rust-dll` 计时包含把返回的 ~33 MB C 字符串拷进 `std::string` 和写盘，约 466–506 ms，不代表扫描本身。
- 单次单独跑与 9 轮中位数有几十 ms 波动；以 9 轮中位数为准。

## 活体交叉验证（`bench/live_crosscheck.py`，只读）

V3 的 MO2 进程在运行（mo2-mcp 插件，`127.0.0.1:52525`+`X-MO2-Token`，token 从 `connection.json` 读、不打印）。脚本抽 6 个普通 mod（OVERWRITE/MIXED/OVERWRITTEN 各 2 个），用 `get_mod_conflicts`（独立于 ModInfo 缓存，实时遍历文件并调 `getFileOrigins`）与我们从 F 行推导的 overrides/overridden_by/unique 对比：

| mod（离线状态） | 结果 |
|---|---|
| NAT.CS III（OVERWRITE） | overrides/overridden_by/unique 完全一致（unique 14/14） |
| 角色-按F7-身形选择-Body Change NG（MIXED） | 完全一致（unique 9/9） |
| skse脚本（OVERWRITTEN） | 完全一致（unique 122/122） |
| CRDW AE（OVERWRITTEN） | 完全一致（unique 3/3） |
| Lumina（OVERWRITE） | 唯一差异：覆盖 USSEP 13 个文件（活体），磁盘上 USSEP 无散文件 13/13 → 来自 `unofficial skyrim special edition patch.bsa`；unique 3163 vs 3156 同因 |
| TomatoRim PBR - Landscapes（MIXED） | 唯一差异：覆盖 USSEP 27 个文件（活体），磁盘上无散文件 27/27 → 同样来自 USSEP 的 BSA |

**不可解释差异：0。** 活体工具拒绝查询 `Overwrite` 伪 mod（报 disabled），故样本排除它。

## 目录结构

```
RUST MO2\
├─ README.md                      ← 本报告
├─ rust-mo2\                      ← Rust 移植（零外部依赖）
│  ├─ Cargo.toml
│  ├─ src\lib.rs, manifest.rs, scan.rs, abi.rs, main.rs
│  ├─ tests\synthetic.rs          ← 4 个合成单测
│  └─ target\release\mo2core.dll（C ABI cdylib）、mo2core_cli.exe
├─ baseline-cpp\                   ← 原版 shared 源码 + 垫片 + harness
│  ├─ harness.cpp, harness_util.cpp, build.bat
│  ├─ shims\{bsatk.h, log.h, utility.h, versioninfo.h, prelude.h}
│  └─ build\harness.exe
├─ bench\
│  ├─ make_manifest.py            ← 真实实例/profile → manifest（含 Overwrite）
│  ├─ compare.py                  ← 逐行比对两份报告，退出码 0=一致
│  ├─ run_bench.py                ← 9 轮交替基准
│  ├─ live_crosscheck.py          ← 对运行中 MO2 的只读交叉验证（归档差异分类）
│  └─ out\  (v3-full.tsv / v3-smoke25.tsv / v3-cpp-t1.txt / v3-rust-t1.txt / v3-rust-t8.txt / v3-rust-dll.txt / bench\…)
├─ _scratch\                      ← 调试用临时文件（可删）
└─ modorganizer-2.5.2\             ← 原始 MO2 源码（未改动）
```

## C ABI（`rust-mo2/src/abi.rs`）

```
const char* mo2core_version(void);                                     // "mo2core 0.1.0 (MO2 2.5.2 directory-refresh port)"
char*       mo2core_scan_manifest_file(const char* manifest_utf8, unsigned threads);  // 返回 F/M/S/T 文本（UTF-8，NUL 结尾），失败返回 NULL
void        mo2core_free_string(char* p);
```

manifest 为 UTF-8 TSV：`<priority>\t<origin name>\t<absolute dir>`，首行是 `0\tdata\t<game Data>`，其后为启用的 mod（`priority = 该 mod 在 Profile 中的 priority + 1`，升序），最后一行是 `Overwrite`（最高 priority）。

## 复现步骤

```powershell
# 1) 生成 manifest（只读 V3 实例；自动追加 Overwrite 伪 mod）
python bench\make_manifest.py --instance "E:\Maiden Journey V3" --profile "Maiden Journey V3" --out bench\out\v3-full.tsv

# 2) 编译 C++ 基线（需 VS Insiders vcvars64 + E:\Modding\_deps 的 Qt6Core）
cmd /c baseline-cpp\build.bat

# 3) 编译/测试 Rust
cargo build --manifest-path rust-mo2\Cargo.toml --release
cargo test  --manifest-path rust-mo2\Cargo.toml --release

# 4) 对照（示例：C++ 单线程 基线 vs Rust 单线程）
$env:PATH = "E:\Modding\_deps\qt-6.5.0-msvc2019_64\6.5.0\msvc2019_64\bin;" + $env:PATH
baseline-cpp\build\harness.exe --manifest bench\out\v3-full.tsv --out bench\out\v3-cpp-t1.txt --threads 1
rust-mo2\target\release\mo2core_cli.exe scan --manifest bench\out\v3-full.tsv --out bench\out\v3-rust-t1.txt --threads 1 --quiet
python bench\compare.py bench\out\v3-cpp-t1.txt bench\out\v3-rust-t1.txt      # → RESULT: IDENTICAL

# 5) 基准
python bench\run_bench.py --rounds 9

# 6) 走 C ABI 验证 DLL
baseline-cpp\build\harness.exe --manifest bench\out\v3-full.tsv --out bench\out\v3-rust-dll.txt --threads 10 ^
  --rust-dll rust-mo2\target\release\mo2core.dll

# 7) 对运行中的 MO2 做只读交叉验证（需要 MO2 运行且 mo2-mcp 插件在监听）
python bench\live_crosscheck.py
```

## 要真正接进 MO2，还差什么

1. **接入层**：在 `DirectoryRefresher::refresh()`/`onDirectoryRefreshed()` 里把 `mo2core_scan_manifest_file` 的结果喂回 MO2 的 `DirectoryEntry`/`ModInfo`（或先做影子对照）。本次只交付了可加载 DLL + 验证，不改 MO2 二进制。
2. **补齐范围**：BSA/BA2 归档解析（V3 开着 `archive_parsing_experimental=true`，这块在真实刷新里很可能占大头）、`.mohidden`、未托管 mod、其余 ModInfo 状态、UI 刷新。
3. **端到端测量**：重编 MO2 后在测试实例（如 V4）上测冷/热启动与刷新耗时，才能说“MO2 更快了多少”。
4. **预期管理**：本模块在 V3 数据上把松散文件阶段从 ~0.45 s 降到 ~0.18 s（省 ~0.26 s/次刷新）；MO2 启动还有 Qt/插件/归档/UI 等成本，**整体翻倍不现实**。
5. **许可**：MO2 为 GPLv3，这份衍生移植发布时应沿用 GPLv3 兼容许可；代码仅借鉴/重写语义，未复制原文件。

## 已知限制

- **归档内容不在树里**：V3 配置开启归档解析，活体 MO2 的 `getFileOrigins` 对 BSA 内文件会给出额外来源（如 USSEP 的 BSA）；我们的 F/M 只描述松散文件子集，因此“与 C++ 基线一致”和“与活体一致（除归档差异）”是两条互补证据。
- Rust 大小写折叠用 `str::to_lowercase()`（Unicode），原版用 Win32 `CharLowerBuffW`；在 V3 全量数据上无差异，但理论上少数非 ASCII 字符可能不同。
- Rust 遍历用 `std::fs::read_dir` 并跳过符号链接/重解析点（V3 上为 0 个）；原版 walker 递归所有目录项。
- C++ 的多线程树在显示大小写上有竞争（原版行为），所以跨线程的显示路径不代表确定输出；语义字段（主源/备选/状态）不受影响。
- 基准是热缓存、单机、交替 9 轮中位数；未做冷缓存（drop cache 需管理员权限）与跨机验证。
- 数据快照取自 2026-12-26 15:5x 左右的 V3 磁盘；运行中的 MO2 树是 15:13 启动时刷新+后续可能的变化，未做文件级逐条核对（只抽样 6 个 mod）。
