# AGENTS.md — 开发规范（接手必读）

**项目**：MO2 2.5.2 + Rust 局部重写（`mo2core.dll` / USVFS）。保留 C++/Qt 外壳与插件兼容，逐步把纯计算热路径下沉到 Rust。中文交流，重实测证据；**文档只写结论、证据指针、硬约束**。

## 红线
- 用户生产整合包实例**只读**：不运行其 MO2、不改任何文件；测试一律用构建根内的 `V3test` profile。
- 用户便携实例属用户数据：改前备份 + 哈希校验，不动 `ModOrganizer.ini` 与数据目录；游戏启动与 mod 开关由用户操作。
- 禁永久删除，归档用 Move-Item；同步源码到构建根后刷新 `LastWriteTime`，否则增量编译不生效。
- USVFS 共享内存禁止裸指针 / `string_view`，跨进程引用只用相对偏移类型。

## 风险分级与必过门（按最高级执行，不确定就升一级）

| 级 | 范围 | 必过门 |
|---|---|---|
| L0 | 文档/脚本/工具 | 实跑一次，连续两轮无自污染 |
| L1 | 纯 Rust 算法 | `cargo test --release` + 与 C++ 参考逐字节对拍 |
| L2 | C ABI + C++ 集成 | L1 + `MO2_*_RUST=compare` 0 差异 + 回退开关 + `release_gate.ps1` |
| L3 | USVFS 共享内存/跨进程 | L2 + 静态审计 6 项（附 grep 证据）+ 3× `run_dirprobe.ps1` + `run_vfstest.ps1` |
| L4 | 注入/启动路径/优先级 | L3 + 真实 SKSE 连续 ≥5 次 + 基线对照 |

## L3 静态审计 6 项（逐条附证据，禁写「已审查」）
1. 新增/修改字段的全仓库读写点全覆盖（grep 输出）
2. 绕过封装直连容器/字段的调用点逐一核对（如 `m_Nodes.emplace`）
3. 跨进程安全：无裸指针/`string_view`，用 `OffsetPtrT`
4. 生命周期：删除/拷贝/异常路径无悬空，绑定前不被读取
5. 递归与分支边界：显式参数，不靠运行时状态碰巧正确
6. 探针盲区说明：哪些语义探针测不到、由哪条审计覆盖

## 可提交证明（无 `PROOF_READY` 不得 commit / push / 发 Release）
设 `MO2_BUILD_ROOT`（构建根）、`MO2_QT_ROOT`（Qt），跑齐上表全部必过门后生成 `docs/proofs/<id>.json`：

```json
{"change_id":"...","date":"...","risk_level":"L3","scope":"...","files":[],
 "contract":{"semantics":"...","abi":[],"rollback":"..."},
 "gates":{"cargo_test":{"exit_code":0,"evidence":"..."},"diff_baseline":{},"compare":{},
          "release_gate":{"exit_code":0,"evidence":"...","report":"..."},
          "dirprobe_3x":{},"vfs_cli":{}},
 "audit":{"member_access_coverage":{"pass":true,"evidence":"grep ..."},
          "encapsulation_bypass":{},"cross_process_safety":{},"lifetime":{},
          "recursion_edge_cases":{},"probe_blind_spots":{}},
 "known_risks":[],"verdict":"PENDING"}
```

校验：`python scripts/test/commit_proof.py --proof docs/proofs/<id>.json`。缺门、缺证据、审计未全 `pass=true`、或自填 `READY` → `PROOF_BLOCKED`；有未验证稳定性风险须标「测试构建，未发布」。

## 纪律
- 单变量改动；先审计后宣称；探针通过 ≠ 语义等价；以 C++ 实际行为为准写对拍。
- 基线 FAIL 先逐行 diff 归因（仅数据变化才可 `-UpdateBaseline`）。
- ≤2 次成功 ≠ 稳定；结论被推翻改原文件注明日期。

## 入口
`docs/BUILD.md`（环境搭建）· `docs/RUST-MIGRATION.md`（模块台账）· `docs/diff-baselines/`（黄金基线）· `docs/proofs/`（证明）· 脚本在 `scripts/test/`。本机现场状态见不入库的 `HANDOFF.md`。
