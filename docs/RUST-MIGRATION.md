# Rust 渐进式重写台账（长期攻坚）

> 建立：2026-12-28。本文件是「哪些模块迁、怎么迁、怎么证明一比一」的单一事实源。
> 更新规则：每完成/放弃一个模块，当场更新本台账与 `docs/diff-baselines/`，不要把结论只留在会话里。

**阶段进度（2026-12-28 04:13）**：
- 阶段 0 地基 ✅：对拍框架 + 黄金基线 + 一键门禁 + 废弃 beta.3 zip 归档
- 阶段 1 数据层练兵 ✅：M-01 `meta.ini` 键值提取 471 文件 0 差异；M-02/M-03 评估暂缓
- 阶段 2 VFS 主攻 ✅：M-06 单份节点名（`OffsetPtrT`）+ M-06b `linkTarget` 池化（`B2C877B0…`，585→522ms ~10%）；3/3 dirprobe + CLI VFS + 门禁 14/14；用户更新 PGLite 后多次 SKSE 无崩，稳定性收口确认（旧崩溃归因见 `HANDOFF.md` 第 6 节第 2 条）
- 阶段 3 归档与启动层 ✅：M-08a 命令行拆分 0 差异；M-07 BSA / M-08b 复核暂缓
- 阶段 4 性能攻坚 ✅（L4 收口）：M-06b `linkTarget` 池化 + M-06c 快速 ASCII 比较器 + 透明 `lower_bound`/`emplace_hint`（`59C48015…`，累计 585→512ms ~12.5%）；`emplace` 206→190ms、`createNode` ~170ms、`createPtr` ~46ms。NodePoolAllocator / cached_node_allocator 池化 map 节点均回退
- 阶段 4b DirectoryRefresher Rust 侧 ✅（L2 收口）：`InlinePath` 48 字节内联路径 + 内联目录前缀（`scan.rs`），walk 153.5→74.3ms、scan 213.3→128–133ms、刷新总耗时 ~387→300ms；输出逐字节一致（`DIFF_PASS`），门禁 14/14；证明 `docs/proofs/rust-scan-inline-path-20261228.json`；`mo2core.dll=6E78BE84…` 已部署本地便携
- 发行收口：`v2.5.2-rs-beta.4`（全游戏通用版第一轮 + 性能攻坚收口）打包验证并发布 GitHub Pre-release；候选包全新解压两轮 alive=True/0 bad lines，用户 SKSE 多次实测正常退出（exit code 0）。
- 当前门禁 14/14 PASS + 3/3 dirprobe；`59C48015…` 已部署本地便携，**用户 L4 实测 SKSE 无崩溃**（04:29 SKSE 日志更新、无新 DumpDiver 报告）；收口证明 `docs/proofs/vfs-perf-l4-20261228.json`（`PROOF_READY risk=L4 gates=7`）；已本地提交 `c0f57d4`→`d1f1891`→`7938d03`→`fc78016`，未 push、未发布

## 1. 目标与边界

**目标**：以 Rust 逐步替换 MO2 中最慢、最纯计算的模块，最终在真实整合包工作流里比原版 MO2 更快、更稳、且插件/实例完全兼容。

**不可越过的边界**：
- **Qt GUI 外壳**（`components/organizer/src`，585 文件 / 115,361 行）：moc、信号槽、`.ui`、`QAbstractItemModel`、翻译/主题全部依赖 C++ 元对象系统 → **保持 C++/Qt，不逐文件翻译**。
- **插件 ABI**（4 插件合计 15,354 行，C++ 虚表 + CPython + PyQt6 `mobase`）：**保持接口兼容，不改 ABI**。
- **USVFS 跨进程共享内存与进程注入**：可迁宿主侧计算，但共享内存布局为红线（beta.1 因 `std::string_view` 跨进程失效崩溃）。

**唯一迁移范式**（由 `mo2core` 验证）：
> Rust cdylib 产出**纯数据**（TSV / 二进制 manifest）→ C++ 原类解析消费 → 保留 C++ 原路径与环境变量回退 → 与 C++ 双跑逐字节/逐行对拍通过后切换。

C++ 类签名、Qt 信号槽、插件接口一个字不改；每模块独立提交，随时可退。

## 2. 「一比一」的判定与三道门

「一比一」= **行为等价 + 输出逐字节（或逐行）一致**，不是逐行翻译 C++ 语法。每个模块切换前必须过三道门：

| 门 | 内容 | 工具 |
|---|---|---|
| G1 差分对拍 | 同一输入下 C++ 原路径与 Rust 新路径输出逐字节/逐行一致；首个差异偏移或行号可定位 | `scripts/test/diff_harness.py`（`manifest` / `snapshot` / `compare` / `baseline` / `check`） |
| G2 跨进程与 CLI 探针 | 涉及 VFS/共享内存时必跑 `dirprobe` 跨进程目录枚举 + CLI VFS 重定向 | `_scratch\run_dirprobe.ps1`、`scripts/test/run_vfstest.ps1` |
| G3 真实启动 A/B | 全新解压两轮 GUI 启动 + 至少 N 次真实 SKSE 启动到主菜单（用户实测） | `scripts/test/release_gate.ps1` |

Rust 侧另需 `cargo test --release` 全部通过。任何一道门失败 → 保留 C++ 回退路径，不切换默认。

### 对拍框架用法

```powershell
$env:MO2_BUILD_ROOT = 'E:\Modding\projects\mo2-rust-rebuild'
# 一条命令：生成 V3test 518-origin manifest -> text/binary 快照 -> 与黄金基线比对
powershell -File scripts\test\run_diff.ps1
# 仅在确认语义变更后才更新基线：
powershell -File scripts\test\run_diff.ps1 -UpdateBaseline
```

通用能力（`diff_harness.py`）：`snapshot --kind tree [--with-content]` 对任意目录生成确定性快照；`compare --a X --b Y` 自动按文本逐行 / 二进制逐字节比对并输出首个差异位置。后续模块直接复用，不必另写对拍脚本。

大产物在 `<BuildRoot>\diff\`（不入仓），黄金基线 JSON 在 `docs/diff-baselines\`（入仓）。

## 3. 黄金基线（2026-12-30 01:16 更新；同步修正 12-28 03:01 后未同步的旧表）

V3test 当前 manifest：SHA256 `D4C9A6B7F63CAECBFF11A2E3B5B9353121A1189F3C050C2FB888DD16C7AB3B96`（66,588 B，516 行 = `data` + 515 个启用且目录在磁盘上存在的 mod；`game_data` 指向构建根 `gamePath` 的 `Data`）。
**priority 规则**：data=0；启用 mod 按 `modlist.txt` 顺序为 `N+1 .. 1`（与 MO2 内部 priority 反向、`e.priority + 1` 一致）；junction 路径解析为真实路径。注意 V3test `modlist.txt` 目前写着 517 个 `+`，其中 `RaceMenu Anniversary Edition`、`优化-静态物体预合并-Faster Objects` 两个 mod 的源目录已被从 V3 `mods` 删除（V3test 下仅剩失效 junction，`Path.is_dir()=False`），manifest 生成时跳过它们。

| 快照 | 基线 SHA256（剔除 `T` 行正文） | 字节数（正文） | 非 T 行数 / 说明 |
|---|---|---|---|
| `mo2core-v3test-text.json` | `FEA055EC6C5B80D979553FC7CBBF3762E745612C43ED0111A3ED9700839FCCFA` | 30,908,461（含 T 行原文件 30,908,557 B） | 172,178 行（F 171,662 + M 515 + S 1） |
| `mo2core-v3test-binary.json` | `0662EC63339844D5F4ADC8A10469FD7E5E0F818577F9CE9EAF577A113256306E` | 13,760,806 | `mo2core.dll` `6E78BE84…` |

基线变更历史（仅数据变化才更新基线）：
- 12-27 基线 `2BF6F837…`/`B40AA6EB…` → 12-28 03:01 `7BF31980…`/`B8FC786A…`（用户删 PGLite `classification.bin`）→ 12-28 03:48 `8959E4D9…`/`AFE1890E…`（用户删 RaceMenu 界面/翻译文件；当时非 T 行 172,188、正文 30,909,759 B、binary 13,761,454 B、输入 manifest `8E52DAD1…`）。旧基线备份在 `E:\Modding\_archive\mo2-rust-cleanup-20261227\golden_baseline_pre_20261230_8959E4D9`。
- **2026-12-30 更新至 `FEA055EC…` / `0662EC63…`**：12-30 重跑门禁时旧基线 FAIL，先做归因再 `-UpdateBaseline`：
  - 输入 manifest SHA256 从 `8E52DAD1…` 变为 `D4C9A6B7…`（2 个启用 mod 目录已从磁盘移除，manifest 518→516 行，后续 mod 的 priority 序号整体偏移）；非 T 行数 172,188→172,178 恰少 10 行（2 行 M + 8 行 F），binary 少 648 B。
  - **同输入代码等价验证**：用原版 `DirectoryEntry` 源码编译 C++ 参考 harness（`baseline-cpp`），与 `mo2core.dll`（`--rust-dll`）在同一当前 manifest 上对比：文件集合 `171,662 == 171,662`（`only_cpp=0`、`only_rust=0`），胜者/alts 0 差异（`value_diffs == display_only`），冲突状态 M 0 差异，汇总 S 一致。差异仅为目录显示路径大小写（C++ `addFromOrigin` 按 priority 升序插入且并行建树有线程时序影响，Rust `dir_disp` 按首源 manifest 顺序生成；不影响文件归属/冲突/VFS 重定向）。C++ 并行两次运行间自身有 3,638 处 display 大小写波动；Rust 连续 4 轮及 `--threads 1` vs `--threads 16` 输出逐字节一致（`FEA055EC…`）。GUI 实机 `MO2_RUST_REFRESHER=0` 回退开关正常走纯 C++ 刷新。

## 4. 模块台账

状态：`DONE` 已迁移并通过三道门 / `WIP` 进行中 / `TODO` 待开始 / `FROZEN` 边界冻结不迁 / `HOLD` 暂缓。

| ID | 模块 / C++ 入口 | 规模 | 状态 | Rust 对应 / ABI 契约 | 回退开关 | 对拍方式 | 退役条件（删旧 C++ 路径） |
|---|---|---|---|---|---|---|---|
| M-00 | `DirectoryRefresher::refreshLooseFilesWithRust`（`directoryrefresher.cpp:631`）+ `finishRustTree` | 1,112 行 C++ → 1,696 行 Rust | **DONE** | `rust/mo2core`；`mo2core_scan_manifest_binary` / `mo2core_free_buffer` / `mo2core_set_worker_priority` / `mo2core_version`；输出二进制 manifest | `MO2_RUST_REFRESHER=0`；DLL 缺失或返回异常自动回退 | G1 黄金基线 + G2 `dirprobe`/`run_vfstest` + G3 | 长期保留双轨；上游 refresher 重构时再评估 |
| M-01 | `parseMetaIniFast` 字节级键值提取层（`modinforegular.cpp:296`；`preReadMeta:757`） | 1,648 行 C++（仅键值提取子集） | **DONE（2026-12-28）** | `rust/mo2core/src/meta.rs`；`mo2core_meta_parse_kv(raw, len, out_len)` 输出 `[u32 LE klen][key][u32 LE vlen][value]` 长度前缀二进制；C++ 保留 Qt 类型解释与缓存读写 | `MO2_META_RUST=0`（纯 C++）、`=compare`（双跑比对）、缺省 1（Rust + 失败回退 C++） | G1 `run_meta_diff.ps1`：V3test 471 个 meta.ini 双跑 `compare mismatches=0`（469 成功解析逐键值一致，2 双方均判非法并回退 QSettings）；G3 完整门禁 PASS | 连续 2 个稳定版本 + 无 meta 解析回归 |
| M-02 | `bbcode.cpp` | 318 行 | HOLD（2026-12-28 评估） | 依赖 QRegularExpression(PCRE2) 语义，Rust 复刻难以保证一比一；收益毫秒级 | — | — | 除非未来瓶颈转移到 BBCode 渲染，否则不迁 |
| M-03 | `csvbuilder.cpp` | 254 行 | HOLD（2026-12-28 评估） | 依赖 QVariant/QIODevice，可迁子集收益毫秒级 | — | — | 除非 CSV 导出成为瓶颈，否则不迁 |
| M-04 | `archivefiletree.cpp` | 280 行 | TODO（阶段 1 评估） | 输入 BSA 目录记录 → 排序后文件树 | 环境变量开关 | G1 + G2 | 连续 2 个稳定版本 |
| M-05 | `modlistsortproxy.cpp` 排序比较纯函数 | 683 行（仅比较子集） | TODO（阶段 1 评估） | 拟 `mo2core_sort_key`：确定性排序键 | 环境变量开关 | G1：全量 mod 列表排序结果逐行对拍 | 连续 2 个稳定版本 |
| M-06 | USVFS 单份节点名（`directory_tree.h:703`、`tree_container.h:404`） | 13,579 行 C++（仅共享内存树 2 文件） | **AUDITED + FIXED（2026-12-28；审计查出 2 处漏绑 `m_NameRef` + `copyTree` 递归误判并修复，DLL `92BB36AA…` 已同步本地便携）** | 子节点 `m_Name` 空 `StringT`（不分配）+ `OffsetPtrT<const StringT> m_NameRef` 指向父 `m_Nodes` map key；仅根节点保留独立 `StringT`；`set()`/`addChildNode()`/`addNode()`/`copyTree()` 全部绑定。跨进程安全，无裸指针 | 原 DLL `3BDA735C…` 与审计前 `A65F8812…` 备份于 `E:\Modding\_archive\mo2-rust-cleanup-20261227\` | 3/3 `DIRPROBE_PASS`、`OPEN_OK`、完整门禁 14/14 PASS；VFS mapping 592ms（无明显时序收益，主要省每节点一次分配） | 真实 SKSE 多次启动无崩溃后再考虑分发 |
| M-06b | `RedirectionData::linkTarget` 池化（`redirectiontree.h`、`usvfs.cpp`） | 4 文件 / +125 行 | **DONE（2026-12-28 03:50；PROOF_READY `docs/proofs/vfs-linktarget-pool-20261228.json`）** | `LinkTargetPool` 1MB chunk + `SharedStringRef`（`OffsetPtrT<const char>` + len），兼容 `.c_str()/.length()/.size()/.empty()`；`dataAssign` 增 allocator 参数以在 reassign 时重建新段池；目录节点改 `RedirectionDataView`；`MO2_VFS_PROFILE` 诊断开关 | git 回滚；旧 DLL `92BB36AA…` 备份于 `_archive` | 门禁 14/14 + 3/3 dirprobe + OPEN_OK；映射 585→522ms（~10%） | 用户实测稳定后可部署 |
| M-07 | BSA / BA2 索引（bsatk，~60–70ms） | — | HOLD（2026-12-28 复核） | 迁移需重写 bsatk 解析器，工作量大、风险高、收益仅 ~60ms；维持 REBUILD-REPORT 更新 52 结论 | — | — | 除非归档解析成为新瓶颈，否则不迁 |
| M-08a | `env::splitExeAndArguments`（`env.cpp:735`） | 27 行 C++ 子集 → `rust/mo2core/src/env.rs` | **DONE（阶段 3 首个模块，2026-12-28）** | `mo2core_env_split_cmdline(cmd_utf16, len, out_len)` 输出 `[u32 LE exe_len][exe][u32 LE args_len][args]`；UTF-16 输入、`char::is_whitespace` 对齐 Qt `\s` / `QChar::isSpace()` | `MO2_ENV_RUST=0`（纯 C++）、`=compare`（双跑 + 7 样本自检）、缺省 1（Rust + 失败回退 C++） | G1 `run_env_diff.ps1`：7 样本 + 实际调用 `compare mismatches=0`；cargo 4/4；完整门禁 PASS | 连续 2 个稳定版本 |
| M-08b | `env.cpp` 其余 / `instancemanager.cpp` / `installationmanager.cpp` | 1,272 / 945 行 | HOLD（2026-12-28 评估） | 多为 Windows API/注册表/Qt，纯计算子集（如 `formatCommandLine` 依赖 FormatMessageW）收益近零 | — | — | 仅在出现明确性能瓶颈时再拆 |
| F-01 | Qt GUI 外壳与所有 `.ui`/模型视图 | 115,361 行 | **FROZEN** | 不迁；仅允许类内部纯计算下沉到 `mo2core` | — | — | — |
| F-02 | 插件 ABI 与 Python/CLR 预热桥 | 15,354 行 | **FROZEN** | 保持 C++ 虚表 / `mobase` 接口不变 | — | — | — |
| F-03 | 启动进程注入与 USVFS hook 层 | — | **FROZEN** | 仅宿主侧计算可迁 | — | — | — |

## 5. 发布门禁与纪律

总规范与门禁见 **`AGENTS.md`**；未产出 `PROOF_READY`（`scripts/test/commit_proof.py`）不得提交或发布。核心纪律：

1. 一次只迁一个模块、只动一个变量；编译后同步文件到构建根必须 touch `LastWriteTime`。
2. 每模块先补 G1 对拍基线，再切默认路径；失败立刻回退 C++，不「先发再修」。
3. V3 实例只读、测试用 V3test；禁止永久删除，归档用 `Move-Item` 到 `E:\Modding\_archive`。
4. 发布前必过全新解压两轮启动 + `dirprobe` + CLI VFS + 真实 SKSE 启动 A/B；README 推荐状态与 Release 正文同步。
5. 概率性 `NiSourceTexture::__vecDtor` exit 崩溃未定位前，不做任何「最小化 / 降优先级 / 修剪工作集」后台驻留改动，也不默认开启 M-06。
