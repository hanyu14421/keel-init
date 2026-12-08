# keel-init

容器里的服务管理器（目标是 PID 1）。骨架照 dinit，只补它的留白：可观察性、时间维度、资源边界、关机语义、timer 与 socket 激活。**明确不做 systemd 的沙箱族**（namespace / seccomp / capability / `NoNewPrivileges`）。

## 现在到哪一步

- **设计冻结**：`docs/` 五份文档（`STATE.md` / `FAILED.md` / `STATE-MATRIX.md` / `LANDING.md` / `PRINCIPLES.md`），冻结清单见 `docs/FREEZE.md`。
- **M1 五态核心**：`src/keel_lifecycle.c` + `src/keel_lifecycle.h`。纯状态机：给一个单元和一个事件，算出新状态与副作用标记。**不 fork、不 kill、不碰文件描述符、不接 PID 1**。
- **测试**：`tests/lifecycle/`，43 个确定性场景（事件由测试喂进去，不 sleep、不看时序），行为基线 `tests/golden/lifecycle-43.trace` 逐字节比对。另有属性测试 `tests/prop/prop_test.c`（固定种子、可重放）与覆盖率报告 `scripts/coverage.sh`；幂等性逐事件定义见 `docs/IDEMPOTENCE.md`。**R1（真实资源生命周期）**：目前只有设计文档 —— `docs/RESOURCE-MODEL.md`（归属、清理契约、fd 与在途动作、五态映射表）与 `docs/RESOURCE-TEST-PLAN.md`（辅助程序设计与场景/失败条件），第二轮修订待复审，尚未写任何 `fork`/`kill`/fd 代码。文档写明 Keel 目前**不能证明进程组已排空**，只能做存在性检测；cgroup v2 / pidfd / subreaper 仅列为候选，未选定；`is_settled()` 不是“进程树已清空”的充分证明，且 FD 清理失败在“已无可执行动作”时存在已知的字段表达缺口（R1-D 前必须裁定）。**R1-B** 已落地单进程真实生命周期：`tests/helpers/svcprobe.c`（测试替身，fd 5 用 CLOEXEC 区分 exec 成败）与 `tests/real/real_test.c`（`meson test` 的 `real` 用例，RT-01…RT-06）。只覆盖单进程，进程组排空与资源所有权仍未验证。

**口径**：这些产出只证明“已写下的约束在已跑过的路径上没被违反”，不等于状态机已充分验证——覆盖率仍有未覆盖空间，随机流只覆盖进程内状态机，真实资源生命周期（进程组/信号/cgroup 排空）不在其覆盖范围。
- **不变量检查器**：`src/keel_invariants.c`，14 条生命周期约束，接在 `fresh()` 与每一次 `step()` 上；自测独立可执行 `invariants_test`。
- **覆盖台账**：`docs/TEST-MATRIX.md`（138 格，一行一格），由 `scripts/matrix_ledger.py` 从矩阵与场景标注生成，CI 校验是否同步。
- **人工接管**：只有约束、没有实现，见 `docs/TAKEOVER.md`。

**还没做的**：真实进程与进程组管理、信号与收尸、cgroup 排空、socket / timer 激活、依赖图传播、`keel-ctl` CLI、以及作为 PID 1 的关机流程。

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
src/      keel_lifecycle.h/.c   M1 五态核心
tests/    lifecycle_test.c      确定性事件驱动测试（19 个场景）
scripts/  check_lines.sh        行数上限检查 / build_strict.sh 零警告门槛
```

## 一条硬规矩

失败之后不谎报状态、不遗留失控资源、不被旧回调污染。做不到这三点的实现，宁可不上。
