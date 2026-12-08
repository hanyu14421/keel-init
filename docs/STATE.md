# STATE.md — 单元状态模型

本文定义 `keel-init` 里"一个单元处于什么状态"的全部语义。它回答四个问题：

1. 状态有哪些，每个状态的**判定条件**是什么；
2. 状态怎么变，谁有权让它变；
3. 进入状态时留下什么证据，证据**什么时候被覆盖**；
4. 依赖者怎么判断一个单元"够不够用"。

**本文是主状态与核心不变量的权威；`FAILED` 的完整生命周期以 [`FAILED.md`](FAILED.md) 为准，两者不许各自定义一遍。** `transition.c` 之外任何代码、任何请求处理、任何激活源、任何 ctl 命令，**都不许直接写 `state`**。

本文不出现"job"这个概念：所有外部意图统一称为**请求（request）**，所有异步通知统一称为**事件（event）**，两者都只能通过 `transition` 入口生效。

---

## 1. 主状态：五个存储态，`FAILED` 就是其中之一

```
存储态（transition.c 只写这五个）:  STOPPED   STARTING   RUNNING   STOPPING   FAILED
FAILED 的子阶段（仅审计）:           TERMINATING → SETTLED
```

**这是一次明确的改判，理由要留在纸面上。** 此前 `FAILED` 是 `STOPPED ∧ reason ∈ 失败集` 的派生视图，当时的判据是"当 FAILED 与 STOPPED 行为真正不同的格子从 1 格涨到 4–5 格就该翻回存储态"。M1 之后这个数够了：

| 行为 | `STOPPED` | `FAILED` |
|---|---|---|
| 依赖者何时失效 | 本来就停了 | **进入即刻**，不等清理 |
| 能不能带残留进程 | 不能（定义上干净） | **能**（`TERMINATING`） |
| 清理失败时落哪 | 没有对应格 | 就是 `FAILED(TERMINATING)` |
| `reset` 的门槛 | 无 | 必须先 `is_settled()` |
| `--check` | `2` | `3`（settled）/ `5`（terminating） |

派生视图把这些差异压进一个谓词，代价是**状态不再回答"这个实例是不是已经完了"**——而这正是 M1 里最贵的那个 bug（主进程退出 ≠ 整组清空）。第五态把"服务失效"与"资源收干净"拆成两件事，两者各自可判定。

状态数到此封顶，**不许再扩**（"隔离"不再需要新状态，它现在就是 `FAILED(TERMINATING)`）：

| 想表达的东西 | 落到哪里 |
|---|---|
| 走到了哪一步 | 子阶段（第 3 节，只审计，不决策） |
| 为什么停 / 为什么坏 | `cause`（第 6 节，归落定记录组） |
| 依赖者此刻能不能用 | `satisfied`（5.2，**只由存储态与类型决定**） |
| 本轮收干净了没有 | `is_settled()`（4.1，由真实字段算出，不是第六个状态） |
| 依赖者历史上是否达成 | `milestone_reached`（5.3） |
| 谁在要求它运行 | `refs`（第 10 节） |

**`FAILED` 不是"更严重的 `STOPPED`"**：它有独立的进入条件（异常结束）、独立的出门条件（先 settled 再外部请求）和独立的可用性（一进即 false）。

---

## 2. 每个状态的定义

| 状态 | 含义 | 判定条件 |
|---|---|---|
| `STOPPED` | 停稳了，且干净 | `is_settled()` 且本轮没有失败判定 |
| `STARTING` | 正在从静止走向可服务 | 有合法启动意图，处于等依赖 / 等控制台 / 重启延时 / exec / 等就绪 之一 |
| `RUNNING` | 已可服务 | 启动完成且未中断。**"进程活着"不等于 `RUNNING`**：就绪型服务以就绪信号为准；`accept=yes` 父服务本身永不报 `RUNNING` |
| `STOPPING` | 正在正常停止 | 已下停止意图，正在发信号 / 杀进程组 / 排空 |
| `FAILED` | 服务已失效，可能仍在收尾 | 启动失败、运行中败退或停止失败，且无合法自动重启路径。子阶段 `TERMINATING`（还可能带残留）/ `SETTLED`（本轮已收干净） |

**每个状态的操作语义**（这张表是矩阵的摘要，冲突时以矩阵为准）：

| 状态 | `satisfied` | 依赖者通知 | 收到的启动请求 | 起新一轮的门槛 |
|---|---|---|---|---|
| `STOPPED` | false（`oneshot` 例外见 5.4） | 进入时点在 `satisfied` 已为 false，不再重复通知 | 受理，立即转 `STARTING` | 无 |
| `STARTING` | false | 无（尚未可用过） | 受理并排队 | 无 |
| `RUNNING` | true | 无 | 无转换 | — |
| `STOPPING` | **false**（进态即变） | **`satisfied` true→false 的这一刻**发一次通知（`PLANNED_STOP` / `DEPENDENCY_LOST` / `SELF_FAILURE`） | 受理并排队（`pending_start`） | 无 |
| `FAILED` | **false，即刻** | 同上，**`satisfied` 翻转即发、只发一次**，不因 `TERMINATING` 延后 | **受理并排队**（不改本轮清理目标，原则 24） | `is_settled()` ∧ 重启策略 ∧ 预算 |

**通知有三个互斥码**（`SELF_FAILURE` / `DEPENDENCY_LOST` / `PLANNED_STOP`，`FAILED.md` 4.5），与 `cause`、`clear_result`、最终状态**四个维度互相独立**（原则 30）。**触发点是 `satisfied` 由 true 变 false，不是"进入 `FAILED`"**，且同一轮只发一次。`RUNNING → STOPPING` 时它已经不再满足依赖条件，那一刻就要通知；否则"因依赖失效而停"的服务会一直不通知依赖者，直到落终态才补发，时机已经错了。

`STOPPED` 与 `FAILED` 都是**终态**（第 4 节）；`RUNNING` 是稳定态但不是终态。

**落点由两个独立维度决定**（唯一一处落点定义，不许在别处再写第二份）：

| 维度 | 字段 | 取值 |
|---|---|---|
| 为什么离开可用状态 | `terminal.cause` | 正常类：`EXIT_SUCCESS` / `USER_STOP` / `PART_OF_STOP` / `MANAGER_SHUTDOWN` / `DEPENDENCY_LOST`；自身失败类：`EXIT_FAILURE` / `SIGNAL` / `START_TIMEOUT` / `EXEC_FAILED` / `START_FAILED` / `RESTART_EXHAUSTED` |
| 这一轮收尾干不干净 | `terminal.clear_result` | `OK` / `TIMEOUT` / `FAILED` |

```
自身失败类 cause            → FAILED(TERMINATING)（不等清理）
正常类 cause（含 DEPENDENCY_LOST）→ STOPPING → clear_result: OK→STOPPED；TIMEOUT→FAILED(STOP_TIMEOUT)；FAILED→FAILED(STOP_FAILED)
本轮未创建任何进程          → 跳过 STOPPING：自身失败类→FAILED(*,SETTLED)；正常类→STOPPED
```

**`DEPENDENCY_LOST` 不属自身失败**（有意偏离 dinit：被别人拖停不是自己坏了，也不触发 `on-failure` 重启）。若把它直接写成 `FAILED`，就是把"为什么退出"编码成"怎么结束"——`FAILED.md` 2.1 明确禁止。

**`STOPPED` 的边界只看进程维度**：socket 仍 `LISTENING`、timer 仍 `ARMED` 完全允许——资源对象不属于单元生命周期（第 9 节）。

---

## 3. 子阶段：只许审计，不许决策

```
STARTING 侧  WAIT_DEPS   WAIT_CONSOLE   WAIT_RESTART   EXEC   WAIT_READY
STOPPING 侧  SIGTERM_SENT   SIGKILL_SENT   WAIT_PROCS_GONE
FAILED 侧    TERMINATING   SETTLED
```

三条铁律：

1. 子阶段**只在对应主状态内有效**；主状态一变，子阶段**强制清零**。
2. 决策看主状态，**严禁 `if (phase == ...)` 决定行为**。子阶段只进 `keel-ctl status` 输出与日志。
3. `WAIT_RESTART` 表示"重启延时计时中"，主状态仍是 `STARTING`。这条是刻意选的：**对外不报 `RUNNING`，也不报 `STOPPED`**——报 `RUNNING` 是我们批评 dinit 的那个漂移窗口，报 `STOPPED` 会让依赖者误以为任务结束。

---

## 4. 两个终态：`STOPPED` 干净，`FAILED` 不必干净

`RUNNING` 是**稳定态**但不是终态——它随时可被事件打断。**`FAILED` 的完整生命周期见 [`FAILED.md`](FAILED.md)；本节只保留与其它章节共用的不变量。**

**落点判定的实现边界见 [`LANDING.md`](LANDING.md)**：`start` / `stop` 只做动作、不写终态；`state` 与 `terminal.*` 各只有一个写入执行点。

### 4.1 四条不变量

1. **两个维度分开记**：`terminal.cause`（为什么离开可用状态）与 `terminal.clear_result`（这一轮收尾干不干净）。**不许把前者编码成后者**——`DEPENDENCY_LOST` 的落点第一跳是 `STOPPING`，只有清场失败或超时才进 `FAILED`。
2. **`is_settled()` 是唯一"本轮完了没有"的判据**：谓词、不缓存、不靠子阶段。

```
is_settled(u) ≜ 无存活进程 ∧ cgroup 空（若启用）∧ 无在途生命周期动作 ∧ 无延迟任务
```

3. **`STOPPED` 必须 `is_settled()`；`FAILED` 允许带残留**（`TERMINATING`），但必须能回答"收干净了没有"。
4. **进 `FAILED` 的三步顺序不许调换**：`state=FAILED` → `satisfied=false` → 通知硬依赖者（一次） → 开始/继续清理。**不许因为还在 `TERMINATING` 就延后通知**；子阶段只由 `is_settled()` 判定，**不由命令结果或超时事件替代**（`FAILED.md` 2.2）。

### 4.2 终态只由外部请求离开

| 来源 | `STOPPED` | `FAILED(TERMINATING)` | `FAILED(SETTLED)` |
|---|---|---|---|
| 手动 `start` / 硬依赖激活 / socket 到达 / 内部请求 | 能 | 受理并排队 | 能（兑现一次） |
| timer 到期 | 默认不能 | 默认不能 | 默认不能（同一开关） |
| `keel-ctl reset` | 无需 | **拒绝**（等 settled） | 能 → `STOPPED(CLEARED)` |

**排队不改目标（原则 24）**：`FAILED(TERMINATING)` / `STOPPING` 期间收到的启动请求只记 `refs` 与 `pending_start`，不许改写本轮期望态、不许取消或缩短终止与回收、不许提前起新实例。

**`reset` 受 `is_settled()` 约束（原则 25）**：只有 `FAILED(SETTLED)` 能清回 `STOPPED`；`FAILED(TERMINATING)` 一律拒绝。**`reset --force` 不许伪造 `STOPPED`**——残留资源的所有权转移、新旧实例隔离、是否允许重启这三条未定义，实现一律拒绝（见 `FAILED.md` 第 6 节）。

**`cause` 只在「离开可用状态」那一刻写一次**：进入 `STOPPING` 之后清理过程中出现的异常（主进程被信号杀、组内成员崩溃、补发 `SIGKILL`）只写 `last_exit_status` 与审计、只推进 `clear_result`，**不改写 `cause`**（细节见 `FAILED.md` 2.3）。

`reset` 是**唯一允许覆盖 `cause` 的动作**（4.5 的唯一例外），它**不清** `milestone_reached`、**不清** `last_exit_status`。

**新的启动请求可以直接开新一轮，无需先 `reset`**，但**不擦除上一轮失败证据**。

**timer 为什么默认不能拉起 `FAILED`**：timer 到期是按时钟发生的，等价于"自动重试"，而 `FAILED` 的含义恰恰是"自动重试已判定耗尽"。例外需显式开关：

```
timer-restart-failed = false      # 默认；true 才允许 timer 触发离开 FAILED
```

socket 与 timer 的区别正在这里：**socket 到达是外部真实需求，timer 到期只是时钟走动**。

### 4.3 明确禁止的两种"复活"

- **已判耗尽的自动重启流程不许偷偷续命**：进入 `FAILED` 后重启计数与退避冻结。
- **旧实例的事件不许作用在新实例上**：见 4.6。

### 4.4 超时只决定"等不等"，不决定"完没完"

`SIGKILL` 之后等排空（有 cgroup 以 `populated 0` 为准，无 cgroup 以收尸到集合为空为准）必须有兜底超时（`stop-timeout`，默认 10s）。超时只记 `stop_timed_out = true`（写审计），**不做状态转换**；继续等 `PROCS_GONE`。

收尾结果与落点：

| 情形 | `clear_result` | 落点 |
|---|---|---|
| 排空、未超时、`cause` 正常类 | `OK` | `STOPPED` |
| 排空、已超时 | `TIMEOUT` | `FAILED(STOP_TIMEOUT, SETTLED)` |
| `SIGKILL` 后仍空不掉 | `FAILED` | `FAILED(STOP_FAILED, TERMINATING)` |
| `cause` 自身失败类（进程已死） | — | 直接 `FAILED(*, TERMINATING)`（见 `FAILED.md` 2.1） |

**这就是原来 `quarantined` 标签的正式落点**：真状态 + 真子阶段，不再挂在 `STOPPING` 上。停止尝试**不再自动重试**。离开 `FAILED(TERMINATING)` 只有两条路：残留自己消失（先推 `SETTLED`，再兑现排队请求或 `reset`）、或人工处理（语义未定义，见 `FAILED.md` 第 6 节）。

**这条的意义**：状态机可以因为极端故障"走不完"，但它**不许说谎**。

### 4.5 终态里 `cause` 不被覆盖，时间戳只记一次

- `last_transition_time` 在**主状态实际变化时写一次**。"进入终态"本身是一次状态变化，当然会写——这里不矛盾。
- 进入终态**之后**，收到同向或无关事件：不刷新时间戳、不改 `cause`、不改 `clear_result`、不重复写审计、不改 `last_exit_status`。

否则 `FAILED(EXIT_FAILURE)` 之后来一条 `USER_STOP`，真实失败原因当场被洗掉。

### 4.6 三类代际，各校验各的

一个笼统的 `generation` 是错的：它会把"资源跨实例存活"和"实例与进程绑定"混成一件事。

| 代际 | 何时递增 | 校验哪些事件 |
|---|---|---|
| `attempt_gen` | **每个启动尝试 epoch 分配时递增**：首次合法启动进入 `STARTING(WAIT_DEPS)` 时递增；旧尝试完成清理、决定自动重启并进入 `STARTING(WAIT_RESTART)` 时递增，为下一轮预留新代际。`WAIT_RESTART` 到期只推进阶段，不再递增。这样旧尝试的迟到退出/超时/就绪事件在退避期间也会因代际不符而被丢弃 | 进程退出、就绪通知、启动超时、停止超时——属于对应 epoch 的事件 |
| `resource_gen` | 每次资源对象**重新 bind / 重新 arm** | 连接到达、定时到期、bind 结果——属于资源对象自身的一切 |
| `config_gen` | 每次配置重载 | 配置回调、重载过程中产生的延迟动作 |

**关键点：socket 在服务 `FAILED` 后仍保持监听，它属于单元级资源，生命周期跨越服务实例。** 连接事件只校验 `resource_gen`，**不校验 `attempt_gen`**。否则服务失败一次、尝试代际加一，之后所有新连接都被当旧事件丢掉。

**`attempt_gen` 是启动尝试 epoch，不是进程实例代际，也不是从首次启动到最终终态的整个生命周期代际。** 首次合法启动进入 `STARTING(WAIT_DEPS)` 时分配新 epoch 并递增；旧尝试清理完成、决定自动重启时，在进入 `STARTING(WAIT_RESTART)` 的同一转换中分配下一 epoch 并递增，以立即使旧尝试的迟到事件失效；`RESTART_DELAY_ELAPSED` 只结束退避，不再递增。这样 `WAIT_RESTART` 虽未开始创建进程，已经持有下一次尝试的 epoch。若 `WAIT_DEPS` 阶段被 `DEPS_FAILED` 取消，该 epoch 也已分配，属于它的迟到事件必须被丢弃。

**`PROCS_GONE` 也必须带代际，并且必须过一道 `had_procs` 门禁**。这条容易漏，漏了就出两种反方向的错：

1. **旧实例的重复通知迟到**：旧实例 `PROCS_GONE` 已经处理完、`pending_start` 已把单元推进到 `STARTING(attempt N+1)`，此时又到一条旧实例的收尸通知——它属于 `attempt N`，**代际不符即丢弃**。
2. **cgroup 的 `populated 0` 与新一轮创建竞争**：新一轮 `STARTING` 刚开、进程还没 fork，cgroup 本来就是空的，这时迟到的 `populated 0` 通知会被误读成"这一轮也结束了"，把刚起的启动直接掐断。

所以给每一轮尝试配一个 `had_procs` 布尔：**只有本轮至少成功创建过一个被跟踪进程之后，`PROCS_GONE` 才允许生成**。因此：

- `PROCS_GONE` 只由两条路径产生（有 cgroup 的 `populated 0` 下降沿、或无 cgroup 的收尸到集合为空），且**两者都必须过 `had_procs == true`**；
- `PROCS_GONE` 携带 `attempt_gen`，与当前代际不符一律丢弃；
- 网络/时序上"空集合"不等于"进程消失"——**从没来过 ≠ 走光了**，这两件事在实现里必须是两个判断。

### 4.7 管理器关闭：不可再激活，但也不许虚报干净

`closing` **不是一份运行引用**，它是**全局生命周期约束**（见 10.1 公式）。关闭序列**不靠给单元加 `INTERNAL` 引用**来阻止回收——那样会让 `desired_state` 反而变成 `STARTED`，与"关闭要停掉一切"直接矛盾。

置位之后：timer 触发、socket 触发、手动 start、自动 restart **一律拒绝**；`refs` 只减不增。

| 情况 | 处理 |
|---|---|
| 单元在超时内干净停止 | 落 `STOPPED`，`cause = MANAGER_SHUTDOWN` |
| 单元清理不下去（4.4） | 停在 `FAILED(TERMINATING)`，**如实记录**，关机流程继续 |

**管理器不得声称「所有单元已干净停止」。** 存在 `FAILED(TERMINATING)` 单元时，日志与退出码必须体现「关机带着未清理单元完成」；它们的 `pending_start` 一律撤销，不再兑现。

### 4.8 失败证据的覆盖：`last_exit_status` 不许被不存在的退出码污染

| 终结方式 | `cause` | `clear_result` | `last_exit_status` | `last_exec_error` |
|---|---|---|---|---|
| 进程正常退出 | `EXIT_SUCCESS` | `OK`（组内仍有残留则按 4.4 实测） | 更新为退出码 | 不变 |
| 进程非 0 退出 | `EXIT_FAILURE` | 同上 | 更新为退出码 | 不变 |
| 进程被信号杀死 | `SIGNAL` | 同上 | 更新为信号号 | 不变 |
| **exec 失败（从未创建进程）** | `EXEC_FAILED` | `OK`（没有进程可清） | **不变，保留上一轮真实证据** | 记录 exec 的 errno |
| 启动超时（本轮从未创建主进程） | `START_TIMEOUT` | `OK` | **不变** | 不变 |
| 启动超时（主进程已创建，清理后退出） | `START_TIMEOUT` | 按清理实测（`OK`/`TIMEOUT`/`FAILED`） | 更新为主进程真实 wait 状态 | 不变 |
| 停止超时 | **不改写** `cause`，保持进 `STOPPING` 时的值；落 `FAILED(STOP_TIMEOUT)` | `TIMEOUT` | 若主进程此前尚未退出、且之后被收割，则更新为其真实 wait 状态；否则不变 | 不变 |
| 停止失败 | **不改写** `cause`；落 `FAILED(STOP_FAILED)` | `FAILED` | 同上规则 | 不变 |
| reset | `CLEARED` | `OK` | **不变**（证据保留） | 不变 |

**这张表的第三列与第二列互不覆盖**：`cause` 回答"为什么离开可用状态"，`clear_result` 回答"这一轮资源有没有收干净"，两者只在 `reset` 与"停止超时/停止失败"这两行相邻出现，其余行各自独立。

**核心一条：`last_exit_status` 只记录该单元主服务进程（main process）的真实 wait 状态，不记录任意子进程或 cgroup 成员的退出状态。** 只有管理器实际收割到主进程退出时才更新；主进程退出结果与最终终止原因可以不同。例如 READY 超时后管理器向主进程发出 SIGKILL，最终 wait 状态应写入 `last_exit_status`，但本轮 `cause` 仍是 `START_TIMEOUT`（清理动作只影响 `clear_result`，不改成因）；不能把清理动作造成的信号退出误记成独立的 `SIGNAL` 故障。若主进程此前已经退出，后续清理子进程不得覆盖它的退出证据。exec 从未成功、没有主进程退出时，退出证据保持不变，exec 错误另立 `last_exec_error`。

**`last_exit_status` 允许"空"**，并且必须有一个 `has_exit_status` 布尔与之配对。原因很实在：首次启动就 exec 失败时，这个单元**从未有过退出码**——此时 `last_exit_status = 0` 会被读成"正常退出"。用一个显式的 `has_exit_status = false` 表示"从未有过真实退出"，比给它填 0 或填 -1 都诚实。

于是"失败必须可追溯"这条要按**证据类型**分别要求，而不是一律要求退出码（见 12 条原则第 18 条）。

历史失败由 `last_failure` 单独承载；`cause` / `clear_result` / `last_exit_status` 的覆盖时机是"新一轮走到**新的终态**时"。

**`last_failure` 不许被新一轮启动抹掉**：`START_REQ` 受理、`attempt_gen++`、进入 `STARTING`、重启退避到期，**都不清 `last_failure`**。它只能在本轮也走到终态、确实产出新的失败快照时被替换，且替换前必须先把旧快照写进审计（一条 `previous_failure` 记录）。否则 `FAILED(SETTLED)` 虽保住了失败语义，后续启动却把失败证据洗掉，`--check` 与事后追查都会失去依据。

---

## 5. `satisfied` 与 `milestone_reached`

### 5.1 为什么必须分开

依赖者问两个不同的问题：**"我现在能用它吗？"**（`satisfied`）与**"它曾经达成过吗？"**（`milestone_reached`）。

两者不能互相推导：`remain-after-exit = true` 的 oneshot 跑完停在 `STOPPED`，历史上达成、当前仍可用；被 `process` 服务被用户手动停掉，同样 `STOPPED`，当前不可用；被 `reset` 之后再次 `STOPPED` 的 oneshot，状态与 `cause` 都看不出"它当年成功跑过"——**只靠 `(state, cause)` 推历史，必然推错**。

### 5.2 `satisfied`：当前可用性，派生只读

**定义**：此刻该单元能否**持续**为依赖者提供其承诺的服务。**不承载任何历史**。

派生量，完整输入是四项——**少一项就会有两个"状态相同、配置相同、`cause` 相同"的单元得出不同的 `satisfied`**：

```
satisfied = f(state, type_config, cause, closing)       # 只看存储态、类型与成因，不看标签也不看子阶段
```

重算触发点（少一个都会让值过期）：

1. 主状态**实际变化**时；
2. 进入 `FAILED` 时（**立刻算成 false**，不等清理）；
3. `closing` 置位时；
4. 配置重载提交时（`config_gen++` 那一次）。

**禁止任何代码直接写 `satisfied`**；也不允许任何路径"顺手改 state 但不重算"。

### 5.3 `milestone_reached`：历史达成事实

**定义**：该单元是否**曾经成功达到可服务状态**（`process` 曾达 `RUNNING`；`oneshot` 曾成功执行完毕）。一次置位、长期为真，只能由生命周期转换置位。

| 动作 | 是否清除 |
|---|---|
| `keel-ctl reset` | **不清**。reset 清失败状态，不清历史功绩 |
| 停止 / 失败 / 重启 | 不清 |
| 配置重载（`config_gen++`） | **清**。配置变了，"曾经达成"的对象已不是同一个单元 |
| 单元被移除 | 随单元消失 |

**配置重载的原子性要求**：清除 `milestone_reached` 必须与新配置生效**在同一个提交点完成**，不允许出现"里程碑已清、新配置还没生效"或反向的半更新窗口。实现上：新配置解析并校验通过后，在一次 `transition` 提交里同时递增 `config_gen`、清零 `milestone`、更新依赖集合；解析失败则整轮不生效、旧配置与旧里程碑保持不变。

### 5.4 规则表

| 单元类型 | 条件 | `satisfied` | `milestone_reached` |
|---|---|---|---|
| `process` | `RUNNING` | true | true |
| `process` | `STARTING` / `STOPPING` | false | 保持原值 |
| `process` | `STOPPED` / `FAILED` | false | 保持原值 |
| `oneshot`，`remain-after-exit = true` | `STOPPED` 且 `cause` 属成功类 | **true** | true |
| `oneshot`，`remain-after-exit = true` | `FAILED` 或 `cause` 属失败类 | false | 保持原值 |
| `oneshot`，`remain-after-exit = false` | `STOPPED`（跑过） | **false** | **true** |
| `internal` / target | 已达成目标状态 | true | true |
| 设备虚拟服务 | 设备存在 | true | true |
| 设备虚拟服务 | 设备不存在 | false | 保持原值 |
| 任意单元 | `FAILED`（含 `TERMINATING`） | **false** | 保持原值 |
| 任意单元 | `closing = true` 后 | false | 保持原值 |

### 5.5 两种依赖看不同的量

| 依赖键 | 判定依据 | 含义 |
|---|---|---|
| `depends-ms:` | `milestone_reached == true` | 历史上曾达成即可，之后停止无影响（与 dinit 一致） |
| `depends-on:` | `satisfied == true` | 此刻持续可用；失效 = 进入 `FAILED`，或 `STOPPED` 且不会重启 |

两个条件**不共用同一个函数返回值**。混在一起就会写出"oneshot 跑完被当成依赖失效"或"已退出的 oneshot 被当成长期可用"这两类相反的 bug。

**普通 `depends-on` 绝不能把已退出的 `remain-after-exit = false` oneshot 认作持续可用**——它在 5.4 里 `satisfied` 就是 `false`。

### 5.6 oneshot + `depends-on` 的误用

`remain-after-exit = false` 的 oneshot 被 `depends-on` 引用，意味着"每来一次启动就再跑一遍，跑完立刻算失效"。多数情况是配置错误（作者要的是 `depends-ms`）。`keel-check` 给 **warning，不给 error**。

---

## 6. 成因与收尾结果：`cause` 与 `clear_result`

原因是**两个字段**，不是一个大枚举：

| 字段 | 取值 |
|---|---|
| `terminal.cause`（为什么离开） | 成功 `EXIT_SUCCESS`；自身失败 `EXIT_FAILURE`、`SIGNAL`、`START_TIMEOUT`、`EXEC_FAILED`、`START_FAILED`、`RESTART_EXHAUSTED`；用户 `USER_STOP`、`CLEARED`（仅 `reset`）；依赖 `DEPENDENCY_LOST`（**不许伪装成自身崩溃**）；停止传播 `PART_OF_STOP`（**不许伪装成 `USER_STOP`**，见 10.7）；管理器 `MANAGER_SHUTDOWN`（不复用用户手动停止规则，见 10.8） |
| `terminal.clear_result`（收尾干不干净） | `OK` / `TIMEOUT` / `FAILED`。**`STOP_TIMEOUT`、`STOP_FAILED` 不再是 `cause`**：它们描述的是收尾结果，不是退出原因 |

`SELF_FAILURE_SET = { EXIT_FAILURE, SIGNAL, START_TIMEOUT, EXEC_FAILED, START_FAILED, RESTART_EXHAUSTED }`，**只在 `landing.c` 定义一份**；`STOP_TIMEOUT` / `STOP_FAILED` 由 `clear_result` 表达，不混进原因。

**成功退出码集合不得掩盖原始信号**：即使 `success-exit-status` 允许了某个码，`last_exit_status` 仍保留原始值。

---

## 7. 每个单元维护的字段

字段分**两组**，界线是"它描述过程，还是描述这一轮的结论"：

- **过程组**：任何状态下都可能变，描述"现在在干什么"；
- **终态记录组**：只由落点（[`LANDING.md`](LANDING.md) 第 4 节）一处写入，之后只读，直到下一轮启动把它当历史带走。**`cause` 与 `clear_result` 在这一组里：前者回答「为什么走」，后者回答「收干净没有」；「是不是 FAILED」由状态本身回答。**

```c
struct unit {
    /* 过程组：随主状态变化 */
    ...
    /* 终态记录组：唯一写者是 landing */
    struct { cause_t cause;               /* 为什么离开可用状态 */
             clear_result_t clear_result; /* OK / TIMEOUT / FAILED */
             int last_exit_status; bool has_exit_status;
             int last_exec_error; fail_snapshot_t last_failure; } terminal;
};
```

**为什么把它们从状态里摘出来**：dinit 把这批事实随手写在"正在进行的动作"里，于是"为什么结束"由"谁在收尾"决定。改成穷尽往外搬之后，这批字段的用途只剩两种——展示"上回怎么停的"、给依赖者算 `satisfied`（"是不是失败"不再由它算，状态自己回答）——写作入口也只剩一个（唯一的例外见下面映射表的"停止超时"一行，它天生是过程事实）：

| dinit 里散在状态/动作里的东西 | 在我们这儿归终态 | 依据 |
|---|---|---|
| "要不要重启"的判据（`stopped()` 一个表达式、`do_stop()` 一段 if 链，两份） | 落点判决第 4 行**一处** | `LANDING.md` 第 6 节 |
| 本轮结束成因 `stop_reason`（`stopped` / `failed_to_start` / `do_stop` 各写一次） | `terminal.cause`，由结束事件类型定，**不许调用方传入** | `LANDING.md` 4.3 |
| 退出证据（dinit 在 child watcher 里随手写） | `terminal.last_exit_status` / `has_exit_status` | 4.8 |
| 停止超时（dinit 只作为 `TIMEDOUT` 一种 reason） | **不进终态**：超时事实留在过程组（`stop_timed_out`），把 `clear_result` 写成 `TIMEOUT`（落点即 `FAILED(STOP_TIMEOUT)`）；超时发生在 `STOPPING` 里、落点前就要读它 | 4.4 |
| 上一轮失败快照 | `terminal.last_failure` | 第 6 节 |
| "只由外部请求离开"的出门规则 | 终态自己的规则，各态里不重复写 | 4.2 |

**唯一不搬的一项：`WAIT_RESTART`（等重启退避）仍留在 `STARTING` 子阶段。** dinit 把它放在 `STARTING` 里（`baseproc-service.cc:326 restart_ps_process()` 装机 `process_timer`），但退避期间它已经 `started()` 对外报 `STARTED`——依赖者以为服务活着。我们不学这个漂移：退避期间报 `STARTING` 且 `satisfied=false`，依赖者照旧等。

| 字段 | 性质 | 谁能写 |
|---|---|---|
| `state` | 主状态（五个存储态之一） | 只有 `transition.c` |
| `phase` | 子阶段，审计用 | 只有 `transition.c` |
| `terminal.cause` | 离开可用状态的原因 | 只有 landing；`reset` 是唯一例外（写 `CLEARED`） |
| `terminal.clear_result` | 本轮收尾结果 `OK/TIMEOUT/FAILED` | 只有 landing |
| `satisfied` | 当前可用性，派生只读 | 无人可写，转换后重算 |
| `milestone_reached` | 历史达成事实 | 转换置位；仅配置重载清零 |
| `failed_sub` | `TERMINATING` / `SETTLED`，**子阶段**，只做展示与 `--check`，不作任何决策输入 | 只有 `transition.c` |
| `attempt_gen` | 启动尝试 epoch | 只在真正开新一轮实例时递增（进 `WAIT_DEPS`，或进 `WAIT_RESTART`）；收请求、超时、`SETTLED` 都不递增 |
| `resource_gen` | 资源代数 | 资源重开/重整时递增 |
| `config_gen` | 配置代数 | 重载递增 |
| `terminal.last_exit_status` | 原始退出证据 | 仅真实进程结束、且落终态时写（4.8） |
| `terminal.has_exit_status` | 是否存在真实退出证据 | 与 `last_exit_status` 同写 |
| `terminal.last_exec_error` | exec 系统调用错误 | 仅 exec 失败并落终态时写 |
| `last_transition_time` | 时间戳 | 仅主状态切换时写 |
| `terminal.last_failure` | 上一轮失败快照 | 落 `FAILED` 时写 |
| `reload_pending` | 有配置变更待生效 | 重载时置位 |
| `stop_timed_out` | 本轮停止已超时（**过程组**：超时发生在 `STOPPING`，落点要读它，所以它不是落点写的） | 停止超时路径置位；新尝试清零 |
| `stop_override` | 本轮**已受理**的停止请求事实（只存档，不改 `cause` / 通知码 / 落点，见 `FAILED.md` 2.4） | `stop` 被受理时置位；新外部需求清除（10.6） |
| `pin_start` | 钉在运行态（dinit `pinned_started`）：期望态为 `STOPPED` 也拒绝停止 | `start --pin` 置位；只有 `unpin` 与关机时清除 |
| `pin_stop` | **派生**：`user_pin_stop \|\| part_of_pins ≠ ∅`。钉在停止态（dinit `pinned_stopped`）：期望态为 `STARTED` 也拒绝启动 | 无人直接写，由下面两行算出 |
| `user_pin_stop` | 用户 `stop --pin` 置的那一份 | `stop --pin` 置位；`unpin` / `start --unpin` / 关机清除 |
| `part_of_pins` | **集合**：哪些父级正在钉我，每个父一份，多父级叠加（`P1`、`P2` 各一份） | 父级 `PART_OF_STOP` 时加入；该父被受理 `START_REQ` 时只移除它自己那份；`unpin` / 关机清空 |
| `dept_pin_start` | 派生：任一硬依赖者 `pin_start` 时我被动钉住，沿 `depends-on` 传递 | 无人直接写，由依赖图重算（dinit `dept_pinned_started`） |
| `pending_start` | 停止期间已受理、待兑现的启动意图 | `STOPPING` 收到 `START_REQ` 时置位；`PROCS_GONE` 处理完毕清除 |
| `had_procs` | 本轮是否创建过进程 | 每次尝试起点清零，创建首个进程时置位 |
| `desired_state` | 意图 | 由公式推出，**不许直接写** |
| `refs` | 四来源引用 | 只有引用增减接口 |

---

## 8. 转换矩阵

已拆分为独立文件，见 [`STATE-MATRIX.md`](STATE-MATRIX.md)；`FAILED` 的细节见 [`FAILED.md`](FAILED.md)。主状态定义与核心不变量冲突时**以本文为准**，`FAILED` 内部细节冲突时**以 `FAILED.md` 为准**。

---

## 9. 资源对象生命周期（与主状态正交）

socket 与 timer 是**独立对象**，有自己的状态机与自己的代际：

```
socket: CLOSED → LISTENING → TRIGGERED → LISTENING
timer : DISARMED → ARMED → FIRED → ARMED
```

| 事件 | socket | timer |
|---|---|---|
| 服务 `STOPPED` | 保持 `LISTENING` | 保持 `ARMED` |
| 服务 `FAILED` | 保持 `LISTENING` | 保持 `ARMED` |
| 服务 `STARTING` | 保持 | 保持 |
| 服务进入 `RUNNING`（`accept=no`） | 移交 fd 后继续监听 | 保持 |
| 服务 `FAILED(TERMINATING)` | 保持 `LISTENING`，触发后排队不兑现 | 保持 `ARMED`，触发后排队不兑现 |

**"保持 `LISTENING`"要分清两件事**：内核层面的监听（`listen()` 的队列照旧存在）与管理器层面的接受激活。`FAILED(TERMINATING)` 时前者的目的是**不丢内核里已经排队的连接**，后者的规则是**请求只记账、不兑现**。真实行为：连接在内核 backlog 里排队，队列满了内核丢新的；管理器不 `accept()`，但把到达的激活记成 `pending_start`，等 `is_settled()` 后只兑现一次。

逐单元开关：

```
failed-listen = keep           # 默认 keep：不主动 close，保留内核队列
                   = close     # 主动关闭监听，彻底放弃该 socket
```

默认 `keep` 的理由是：隔离应只冻结"启动"，不该顺手破坏一个可能马上被人工恢复的资源；但必须写明 backlog 有上限，别让人以为"队列无限、连接一定不丢"。
| 配置卸载 / 管理器关闭 | `CLOSED`（`resource_gen++`） | `DISARMED`（`resource_gen++`） |

**资源的代际与服务的代际不是一回事**（4.6）。socket 跨服务实例存活，`resource_gen` 只在真正重新 bind 时变。

**bind 失败不自动重试**：只在 `keel-ctl reset`、配置重载、该服务收到新的合法启动请求时重试。否则 `EADDRINUSE` 会变成每秒一次的重试风暴。

资源只发事件（`SOCKET_CONNECTION` / `TIMER_EXPIRED`，带 `resource_gen`），**永不直接改 `desired_state`**。

---

## 10. 引用计数与自动停止

本节整体沿用 dinit 的模型（`service.h` 开头那张 2×4 表），只在三处做增补：把 `start_explicit` 扩展成带来源的引用、增加 `ACTIVATION` 这个 dinit 没有的持有来源、增加全局的 `closing`。**凡是 dinit 已有的机制，一律用它的名字和语义，不另造一套。**

### 10.1 两个状态维度：当前态 × 期望态（dinit 原样）

dinit 的 `service_record` 同时持有一个**当前态**和一个**期望态**，pin 只是让服务"暂时不理会期望态"：

| 当前 / 期望 | 含义 | 我们的对应 |
|---|---|---|
| `STOPPED / STOPPED` | 停着，且应该停 | `STOPPED` |
| `STOPPED / STARTED` | **停着但被钉住**，必须 `unpin` 才能启动 | `STOPPED` + `pin_stop` |
| `STARTING / STARTED` | 正在起 | `STARTING` |
| `STARTING / STOPPED` | 起完就停（启动被中断但仍要走完 exec 判定） | `STARTING` + `stop_override` |
| `STARTED / STARTED` | 跑着，且应该跑 | `RUNNING` |
| `STARTED / STOPPED` | **跑着但被钉住**，必须 `unpin` 才能停 | `RUNNING` + `pin_start` |
| `STOPPING / STOPPED` | 正在停 | `STOPPING` |
| `STOPPING / STARTED` | 停完会再起 | `STOPPING` + `pending_start` |

由此期望态仍是**派生**的（我们不学 dinit 把它做成可写的存字段，因为那会出现两个真源）：

```
desired_state = (closing || stop_override) ? STOPPED
              : (sum(refs) > 0 ? STARTED : STOPPED)

refs = { MANUAL, DEPENDENCY, ACTIVATION, INTERNAL }
ACTIVATION = (socket_refs ≠ ∅) || timer_ref
```

而 pin 与 `closing` **不进公式**，它们是**转换闸门**——只禁止离开当前状态，不改期望态：

| 闸门 | 对应 dinit | 行为 | 解除路径（唯一四类） |
|---|---|---|---|
| `closing` | 无（我们新增） | 期望态恒为 `STOPPED`，且拒绝一切启动 | 不解除，直到进程结束 |
| `stop_override` | `bring_down`（`stop(true)`） | 期望态强制 `STOPPED`，无视剩余 `refs` | 任何新外部需求（10.6） |
| `pin_stop` | `pinned_stopped` | 期望态可以是 `STARTED`，但**拒绝启动转换**；跨越 `STOPPED` 持续存在 | `unpin`、`start --unpin`、**每个父各自重启**（10.7）、关机强解 |
| `pin_start` | `pinned_started` | 期望态可以是 `STOPPED`，但**拒绝停止转换** | `unpin`、关机强解 |
| `dept_pin_start` | `dept_pinned_started` | 派生：任一硬依赖者 `pin_start` 时我被动 `pin_start`，沿 `depends-on` 传递 | 随那个依赖者 `unpin` 自动解除 |

**`pin` 与 `stop_override` 的根本区别**：`stop_override` 是"意思变了"（期望态被改写，所以任何新需求到达就该恢复）；`pin` 是"意思没变、但暂时不执行"（期望态没被改写，所以**没有任何自动恢复**，只能显式解除）。把两者混成一个"停止标记"会在日志里彻底说不清"这次停到底是谁的意思、为什么停不下来"。

`socket_refs` 是**集合**（每个 socket 对象一份），不是一个布尔；`timer_ref` 是布尔。两者都只表示"这个来源有没有需求"，不表示需求数量。

`closing` **不进 `refs`**。它是全局约束，直接把目标状态压成 `STOPPED`。关闭期间任何 `+1` 请求都被拒绝，`refs` 只减不增。

### 10.2 每种引用何时增减

| 来源 | 何时 +1 | 何时 -1 | 叠加 |
|---|---|---|---|
| `MANUAL` | `keel-ctl start` 成功提交 | `keel-ctl stop`、`reset --force` | 否，布尔 |
| `DEPENDENCY` | 某个依赖者把我纳入其启动集合 | 该依赖者不再需要 | 是，按依赖者计数 |
| `ACTIVATION` | 见 10.3 | 见 10.3 | socket 按对象计，timer 一个布尔 |
| `INTERNAL` | 见 10.4 | **只能**经 `INTERNAL_RELEASE` 事件、由持有者自己发出 | 是，按持有者计数 |

**这张表的每一行都只在"请求被受理"之后才执行**：被拒绝的请求连 `+1` 都没有（见 12 节原则 16）。所有 `-1` 必须幂等，重复释放不许把计数减成负数。

**在没有 `closing` 或 `stop_override` 覆盖的情况下，只有四类引用全部归零，引用计数机制才会驱动单元进入 `STOPPED`。**

### 10.3 `ACTIVATION` 是**持有**，不是"叫一声就走"

先把设计意图定死，这一步不定，后面全是补丁：

> **三类需求型引用（`MANUAL` / `DEPENDENCY` / `ACTIVATION`）一律是 HOLD。**
> 引用表达的是"**有人还在等它**"，不是"**有人叫过它**"。只要这份引用还在，`desired_state` 就是 `STARTED`；引用一旦归零，才可能停。
> v1 **不提供 pull-only（拉起即撒手）语义**。一次性执行的意图由 `oneshot` 类型表达——它跑完自己就结束，不需要靠"撤销引用"来结束。

由此 `ACTIVATION` 的释放点只能有一个位置：**这份激活所对应的那一轮生命周期结束**，而不是"启动完成就松手"。原来的写法（"进入 `RUNNING` 后释放"）会直接造成最坏的结果：

```
STOPPED → TIMER_EXPIRED → timer_ref=true → STARTING → RUNNING
        → timer_ref=false → sum(refs)=0 → desired=STOPPED → STOPPING
```

**刚启动完成就被停**——这不是"激活"，这是抖动机。同理 socket 激活的常驻服务会在交付连接后立刻被回收。

正确的释放规则：

| 来源 | `+1` 时机 | `-1` 时机 |
|---|---|---|
| `timer` | 到期触发，提交启动请求 | **该轮生命周期结束**：实例到达终态（`oneshot` 跑完 / 启动失败 / 自主退出），或用户 `stop` 导致该轮结束 |
| `socket`（每个 socket 对象一份） | 连接到达，提交启动请求 | **该轮生命周期结束**；或该 socket 被关闭 / 配置卸载（`resource_gen++`） |

**"该轮结束"是唯一同时正确的时间点**：早一点必抖，晚一点必永不释放、服务永远停不下来。

`socket_refs` 是**按 socket 对象计的集合**，不是一个布尔：一个服务挂多个 socket 时（`web.service` 同时监听 unix + tcp 很常见），任一 socket 触发只加自己那一份，某一份清掉不影响另一份。同一 socket 上多个连接**只保持一份**、不累加——引用表达"存在需求"，不表达"需求数量"。

**`REJECT` 的激活也要释放**：连接被拒（`overload=reject`、无可用实例、`closing`、`FAILED(TERMINATING)` 的排队请求）时，那一份引用在"拒绝已经完成"后立刻清掉，不能留着——否则一次被拒的连接就能把一个服务永久按住。

### 10.4 `INTERNAL` 只许两个来源，且只能由所有者释放

`part-of` **不产生** `INTERNAL` 引用（它是停止传播，不是启动需求）。管理器关闭**也不产生**它（用 10.1 的 `closing` 约束）。

v1 里 `INTERNAL` 的合法持有者只有两个：

1. **target 的成员保持**（若启用，需在 SERVICE-FORMAT 单独定义）；
2. **重启接管的短暂窗口**：旧实例清理完到新实例接管之间，防止引用窗口期归零导致错误停止。

清单外任何 `INTERNAL +1` 都算 bug。

**释放只有一个入口：`INTERNAL_RELEASE(owner)` 事件。** 它的规则很短：

- 只接受持有者自己发出的释放；**没有"替别人释放"的调用路径**，`keel-ctl stop --force` 也不行（10.6）；
- 减一后按 10.1 重算 `desired_state`，可能因此进入 `STOPPING`（这是它唯一可能引发的状态转换）；
- 幂等：重复释放只减到 0 为止，不报错、不转为负值，记一条审计；
- 在终态收到时是纯空操作（不改 `cause` / `clear_result`、不刷新时间戳）。

这条和 10.6 的区别必须留住：`stop` 是**意志**（可以压过别人的需求，也可能被拒），`INTERNAL_RELEASE` 是**账务**（只表达"我不再需要它"，从不构成停止授权）。把它俩合成一个"INTERNAL_STOP"是错的，那样会让"谁有权停"变成一团糊。

### 10.6 显式停止是"授权"，不是"减少一个引用"

HOLD 语义有一个必然的循环依赖，必须先破掉：

```
要停服务 → 需要释放 ACTIVATION
要释放 ACTIVATION → 需要该轮生命周期结束
生命周期无法结束 → 因为 ACTIVATION 还要求它运行
```

**结论：显式 `stop` 不能表达为"把某个引用减一"，它是压在求和之上的授权层。** 用户说"停"，优先级高于任何"有人在等它"——否则一个被 socket 唤醒过的常驻服务，会因为它自己的激活引用而永远停不掉。

`stop` 的处理规则（**按引用构成分流，不是一律拒绝**）：

| 当前引用构成 | `stop` 的行为 |
|---|---|
| 只有 `MANUAL` | 撤销 `MANUAL`，置 `stop_override`，进 `STOPPING` |
| 只有 `ACTIVATION`（典型：socket/timer 激活的常驻服务） | **允许**：清空 `socket_refs` / `timer_ref`、置 `stop_override`、进 `STOPPING`。激活的"等它跑"被用户意志否决 |
| `MANUAL` + `ACTIVATION`，且无 `DEPENDENCY` / `INTERNAL` | **允许**：撤销 `MANUAL`，清空当前 `ACTIVATION` 来源，置 `stop_override`，进 `STOPPING` |
| 有 `INTERNAL` | **拒绝**（报告持有者）；`INTERNAL` 只能由其所有者解除，`--force` 也不得直接清零 |
| 有 `DEPENDENCY` | 普通 `stop` **拒绝**（"仍被 N 个依赖者需要"）。`--force` 才允许打破依赖保持；必须先向所有直接依赖者提交 `DEPENDENCY_LOST`，让依赖者按自己的状态机停止并由其所有者路径释放 `DEPENDENCY` 引用。禁止直接把 `required_by` 计数清零 |
| `pin_start` 为真（自己 `start --pin`，或硬依赖者被钉导致 `dept_pin_start`） | **拒绝**，回 `PINNEDSTARTED`；**`--force` 也穿不透**（dinit 的控制面同样先判 pin）。必须先 `unpin` |
| `stop --pin` | 上面该做的照做，另外置 `pin_stop`：停稳后不理会随后到达的启动需求，直到 `unpin` 或 `start --unpin`。`start` 在 `pin_stop` 状态下回 `PINNEDSTOPPED` |
| 配置了 `refuse-manual-stop` | 拒绝（只挡 `MANUAL` 来源的停止请求）；`--force` 可绕过并写审计 |
| `FAILED(TERMINATING)` | 拒绝**状态转换**（可清账，状态不变，见注 F） |
| `closing` | 拒绝（已在关闭序列中） |

**`--force` 就是 dinit 的 `bring_down`**（`stop(true)`）：清掉显式启动、把期望态强制成 `STOPPED`，然后由 `forced_stop()` 传播给依赖者。它的边界要照抄 dinit：**pin 在它之上**——`stop(true)` 里先清 `start_explicit`、再设期望态，最后 `if (is_start_pinned()) return;`，所以 `--force` 改得了期望态，**改不了 pin**。

**引用所有权与强制停止**：引用只能由其所有者释放，`--force` 不得直接清空整个 `refs` 或把 `required_by` 归零。强制停止依赖者仍在使用的单元时，管理器必须先向这些依赖者提交 `DEPENDENCY_LOST`，依赖者进入自己的停止流程；其 `DEPENDENCY` 引用在依赖边实际解除时由依赖者所有者路径幂等释放。目标单元在这段传播期间由 `stop_override` 压住目标状态，不能因引用尚未释放而继续保持 `RUNNING`。`MANUAL` 与 `ACTIVATION` 引用按本节规则撤销；`INTERNAL` 引用不得被普通 `stop` 或 `stop --force` 伪造清零，若仍有 `INTERNAL` 持有者，必须拒绝并报告持有者，先停止/解除对应 target 或管理器内部持有关系。所有引用释放均须幂等，迟到的重复释放不得造成负计数。

**`stop_override` 的清除条件（唯一且明确）**：任何**新的外部需求**到达时清除，然后按求和重算。包括：新的 `START_REQ`（任何来源）、新的 socket 连接、timer 到期、某个依赖者重新需要我。

这条保证两个性质同时成立：

1. **停得掉**：用户 `stop` 之后服务真的停，不会被自己的激活引用按住；
2. **还能被叫醒**：停下之后来一个新连接，`stop_override` 清除、引用重新计入、服务重新启动。

注意它**不适用于**"被 `DEPENDENCY` 按住"的情形——那种 `stop` 本来就该被拒绝，因为停它会连带把别人拖死，那不是"用户意志"与"激活"的冲突，而是"用户意志"与"别人的运行"的冲突，处理方式不同（拒绝 + 提示 `--force`）。

**本节只覆盖 `source = manual`。** 停止的其余三种来源各有各的路径，不许复用这张表，也不许互相改写对方的标记：

| 来源 | 路径 | 是否置 `stop_override` |
|---|---|---|
| 依赖失效 | `DEPS_FAILED` → `DEPENDENCY_LOST` 停止（依赖者自己发起） | 否 |
| `part-of` 父级停止 | `PART_OF_STOP`（10.7），用 `pin_stop` 的 `part_of_pins` 集合（每个父一份） | 否 |
| 引用归于零 | `INTERNAL_RELEASE` / 激活释放后的求和（10.4），**不是停止授权** | 否 |
| 管理器关闭 | `MANAGER_SHUTDOWN`（10.8），由 `closing` 压住 | 否 |

换句话说：`stop_override` 是**用户意志的唯一载体**，任何非手动来源都不许写它，否则 `keel-ctl` 就再也说不清"这次停到底是谁的意思"。

### 10.7 `PART_OF_STOP`：停止传播 = 强制停 + 配对 `pin_stop`

父服务 P 停下时，凡声明 `part-of: P` 的单元收到 `PART_OF_STOP`。它**既不是**手动停止，**也不是**引用归零，因此不能靠"放引用"实现——`part-of` 本来就不持有引用（原则 14）。

必须先摆到台面上的循环：C 同时有 `MANUAL` 和 `ACTIVATION`，P 停了 → C 收到 `PART_OF_STOP` → C 停下 → 那两份引用还挂着 → 期望态立刻又是 `STARTED` → C 重新起来 → 等于 P 没停成。**写成"优先级高于 `ACTIVATION`、低于 `DEPENDENCY`"解决不了它**：问题不是谁优先，而是"停下之后谁还叫得动它"。

照 dinit 的解法：**强制停（清显式启动）+ `pin_stop`**。规则：

1. 收到 `PART_OF_STOP` → 按 10.6 的 `--force` 语义处理（清该单元 `MANUAL`、期望态压 `STOPPED`、按 dinit 的 `forced_stop()` 向它的直接依赖者传播 `DEPENDENCY_LOST`），**并且**把该父加进 `part_of_pins`（集合，每个父一份）；不置 `stop_override`；
2. 有进程 → 进 `STOPPING`（本轮成因 `cause = PART_OF_STOP`）；`exec` 未成功 → 取消启动落 `STOPPED`；
3. `pin_stop` 期间，账上剩下的引用（典型是 socket 的 `ACTIVATION`）**一律叫不醒它**——这就是 dinit 的 `STOPPED / STARTED` 那一格，不是我们发明的优先级；
4. 解除只有三条路径，**没有"需求到达自动解除"这一条**：
   - 用户显式 `unpin`（清掉用户那份与**全部** `part_of_pins`）；
   - 用户 `start --unpin`（"这一次我明确要它跑"，一次性显式动作，同样清全部）；
   - **配对解除**：那个父 P 收到被受理的 `START_REQ` 时，**只从 `part_of_pins` 里移除它自己那一份**；父没重启就一直钉着。多父级因此天然成立：`P1`、`P2` 都停过，`P1` 重启只解 `P1` 的份，`P2` 的仍然压着。
   
   **`reset` 不解除任何 pin**：`reset` 只清失败台账，不代表父重新运行。父还 `STOPPED` 却因 `reset` 解了子的锁，子会被旧 `ACTIVATION` 当场拉起来——这正是 `pin` 要防的事。
5. **`pin_stop` 跨越 `STOPPING` 与 `STOPPED` 持续存在**，这正是 dinit `pinned_stopped` 的全部意义（`STOPPED / STARTED` 那一格）。**绝不允许"落终态就顺手清 pin"**——一清，账上剩下的 `ACTIVATION` 立刻把服务拉回来，前面所有功夫白做。落 `FAILED` 时同样保留：此时 `start` 依旧回 `PINNEDSTOPPED`，先 `unpin` 再谈启动（排队请求不改变这条）。

于是"P 停 C 也停、旧账叫不醒它、P 起来（或人明确说要跑）才恢复"三件事同时成立，`part-of` 不会变成永久禁令，也不会变成"爹一停儿子自己爬起来"。

### 10.8 `MANAGER_SHUTDOWN`：管理器级停止，不是"root 按了停"

关机序列对每个单元发的是**管理器级停止**，`cause = MANAGER_SHUTDOWN`。dinit 的对应代码很短，照着抄就行：

```cpp
for (auto *svc : records) { svc->stop(false); svc->unpin(); }   // stop_all_services()
```

也就是说：**关机先把 pin 全解掉，再逐个停**——否则 `pinned_started` 的服务会永远阻碍关机（dinit 的 `forced_stop()` 遇到 `is_start_pinned()` 会直接放弃传播）。它与 10.6 的手动停止还有三处必须不同：

| 维度 | 手动 `stop` | `MANAGER_SHUTDOWN` |
|---|---|---|
| 授权来源 | 用户意志，置 `stop_override` | `closing` 已是更强的全局压制，**不再置 `stop_override`** |
| 引用 | 按 10.6 撤销 `MANUAL` / `ACTIVATION` | **一份也不动**：引用由关闭序列按依赖后序逐个释放 |
| 能否被挡回 | 会被 `DEPENDENCY` / `INTERNAL` / `refuse-manual-stop` / `pin` 挡住 | **一律不挡**：pin 被强制解除，"还被需要"也不接受，只如实记录谁没停干净 |

`refuse-manual-stop` 只挡手动停止、不挡关机——否则一个配置项就能让机器永远关不掉。`FAILED(TERMINATING)` 的单元在关机时**保持原状态**，如实记录后继续（4.7）。

### 10.9 与 dinit 的机制对照

**规则：先问 dinit 有没有，有就照抄它的名字和语义；没有才写新增理由。** 目前全部对应如下：

| 我们的概念 | dinit 对应 | 关系 |
|---|---|---|
| `MANUAL` | `start_explicit`（布尔） | **扩展**：由布尔扩成带来源的引用，以便审计"谁要它跑" |
| `DEPENDENCY` | `required_by`（按依赖者计数） | 原样 |
| `stop_override` | `bring_down`（`stop(true)`） | 原样：清显式启动 + 期望态压 `STOPPED` + 传播给依赖者 |
| `--force` 传播 | `forced_stop()` | 原样：只改期望态与传播，遇到 `is_start_pinned()` 收手 |
| `pin_start` | `pinned_started` | 原样：期望态 `STOPPED` 也拒绝停 |
| `pin_stop` | `pinned_stopped` | 原样：期望态 `STARTED` 也拒绝起 |
| `dept_pin_start` | `dept_pinned_started` | 原样：硬依赖者被钉则我被动钉，沿依赖传递 |
| `unpin` / `start --unpin` | `unpin()` / `dinitctl unpin` | 原样：清 pin 后立即重算，必要时马上启停 |
| `PINNEDSTARTED` / `PINNEDSTOPPED` | 同名控制面回复 | 原样 |
| `release` 语义 | `release()` | 原样：只减显式启动，`required_by` 归零才真停 |
| `ACTIVATION` | **无**（dinit 的服务一停 socket 就关，需求随之消失） | **新增**：让 socket 比服务活得久，但因此必须用 `pin` 兜住"停了别自己回来" |
| `INTERNAL` | **无** | 新增（10.4，两个持有者） |
| `closing` | **无**（dinit 用 `restart_enabled=false` + 逐单元 stop） | 新增（4.7） |
| `FAILED`（第五存储态）+ `cause` / `clear_result` | dinit 无对应 | **新增**：dinit 把失败塞进 `stop_reason`，没有「已失效但未收尾」的表达；第五态与 `is_settled()` 都是我们加的 |

最后两行是我们唯一的真实偏离，其余全是原有的机制。

---

## 11. `keel-ctl status --check` 返回码

| 返回码 | 含义 |
|---|---|
| 0 | `RUNNING` |
| 1 | `STARTING` / `STOPPING` |
| 2 | `STOPPED` |
| 3 | `FAILED` 且 `is_settled()`（`SETTLED`，已收干净） |
| 4 | `UNKNOWN` / 单元不存在 |
| 5 | `FAILED` 且 `!is_settled()`（即 `TERMINATING`） |

`2` 与 `3` 分开：**"停了"和"坏了"必须可区分**。`5` 与 `1` 分开：**"正在停"和"停不下来"必须可区分**。

---

## 12. 原则（可被引用的条文）

已拆分为独立文件：[`PRINCIPLES.md`](PRINCIPLES.md)。编号稳定，引用写"原则 N"。
