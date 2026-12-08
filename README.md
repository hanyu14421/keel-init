# keel-init

一个**能管理真实服务、能独立运行、也能在 QEMU 中作为 Linux PID 1 启动和关机**的服务管理器。
骨架照 dinit，只补它的留白：可观察性、时间维度、资源边界、关机语义、timer 与 socket 激活。**明确不做 systemd 的沙箱族**（namespace / seccomp / capability / `NoNewPrivileges`）。

PID 1 与服务管理能力**一起做**，不排成“先做进程管理器、之后再改造”。PID 1 是**运行模式**，不是多加一个 `--pid1` 参数；路线与阶段判据见 `docs/PID1-ROADMAP.md`（草案）。

## 现在到哪一步

- **设计冻结**：`docs/` 五份文档（`STATE.md` / `FAILED.md` / `STATE-MATRIX.md` / `LANDING.md` / `PRINCIPLES.md`），冻结清单见 `docs/FREEZE.md`。
- **M1 五态核心**：`src/keel_lifecycle.c` + `src/keel_lifecycle.h`。纯状态机：给一个单元和一个事件，算出新状态与副作用标记。**不 fork、不 kill、不碰文件描述符、不接 PID 1**。
- **测试**：`tests/lifecycle/`，43 个确定性场景（事件由测试喂进去，不 sleep、不看时序），行为基线 `tests/golden/lifecycle-43.trace` 逐字节比对。另有属性测试 `tests/prop/prop_test.c`（固定种子、可重放）与覆盖率报告 `scripts/coverage.sh`；幂等性逐事件定义见 `docs/IDEMPOTENCE.md`。**R1（真实资源生命周期）**：`docs/RESOURCE-MODEL.md`（归属、清理契约、fd 与在途动作、五态映射表）与 `docs/RESOURCE-TEST-PLAN.md`（辅助程序设计与场景/失败条件）已**冻结**（R1-A）；**R1-B 已完成单进程真实生命周期验证**：`tests/helpers/svcprobe.c`（测试替身，fd 5 用 CLOEXEC 区分 exec 成败）与 `tests/real/real_test.c`（`meson test` 的 `real` 用例，RT-01…RT-06，71 项断言）。**进程组与完整资源树仍未验证**——文档写明 Keel 目前**不能证明进程组已排空**，只能做存在性检测；`is_settled()` 不是“进程树已清空”的充分证明，且 FD 清理失败在“已无可执行动作”时存在已知的字段表达缺口（R1-D 前必须裁定）。资源域机制另见 `docs/R1-C-CAPABILITY-COMPARISON.md`。

**口径**：这些产出只证明“已写下的约束在已跑过的路径上没被违反”，不等于状态机已充分验证——覆盖率仍有未覆盖空间，随机流只覆盖进程内状态机，真实资源生命周期（进程组/信号/cgroup 排空）不在其覆盖范围。
- **不变量检查器**：`src/keel_invariants.c`，14 条生命周期约束，接在 `fresh()` 与每一次 `step()` 上；自测独立可执行 `invariants_test`。
- **覆盖台账**：`docs/TEST-MATRIX.md`（138 格，一行一格），由 `scripts/matrix_ledger.py` 从矩阵与场景标注生成，CI 校验是否同步。
- **人工接管**：只有约束、没有实现，见 `docs/TAKEOVER.md`。
- **阶段 1 第一批（真实运行时）**：`src/keel_runtime.h` / `.c` —— 事件循环 + `signalfd(SIGCHLD)` + 子进程三条通道（fd 3/4/5）+ 截止时间 + 清理驱动（TERM→宽限→KILL→等 `PROCS_GONE`）+ 单元级错误隔离。用例在 `tests/runtime/rt_test.c`（RT-11…RT-17，7 个端到端场景）。**这只是"链是否接通"的用例，不等于阶段 1 判据已成立**；cgroup / subreaper / pidfd / 重启策略 / 依赖图 / 配置语言 / CLI 都还没有。

**还没做的**（对应 `docs/PID1-ROADMAP.md` 的五个阶段，均未开始）：

- 阶段 1 核心运行时：事件循环、信号接收、真实事件源接进 `keel_dispatch`、单元级错误隔离。
- 阶段 2 完整服务生命周期：进程组与多次 attempt、重启策略、socket / timer 激活。
- 阶段 3 资源树：cgroup v2 / pidfd / subreaper 的任何实现（目前只有能力比较，后端未选定）。
- 阶段 4 PID 1 能力：特殊信号、孤儿接管、全局收尸、启动环境初始化、关机与最终清理。
- 阶段 5 QEMU 整机验收。

另有 `keel-ctl` CLI、依赖图传播未做。`docs/R1-C-CAPABILITY-COMPARISON.md` 的 T-1/T-2 仍是待实测项，
`docs/R1-C-TECHNICAL-DECISION.md` 仍是评审草案（Q4/Q5/Q7/Q8 与后端选型未裁定）。

## 构建与测试

```sh
sh scripts/build_strict.sh     # 零警告门槛：干净重建 + 告警数必须为 0 + 全部测试
sh scripts/check_lines.sh      # 任何源文件 ≤ 700 行
python3 scripts/matrix_ledger.py --check   # 覆盖台账与矩阵/标注是否同步
```

构建只有一条路径：**meson + 单标准 C23**（编译器只认旧名 `c2x` 时退用它，兼容宏在 `include/keel/c_compat.h`），静态优先：`STATIC=1 sh scripts/build_strict.sh`。换 libc 就换 `CC`（gcc / musl-gcc / alpine 的 cc），构建定义不改。

档位由编译器能力决定，所以"在 gcc 11 上编过"不等于"正式 C23 档位已经验过"——后者只能看 gcc 14+ / clang 那几组 CI 的输出。本地只有 gcc 11.4，clang / musl / 发行版矩阵都在远端 CI，证据按 commit 追溯（见 `docs/PORTABILITY.md` 末节）。

## 目录

```
docs/     设计文档（唯一语义来源；冲突时以 FAILED.md 与 STATE.md 为准）
          FREEZE.md 冻结清单 / STATE-MATRIX.md 转换矩阵 / TAKEOVER.md 人工接管约束
          PORTABILITY.md 可移植性与证据追溯 / PRINCIPLES.md 原则
          R1-C-CAPABILITY-COMPARISON.md 资源域能力比较（研究比较文档：cgroup v2 / pidfd /
          subreaper / PGID 的分工与降级，**后端尚未选定、未实现**）
          R1-C-TECHNICAL-DECISION.md 资源域技术裁定案（评审草案，未冻结）
          PID1-ROADMAP.md 目标变更与 PID 1 路线（草案：五阶段 + 三条底线 + 验收口径）
src/      keel_lifecycle.h/.c   M1 五态核心 / keel_invariants.h/.c 不变量检查器
          keel_runtime.h/.c    阶段 1 真实运行时（事件循环 / 信号 / 子进程通道 / 清理驱动）
tests/    lifecycle/ 43 个确定性场景 / prop/ 属性测试 / real/ 真实进程用例 + helpers/ 测试替身
          runtime/ 阶段 1 端到端用例（真实 fork/exec + SIGCHLD + 截止时间）
scripts/  check_lines.sh 行数上限 / build_strict.sh 零警告门槛 / coverage.sh 覆盖率 / matrix_ledger.py 覆盖台账
```

## 一条硬规矩

失败之后不谎报状态、不遗留失控资源、不被旧回调污染。做不到这三点的实现，宁可不上。
