# 开工前的冻结清单

设计阶段收尾。本文件只记录**冻结结论**与**实现顺序**，不再往这里加设计条目；语义以 `FAILED.md` / `STATE.md` 为准，本文件与它们冲突时以它们为准。

## 1. 四份文档交叉审查的结论

- 第五态的**唯一详细规范**是 `docs/FAILED.md`；`STATE.md` §4 只留四条不变量与指针，不复述细节。
- 落点两维度只在 `STATE.md` §2 的"落点由两个维度决定"表定义一次；`LANDING.md` 与 `FAILED.md` 只引用。
- 通知码只在 `FAILED.md` §4.5 定义一次；`PRINCIPLES.md` 28 只给约束。
- 唯一一份 `cause` 集合在 `landing.c` 里叫 `SELF_FAILURE_SET`（六项，不含 `STOP_TIMEOUT` / `STOP_FAILED`）。

本轮交叉审查改掉的不一致（都已落盘）：

1. `LANDING.md` 旧 `FAILURE_SET` 含 `STOP_TIMEOUT` / `STOP_FAILED`，与"它们是 `clear_result` 取值"冲突 → 改名并收窄。
2. `STATE.md` §4.8 表列错位、且"停止超时"行把 `STOP_TIMEOUT` 当 `cause` → 补列、改为"不改写 `cause`"。
3. `STATE.md` §11 返回码 `3` 未写 `SETTLED` → 补齐。
4. 上一轮我给 `STARTING` 启动失败配了 `SELF_FAILURE` 通知，与"`satisfied` 在 `STARTING` 期间恒为 false、从未翻转"矛盾 → 改为**不发通知**（`FAILED.md` §5）。

## 2. 冻结的字段语义

| 字段 | 冻结语义 | 谁写 |
|---|---|---|
| `cause` | 离开**可用状态**那一刻写一次，此后不改写；`STOPPING` 期间的异常只进 `last_exit_status` | 落点判决 |
| `clear_result` | 本轮资源有没有收干净；只由资源事实或明确清理失败判据推进 | 落点判决 |
| `last_failure` | 上一轮失败快照；新一轮启动不许抹掉，替换前先写 `previous_failure` 审计 | 落点判决 |
| `pending_start` | 排队意图，**不携带启动授权**；兑现必须再过 `is_settled()` + `reset` 门槛 | 收到启动请求时 |
| `attempt_gen` | **轮次身份**：进 `WAIT_DEPS` / `WAIT_RESTART` 时递增（`STATE-MATRIX.md` 注 M）；进程创建、收请求、清理超时、转 `SETTLED` 都不增 | 开新一轮 |
| 一次性决算标志 | `decided_at_gen = attempt_gen`，与 `SETTLED` 跃迁同一提交点写入 | 收敛 |
| `stop_override` | 已受理的停止请求事实；不改 `cause` / 通知码 / 落点 | 停止请求受理时 |

## 2.1 后续裁定（已并入矩阵，不改代码）

- **禁止启动失败自动重启**：`EXEC_FAILED` / `START_FAILED` / `START_TIMEOUT` 与"从未进过 `RUNNING` 的退出"一律不进 `WAIT_RESTART`，重启预算只覆盖进入 `RUNNING` 之后的运行期故障（`STATE-MATRIX.md` 注 A 的裁定段）。M1 代码本来就按 `FAILED.md` 2.4 实现，本次只统一文档。
- **人工接管只写约束不实现**：见 `docs/TAKEOVER.md`（残留归旧 `attempt`、旧 `attempt` 未 `is_settled()` 不许新实例、重启默认禁止且 `reset --force` 一律拒绝、代际隔离 ≠ 资源隔离）。

## 3. 冻结的状态转换矩阵

以 `docs/STATE-MATRIX.md` 为唯一矩阵。`STARTING` / `STOPPING` / `FAILED` 三个异步交错区已补四条竞争场景，本轮不再新增格子。

## 4. 实现顺序（每步独立可测，前一步不通过不进下一步）

1. **M1 五态核心**：状态枚举、状态转换、字段模型、`is_settled()`。**不接真实进程、不接 PID 1、不接完整依赖系统**，事件由测试脚本确定性地驱动。
2. **M2 失败生命周期**：`FAILED` 进入三步顺序、`TERMINATING`/`SETTLED` 收敛、失败审计、`reset`。
3. **M3 依赖与通知**：三档通知码、去重（同轮一次）、依赖传播。
4. **M4 异步竞态**：`attempt_gen`、回调幂等、一次性决算、`pending_start` 与 `reset` 门槛交错。
5. **M5 集成验证**：矩阵全格测试、故障注入、长时间运行与资源泄漏检查。

## 5. 构建与标准（冻结：一套，不分叉）

- **一个标准：C23**（档位随编译器能力取 `c23` 或旧名 `c2x`；C18 兼容分支只保证"能编"，不当作验证过正式 C23）。全项目所有源文件、测试、公共头统一走 `-std=c23`；编译器只认旧名 `c2x` 时退用它（那是同一个语言版本的前身名，不是第二个标准）。**禁止逐目标 `c_std`、禁止 c18/c23 混编**——混编会把公共头逼成"两套语法都得满足"的交集，收益却只是我们目前没用到的语言特性。
- **C18 兼容宏保留**（`include/keel/c_compat.h`）：`STATIC_ASSERT` / `NULLPTR` / `NODISCARD` 三个，作用是让同一份源码在只有 C18 编译器的环境里也能编；**它不是第二套构建**，本仓库的构建里只有一套标准、一套旗标。
- **一条构建路径：meson**。换 libc 就换 `CC`（gcc / musl-gcc / alpine 的 `cc`），`meson.build` 一个字不改；不设独立的 musl 脚本、不设 `build-musl` 目录。
- **静态优先**：`-Dstatic_link=true` 让整套构建静态链接，并核对 `file` 输出含 `statically linked`。容器里的 PID 1 不该依赖宿主 libc 版本。
- **构建产物不进仓库**：`build*/` 一律忽略。曾把 `build-musl/` 里的三个可执行文件提交上去过，已从索引移除。

## 6. 零警告门槛

`scripts/build_strict.sh`：干净重建 + 统计 `warning:` 条数必须为 0 + 跑全部测试。旗标集合是 `-Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wcast-qual -Wwrite-strings -Wundef -Wdouble-promotion -Wformat=2 -Wvla -Wnull-dereference -Wconversion -Wsign-conversion`，配 `werror=true`，任何一条告警直接编译失败。CI 走同一脚本。

## 7. 判断标准（不是"能启动服务"）

失败后不谎报状态、不遗留失控资源、不被旧回调污染。
