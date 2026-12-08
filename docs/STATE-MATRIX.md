# STATE-MATRIX.md — 转换矩阵与强制测试

本文是 [`STATE.md`](STATE.md) 第 8 节的展开：17 类事件 × 5 个状态的完整转换规范，以及由它导出的强制测试。**语义权威仍在 `STATE.md`**，两者冲突时以 `STATE.md` 为准。


## 1. 前置：引用操作不是状态事件

`START_REQ` / `STOP_REQ` 到达时**先做引用增减**，再由 `desired_state` 公式决定是否要转换：

```
refs 变化  →  desired_state  = STARTED 且当前不是 STARTING/RUNNING  →  需要启动转换
refs 变化  →  desired_state  = STOPPED 且当前不是 STOPPED/STOPPING  →  需要停止转换
refs 变化  →  desired_state 与当前一致        →  无状态转换，仅审计
```

**这条必须写在前言里**，否则矩阵会和引用计数模型互相矛盾：矩阵里的"接受/拒绝"指的是**状态转换**是否发生，不是引用是否变化。

## 2. 事件清单

`START_REQ`（来源 manual / dependency / socket / timer / internal）、`STOP_REQ`（manual / internal / part-of / dependency-lost / closing）、`DEPS_READY`、`DEPS_FAILED`、`EXEC_STARTED`、`EXEC_FAILED`、`READY`、`PROC_EXIT_OK`、`PROC_EXIT_FAIL`、`START_TIMEOUT`、`RESTART_DELAY_ELAPSED`、`PROCS_GONE`、`STOP_TIMEOUT`、`RESET`、`CONFIG_RELOAD`、`CLOSING`、`DEVICE_UP`、`DEVICE_DOWN`。

**`PROCS_GONE` 的两个产生者（重要）**：这个事件不是"cgroup 空了"，而是"**该单元名下已无任何存活进程**"。它由两条路径产生——

| 场景 | 产生方式 |
|---|---|
| 启用 cgroup | cgroup 的 `cgroup.events` 报 `populated 0` |
| **未启用 cgroup** | 管理器把该单元名下最后一个被跟踪进程 `waitpid` 收割干净（含子孙经 subreaper 收尸），进程集合归空 |

所以 `PROCS_GONE` 是**语义事件**，cgroup 只是它的一种实现来源。没有 cgroup 的环境（容器内、精简系统）照样能落终态，绝不允许出现"没 cgroup 就永远停不下来"。

`R` = 拒绝状态转换，**零副作用**（不改 state / reason / 时间 / 证据），只记一条拒绝审计（含来源、`attempt_gen`、拒绝原因）。

## 3. 矩阵

| 事件 | STOPPED | STARTING | RUNNING | STOPPING | FAILED |
|---|---|---|---|---|---|
| `START_REQ` | →`STARTING(WAIT_DEPS)`，`attempt_gen++` | 无转换（幂等，审计） | 无转换（幂等） | 记 `pending_start`，停干净再起 | →`STARTING`，`attempt_gen++`（timer 来源见注 D） |
| `STOP_REQ` | R（引用照减，`sum>0` 时审计 "still referenced"） | 见注 H | 见注 H | 无转换（幂等） | R（引用照减） |
| `DEPS_READY` | R | 无主状态变化，`phase→EXEC`/`WAIT_CONSOLE` | R | R | R |
| `DEPS_FAILED` | R | 无进程→`STOPPED(DEPENDENCY_LOST)`；有进程→`STOPPING(DEPENDENCY_LOST)` | →`STOPPING(DEPENDENCY_LOST)` | 无转换 | R |
| `EXEC_STARTED` | R | `phase→WAIT_READY`（非就绪型直接 `RUNNING`） | R | R | R |
| `EXEC_FAILED` | R | →`FAILED(EXEC_FAILED)` | R | R | R |
| `READY` | R | →`RUNNING`，`milestone=true` | 无转换 | R | R |
| `PROC_EXIT_OK` | R | 注 A | 注 B | 注 C | R |
| `PROC_EXIT_FAIL` | R | 注 A | 注 B | 注 C | R |
| `START_TIMEOUT` | R | 无进程→`FAILED(START_TIMEOUT)`；有进程→`STOPPING` | R | R | R |
| `RESTART_DELAY_ELAPSED` | R | `phase→WAIT_DEPS`，`attempt_gen++` | R | R | R |
| `PROCS_GONE` | R | R | R | 注 E | R |
| `STOP_TIMEOUT` | R | R | R | **不落终态**：记 `stop_timed_out=true`；进程仍在→置 `quarantined`；进程已空→等 `PROCS_GONE` | R |
| `RESET` | R | R | R | 注 F | →`STOPPED(CLEARED)` |
| `CONFIG_RELOAD` | 无状态变化，`config_gen++`、`milestone=0` | 无状态变化（重载只更新配置） | 置 `reload_pending` | 无状态变化 | 无状态变化 |
| `CLOSING` | 无状态变化 | 无进程→`STOPPED(MANAGER_SHUTDOWN)`；有进程→`STOPPING` | →`STOPPING(MANAGER_SHUTDOWN)` | 无转换 | 无转换（如实保留失败态） |
| `DEVICE_UP` | 设备单元→`RUNNING`，`milestone=true`；其它 R | 重新评估依赖 | R | R | R |
| `DEVICE_DOWN` | 设备单元→`STOPPED`；其它 R | 按 `DEPS_FAILED` 处理 | →`STOPPING(DEPENDENCY_LOST)` | R | R |

## 4. 注解（每个注都是一条契约）

**注 A：`STARTING` 期间进程退出**（启动中半路死掉）。有重启余量 → `phase=WAIT_RESTART`，主状态仍 `STARTING`；耗尽 → 无残留进程则直接 `FAILED(RESTART_EXHAUSTED)`，有残留则 `STOPPING` 后落 `FAILED`。`last_exit_status` 照 4.8 更新。

**注 B：`RUNNING` 期间进程退出**。`process` 型正常退出 0 且非长驻 → 有重启余量则 `STARTING(WAIT_RESTART)`，否则 `STOPPED(EXIT_SUCCESS)`；异常退出 → 有重启余量则 `STARTING(WAIT_RESTART)`，耗尽则 `STOPPING` 后 `FAILED(RESTART_EXHAUSTED)`。`oneshot` 成功退出 → 一律 `STOPPED(EXIT_SUCCESS)`（`remain-after-exit` 只影响 `satisfied`，不影响状态落点）。**`RUNNING → STARTING` 是允许的转换**，这是重启循环的正常形状。

**注 C：`STOPPING` 期间进程退出**。这只是停止过程中的中间事实，不产生终态；终态仍由 `PROCS_GONE`（注 E）判定。

**注 D：`FAILED` 收到 `START_REQ` 的来源区分**。manual / dependency / socket / internal 一律允许；timer 默认 R，除非 `timer-restart-failed = true`。多个不同来源同时到达（同一轮内）：**第一条触发转换，其余只加引用**，每条来源都进审计。

**注 E：`PROCS_GONE` 是 `STOPPING` 的唯一出口，且优先级必须定死**。四件事按顺序判，前一件成立就**不再看后一件**：

1. **`stop_timed_out == true`** → `FAILED(STOP_TIMEOUT)`，清除 `quarantined`；并且**`pending_start` 当场作废**——把它连同来源、时间写进 `pending_start_dropped` 并记一条审计，`keel-ctl` 明确提示"启动请求因停止超时被丢弃，如需运行请重新发起"。**超时优先于一切**：旧实例连清理都失败了，绝不允许在它还没消失时起新实例；但请求也**不许无声消失**，必须留下痕迹。
2. **`pending_start` 存在** → `STARTING`（`attempt_gen++`，`reason` 保留本次停止成因，因为它是历史）。此时**不看重启策略**——已经有外部请求要它跑。
3. **无 `pending_start`，但重启策略判定要重启** → `STARTING(WAIT_RESTART)`（`attempt_gen++`）。
4. **都不成立** → 按本次停止成因落 `STOPPED` 或 `FAILED`。

**`pending_start` 与重启策略不会同时有意义**，前提互斥：前者要求"refs 归零后又被新请求拉起"，后者要求"refs 归零且没人要它"。实现上必须断言——同时为真是引用记账错了。

**注 F：`quarantined` 状况下的 `RESET`**。`reset --force` 只清 `MANUAL` 引用、重启计数、`last_failure`，**状态保持 `STOPPING (quarantined)` 不变**，审计记录"已清账，但仍处于隔离，需人工处理残留"。这是**部分生效**，不是"reset 成功"——因为残留进程还在，宣称它已恢复就是撒谎。

**注 H：`STOP_REQ` 在 `STARTING` / `RUNNING` 的处理 = 10.6 的规则表**。一句话概括：

- **有 `DEPENDENCY` 引用** → 拒绝转换（"仍被 N 个依赖者需要"），`--force` 才执行；
- **没有 `DEPENDENCY`** → 撤销该来源允许撤销的引用、置 `stop_override`、进 `STOPPING`（`STARTING` 阶段若进程尚未创建则直接落 `STOPPED(USER_STOP)`，见注 G）；
- 被 `refuse-manual-stop` 或 `closing` / `quarantined` 拦住的情形按 10.6 表格，一律 R。

**判据不是 `sum(refs)`，而是"有没有 `DEPENDENCY`"**——因为 `ACTIVATION` 是可被用户意志否决的，`DEPENDENCY` 不是。

**注 G：`STARTING` 收到 `STOP_REQ` 且 `desired_state` 确实转为 `STOPPED`**。此时才看有没有进程：`exec` 未成功 → 取消启动，落 `STOPPED(USER_STOP)`，不发任何信号；`exec` 已成功 → 走 `STOPPING`。**反过来，若 `desired_state` 仍为 `STARTED`（还有依赖者或别的引用），一律拒绝转换——启动必须继续。** 这条是上一版漏掉的错：只减 `MANUAL` 引用不管剩余引用，会让"被别的服务依赖、正在启动的服务"因为用户按了一下 stop 就被掐死。

## 5. 竞争场景的定论

| 场景 | 定论 |
|---|---|
| `STOPPING` 时收到新 `START` | **不中断停止**，记 `pending_start`，停干净后自动进 `STARTING`。绝不在半清理状态起第二个实例 |
| `STARTING` 时收到 `STOP` | **先重算 `desired_state`**：仍有别的引用（`sum>0`）→ 拒绝，启动照常继续；确实转为 `STOPPED` → `exec` 未成功则取消启动落 `STOPPED(USER_STOP)`、已成功则走 `STOPPING`。不做"不可中断启动"那套 |
| `FAILED` 时收到多个不同来源的启动 | 第一条触发 `STARTING`，其余只记引用与审计；来源不合并、不投票 |
| `quarantined` 时收到 `reset` | 部分生效（注 F），状态不变 |
| `closing` 时收到内部请求 | **一律 R**。`closing` 期间 refs 只减不增 |
| socket 激活的常驻服务，用户 `stop` | **能停**：清 `socket_refs`、置 `stop_override`（10.6）。不许被自己的激活引用按住 |
| 用户 `stop` 之后又来新连接 | `stop_override` 清除，引用重新计入，服务被重新拉起——"停得掉"与"叫得醒"必须同时成立 |
| 被依赖者仍需要的服务，用户 `stop` | **拒绝**（提示仍被谁需要），`--force` 才执行；这与"激活被否决"是两件不同的事 |
| 依赖失效与进程正常退出几乎同时到达 | **退出事件优先**（它是硬事实），由它决定本轮 reason 与重启决策；依赖失效随后**抑制重启**（"不重启"覆盖"重启"），终态只落一次 |

## 6. 由本矩阵直接导出的强制测试项

矩阵里每一格都必须有对应测试；下面这些格**因为容易被漏掉、漏掉就是真事故**，单独列为必测：

| 测试 | 必须观察到什么 |
|---|---|
| 无 cgroup 环境下正常停止 | `PROCS_GONE` 由收尸产生，单元能落 `STOPPED`；不许出现永久 `STOPPING` |
| 两个 socket 都触发，先结束其中一个 | 剩余那份 `socket_ref` 必须保留，服务**不许**因此被停 |
| 同一个 socket 连续多个连接 | 只保持一份引用，不累加，因此不会被"锁死" |
| 某个 socket 的请求被拒绝 | 只清它自己那份，绝不释放另一个 socket 的引用 |
| timer 触发后服务到达 `RUNNING` | **不许**出现"启动完成即被停"的抖动（10.3 的核心断言） |
| socket 激活的常驻服务 `RUNNING` 时 `stop` | 必须真的停下（10.6），不许因 `socket_refs` 非空而拒绝 |
| 上述服务停下后再来一次连接 | 重新拉起，且 `stop_override` 已清除 |
| 停止超时且 `pending_start` 存在 | 落 `FAILED(STOP_TIMEOUT)`，`pending_start_dropped` 有记录、审计可见，请求不许无声消失 |
| `STARTING` + 别的服务依赖它 + 用户 `stop` | 状态不转换，启动继续走完（注 G 的反向分支） |
| `STOPPING` 中收到 `START` | `pending_start` 置位，落 `PROCS_GONE` 后自动进 `STARTING`，中间不出现两个实例 |
| 停止与重启竞争：崩溃重启延时未到时用户 `stop` | 取消重启等待，落 `STOPPED(USER_STOP)`，不产生幽灵重启 |
| 首次启动就 exec 失败 | `has_exit_status = false`、`last_exit_status` 为空，`last_exec_error` 有 errno |
| `quarantined` 下 `reset --force` | 状态仍为 `STOPPING (quarantined)`，审计写明"部分生效" |

---
