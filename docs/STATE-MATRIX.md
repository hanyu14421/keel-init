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

再往下一层，"请求是否受理"与"是否发生状态转换"也是两件事：

- **受理但没有转换**（幂等）：引用照 §1 增减，只写审计，状态不动；
- **不受理（拒绝，矩阵记 `R`）**：引用也**不入账**，状态/相位/原因/时间戳/退出证据全不动，只写拒绝审计。

所以矩阵里凡是写 `R` 的格子，都不许顺手改引用；凡是"引用照减"的格子，都不算 `R`。

## 2. 事件清单

`START_REQ`（来源 manual / dependency / socket / timer / internal）、`STOP_REQ`（manual）、`PART_OF_STOP`、`INTERNAL_RELEASE`、`MANAGER_SHUTDOWN`、`UNPIN`、`DEPS_READY`、`DEPS_FAILED`、`EXEC_STARTED`、`EXEC_FAILED`、`READY`、`PROC_EXIT_OK`、`PROC_EXIT_FAIL`、`START_TIMEOUT`、`RESTART_DELAY_ELAPSED`、`PROCS_GONE`、`STOP_TIMEOUT`、`RESET`、`CONFIG_RELOAD`、`CLOSING`、`DEVICE_UP`、`DEVICE_DOWN`。

**停止不再是一个笼统的 `STOP_REQ`**：`stop` 只是用户手动那一种；依赖失效走 `DEPS_FAILED`、父级停止走 `PART_OF_STOP`、引用归零走 `INTERNAL_RELEASE`、关机走 `MANAGER_SHUTDOWN`。四条路径不许互相顶替，矩阵里也不许出现"`STOP_REQ` 带一个 source 就顺手复用 manual 规则"的写法。

**`PROCS_GONE` 的两个产生者（重要）**：这个事件不是"cgroup 空了"，而是"**该单元名下已无任何存活进程**"。它由两条路径产生——

| 场景 | 产生方式 |
|---|---|
| 启用 cgroup | cgroup 的 `cgroup.events` 报 `populated 0` |
| **未启用 cgroup** | 管理器把该单元名下最后一个被跟踪进程 `waitpid` 收割干净（含子孙经 subreaper 收尸），进程集合归空 |

所以 `PROCS_GONE` 是**语义事件**，cgroup 只是它的一种实现来源。没有 cgroup 的环境（容器内、精简系统）照样能落终态，绝不允许出现"没 cgroup 就永远停不下来"。

`R` = **请求不受理**：不入账引用，不改 `state`/`phase`/`reason`/时间戳/退出证据，只记一条拒绝审计（含来源、`attempt_gen`、拒绝原因）。"引用照减"的格子**不是** `R`——那是受理了请求、只是没发生状态转换。

## 3. 矩阵

**`FAILED` 列是视图列**：内部 `state` 恒为 `STOPPED`，只是 `reason ∈ FAILURE_SET`（`STATE.md` 第 1 节）。所以本表里所有 `→STOPPED(x)` 且 `x` 属失败类的地方，对外显示为 `FAILED`；`FAILED` 列描述的是"视图为 FAILED 时收到该事件怎么办"。

| 事件 | STOPPED | STARTING | RUNNING | STOPPING | FAILED |
|---|---|---|---|---|---|
| `START_REQ` | →`STARTING(WAIT_DEPS)`，`attempt_gen++`；`pin_stop` 为真时 R（`PINNEDSTOPPED`），除非带 `--unpin` | 无转换（幂等，审计） | 无转换（幂等） | 记 `pending_start`，停干净再起；`pin_stop` 为真时 R | →`STARTING`，`attempt_gen++`（timer 来源见注 D） |
| `STOP_REQ`（manual） | 无转换（引用照减；`ACTIVATION` 与 `MANUAL` 按 10.6 撤销，置 `stop_override`，审计） | 见注 H | 见注 H | 无转换（幂等） | 无转换（引用照减，审计） |
| `PART_OF_STOP` | 无转换，但**仍要建立约束**：`part_of_pins += P`、审计（终态不是拒收的理由——旧引用会把它拉起来） | `exec` 未成功→`STOPPED(PART_OF_STOP)`；已有进程→`STOPPING`；两种都 `part_of_pins += P` | →`STOPPING(PART_OF_STOP)`，`part_of_pins += P` | 无转换（幂等，已在集合里）；`pin_start` 为真则 R | 同 `STOPPED`：无转换但 `part_of_pins += P`（`FAILED` 只是视图）；`pin_start` 为真则 R |
| `INTERNAL_RELEASE` | 无转换（引用照减，重算） | 引用照减后按 §1 重算：可能取消启动落 `STOPPED`，否则无转换 | 引用照减后按 §1 重算：`sum→0` 时 →`STOPPING` | 无转换 | 无转换 |
| `UNPIN` | 清 pin 后按 §1 重算：可能 →`STARTING` | 清 pin 后重算：可能取消启动落 `STOPPED`，也可能继续 | 清 pin 后重算：`sum→0` 时 →`STOPPING` | 无转换（清 pin，停止照旧走完） | 无转换（清 pin，审计） |
| `MANAGER_SHUTDOWN` | 无转换 | 无进程→`STOPPED(MANAGER_SHUTDOWN)`；有进程→`STOPPING(MANAGER_SHUTDOWN)` | →`STOPPING(MANAGER_SHUTDOWN)` | 无转换 | 无转换（如实保留失败态） |
| `DEPS_READY` | R | 无主状态变化，`phase→EXEC`/`WAIT_CONSOLE` | R | R | R |
| `DEPS_FAILED` | R | 无进程→`STOPPED(DEPENDENCY_LOST)`；有进程→`STOPPING(DEPENDENCY_LOST)` | →`STOPPING(DEPENDENCY_LOST)` | 无转换 | R |
| `EXEC_STARTED` | R | `phase→WAIT_READY`（非就绪型直接 `RUNNING`） | R | R | R |
| `EXEC_FAILED` | R | →`STOPPED(EXEC_FAILED)`（视图 FAILED） | R | R | R |
| `READY` | R | →`RUNNING`，`milestone=true` | 无转换 | R | R |
| `PROC_EXIT_OK` | R | 注 A | 注 B | 注 C | R |
| `PROC_EXIT_FAIL` | R | 注 A | 注 B | 注 C | R |
| `START_TIMEOUT` | R | 无进程→`STOPPED(START_TIMEOUT)`（视图 FAILED）；有进程→`STOPPING` | R | R | R |
| `RESTART_DELAY_ELAPSED` | R | `phase→WAIT_DEPS`（沿用进入 `WAIT_RESTART` 时已分配的 `attempt_gen`） | R | R | R |
| `PROCS_GONE` | R | R | R | 注 E | R |
| `STOP_TIMEOUT` | R | R | R | **不落终态**：记 `stop_timed_out=true`；进程仍在→置 `quarantined`；进程已空→等 `PROCS_GONE` | R |
| `RESET` | R | R | R | 注 F | →`STOPPED(CLEARED)` |
| `CONFIG_RELOAD` | 无状态变化，`config_gen++`、`milestone=0` | 无状态变化（重载只更新配置） | 置 `reload_pending` | 无状态变化 | 无状态变化 |
| `CLOSING` | 无状态变化 | 见注 I（`MANAGER_SHUTDOWN`） | 见注 I | 无转换 | 无转换（如实保留失败态） |
| `DEVICE_UP` | 设备单元→`RUNNING`，`milestone=true`；其它 R | 重新评估依赖 | R | R | R |
| `DEVICE_DOWN` | 设备单元→`STOPPED`；其它 R | 按 `DEPS_FAILED` 处理 | →`STOPPING(DEPENDENCY_LOST)` | R | R |

## 4. 注解（每个注都是一条契约）

**注 A：`STARTING` 期间进程退出**（启动中半路死掉）。只要本轮曾创建过被跟踪进程，进程退出都先进入 `STOPPING`，等待 `PROCS_GONE`；不得仅凭主进程退出就直接进入 `WAIT_RESTART` 或 `FAILED`。`PROCS_GONE` 后，有重启余量则进入 `STARTING(WAIT_RESTART)`；耗尽则落 `STOPPED(RESTART_EXHAUSTED)`（视图 FAILED）。只有 exec 从未成功、从未创建任何进程的 `EXEC_FAILED`，才允许按 `STATE.md` 4.1 直接从 `STARTING` 进入 `STOPPED`（视图 FAILED）。真实退出状态按 4.8 记录。

**注 B：`RUNNING` 期间进程退出**。所有真实进程退出（正常、非零或信号）都先进入 `STOPPING`，等待单元名下全部进程消失并收到 `PROCS_GONE`；不得由主进程退出直接跳到 `STARTING` 或 `STOPPED`。`PROCS_GONE` 后再按类型与退出结果决定落点：`process` 型正常退出 0 且非长驻 → 有重启余量则 `STARTING(WAIT_RESTART)`，否则 `STOPPED(EXIT_SUCCESS)`；异常退出 → 有重启余量则 `STARTING(WAIT_RESTART)`，耗尽则 `STOPPED(RESTART_EXHAUSTED)`（视图 FAILED）；`oneshot` 成功退出 → `STOPPED(EXIT_SUCCESS)`（`remain-after-exit` 只影响 `satisfied`，不影响状态落点）。重启延时期间保持 `STARTING(WAIT_RESTART)`。这里的 `STOPPING` 是清理/确认进程集合归空阶段，不要求管理器对已经退出的主进程再次发送信号。

**注 C：`STOPPING` 期间进程退出**。这只是停止过程中的中间事实，不产生终态；终态仍由 `PROCS_GONE`（注 E）判定。

**注 D：`FAILED` 收到 `START_REQ` 的来源区分**。manual / dependency / socket / internal 一律允许；timer 默认 R，除非 `timer-restart-failed = true`。多个不同来源同时到达（同一轮内）：**第一条触发转换，其余只加引用**，每条来源都进审计。

**注 E：`PROCS_GONE` 是 `STOPPING` 的唯一出口，且优先级必须定死**。`pending_start` 是 STOPPING 期间收到的新启动意图记录，不是额外引用；对应来源的引用已在 `START_REQ` 接收时按第 1 节入账。四件事按顺序判，前一件成立就**不再看后一件**：

1. **`stop_timed_out == true`** → 先落 `STOPPED(STOP_TIMEOUT)`（视图 `FAILED`）、清除 `quarantined`（这一步只记录事实，不做重启决策）；随后按 `desired_state` 重算：
   - `refs == 0` → 停在 `STOPPED(STOP_TIMEOUT)`（视图 `FAILED`）；
   - `refs > 0`（含停止期间受理的启动意图）→ 在**同一条 `PROCS_GONE` 处理的尾部**立即转 `STARTING(WAIT_DEPS)`（`attempt_gen++`，`reason` 保留 `STOP_TIMEOUT` 作为本轮历史成因）。

   **`pending_start` 不作废**：停止超时不是"把你的请求扔掉"，是"延后受理"。隔离期间（`quarantined`）启动请求一律拒收（`STATE.md` 4.4），所以能被保留的意图只产生于隔离之前；兑现时刻严格晚于 `PROCS_GONE`。"旧实例没消失就不许起第二份"与"请求不许无声消失"因此同时成立，两件事分别由"拒收隔离期请求"和"保留已受理引用"保证。**禁止**为了"看起来干净"在这里把引用一并作废——那会让一次被延后的用户启动变成无声丢失。
2. **`pending_start` 存在** → `STARTING`（进入新的 `WAIT_DEPS` 启动尝试，`attempt_gen++`，`reason` 保留本次停止成因，因为它是历史）。对应引用已经在请求到达时入账，处理 `pending_start` 时不得重复增加。外部启动意图优先于自动重启策略。
3. **无 `pending_start`，但重启策略判定要重启** → `STARTING(WAIT_RESTART)`（进入退避等待，并在该转换中递增 `attempt_gen`，立即使旧尝试的迟到事件失效；延时结束不再递增）。
4. **都不成立** → 按本次停止成因落 `STOPPED` 或 `FAILED`。

`pending_start` 与重启策略可以同时满足：前者表示 STOPPING 期间已有新的外部需求，后者表示本轮退出符合自动重启策略。两者同时成立时只启动一轮，优先按 `pending_start` 立即进入启动准备，不再额外安排退避；引用只记一次。不得以断言两者互斥代替上述优先级规则。

**注 F：`quarantined` 状况下的 `RESET`**。`reset --force` 只清 `MANUAL` 引用、重启计数、`last_failure`，**状态保持 `STOPPING (quarantined)` 不变**，审计记录"已清账，但仍处于隔离，需人工处理残留"。这是**部分生效**，不是"reset 成功"——因为残留进程还在，宣称它已恢复就是撒谎。

**注 H：`STOP_REQ(source=manual)` 在 `STARTING` / `RUNNING` 的处理 = `STATE.md` 10.6 的规则表与引用所有权规则。本注只规定用户 `keel-ctl stop`，不得把 `internal`、`part-of`、`dependency-lost` 或 `closing` 的停止事件套用到手动停止授权规则。**

- 普通 `stop` 遇到 `DEPENDENCY` 引用 → 拒绝转换；`--force` 必须先向依赖者传播 `DEPENDENCY_LOST`，由依赖者自己的停止流程释放引用，禁止直接清空 `required_by`。
- 存在 `INTERNAL` 引用 → 普通 `stop` 与 `stop --force` 均拒绝，报告持有者；必须先解除 target 成员保持或重启接管持有。
- 没有 `DEPENDENCY` / `INTERNAL` 阻挡时 → 撤销 `MANUAL` 与当前 `ACTIVATION` 来源，置 `stop_override`，进 `STOPPING`（`STARTING` 阶段若进程尚未创建则直接落 `STOPPED(USER_STOP)`，见注 G）。
- `pin_start` 为真（自己 `start --pin` 或硬依赖者被钉）→ 拒绝，回 `PINNEDSTARTED`，**`--force` 也穿不透**，必须先 `unpin`。
- `stop --pin` → 照常停，另置 `pin_stop`；此后 `start` 回 `PINNEDSTOPPED`。
- 被 `refuse-manual-stop`、`closing` 或 `quarantined` 拦住的情形按 `STATE.md` 10.6 表格处理。

`STOP_REQ` 的其余来源**已全部有各自的定义**，不再有“待定义”的了：`MANAGER_SHUTDOWN` 见注 I、`PART_OF_STOP` 见注 J、`INTERNAL_RELEASE` 见注 K、依赖失效走 `DEPS_FAILED`。它们都不是用户手动停止，因此**都不设置也不清除 `stop_override`**，也不得复用本注的 `manual` 分支。

判据不是简单的 `sum(refs)`：必须同时检查引用类别及其所有者。`ACTIVATION` 可被显式用户停止撤销；`DEPENDENCY` 需要依赖失效传播；`INTERNAL` 只能由其持有者解除。

**注 G：`STARTING` 收到 `STOP_REQ` 且 `desired_state` 确实转为 `STOPPED`**。此时才看有没有进程：`exec` 未成功 → 取消启动，落 `STOPPED(USER_STOP)`，不发任何信号；`exec` 已成功 → 走 `STOPPING`。**反过来，若 `desired_state` 仍为 `STARTED`（还有依赖者或别的引用），一律拒绝转换——启动必须继续。** 这条是上一版漏掉的错：只减 `MANUAL` 引用不管剩余引用，会让"被别的服务依赖、正在启动的服务"因为用户按了一下 stop 就被掐死。

**注 I：`MANAGER_SHUTDOWN` 与 `CLOSING` 是两件事，别合并**。`CLOSING` 是**全局约束置位**（`desired_state` 被压成 `STOPPED`，此后一切激活全拒）；`MANAGER_SHUTDOWN` 是**逐单元发出的停止请求**，由关闭序列按依赖后序下发给每一个还没停的单元。所以：`CLOSING` 到达某单元时它可能什么都不用做（还没轮到它），而 `MANAGER_SHUTDOWN` 到达时必须走停止流程。三条硬约束：**不置 `stop_override`**（那是用户意志的载体）、**一份引用也不动**（由关闭序列自己按序释放）、**不被 `DEPENDENCY` / `INTERNAL` / `refuse-manual-stop` 挡住**。

**注 J：`PART_OF_STOP` = 强制停 + 按父计数的 `pin_stop`（dinit 的 `stop(true)` + `pinned_stopped`），不做优先级排序**。执行时清该单元 `MANUAL`（显式启动，dinit 同款）、期望态压 `STOPPED`、把该父加进 `part_of_pins`；**不设 `stop_override`**。

四条必须同时成立的性质：

1. **按父计数，不是单标签**：`part_of_pins` 是集合。`P1`、`P2` 都 `part-of` 于 C 且都停过，C 同时受两份约束；`P1` 重启只移除 `P1` 那份，`P2` 的仍然压着。单个 `pin_src` 做不到这一点，而且违反“引用只能由所有者释放”——`pin_src` 回答不了“这个 pin 到底是谁的”。
2. **在 `STOPPED` / `FAILED` 收到也必须建约束**：终态不是拒收的理由。C 已经停着、父 P 此刻停下，仍然要 `part_of_pins += P`，否则 C 账上的旧 `ACTIVATION` 下一刻就能把它拉起来，`part-of` 的停止传播等于没发生。这一格**只加约束、不做进程清理**。
3. **约束跨越 `STOPPING` 与终态持续存在**，直到对应父级**真正重新被启动**（被受理的 `START_REQ`，只解它自己那份），或用户显式 `unpin` / `start --unpin`（清全部），或关机强解。**父级 `reset` 不解除**：`reset` 只清失败台账，不代表父重新运行；父仍 `STOPPED` 却解了子的锁，子会被旧 `ACTIVATION` 当场拉起。
4. **落终态时绝不清 pin**。清了就等于把第 2 条又作废一次。

**注 K：`INTERNAL_RELEASE` 只由持有者发出，是账务不是授权**。它减一后按 §1 重算，唯一可能引发的状态转换是 `sum→0` 导致的 `STOPPING`（以及在 `STARTING` 阶段取消启动落 `STOPPED`）。它不能清别的来源、不能置 `stop_override`、不能把计数减成负数；重复释放幂等并记审计。`stop --force` **不许**代替它（`STATE.md` 10.4）。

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
| 被依赖者仍需要的服务，用户 `stop` | **拒绝**；`--force` 先传播 `DEPENDENCY_LOST`，等待依赖者释放各自引用，不得直接清零 `required_by` |
| 依赖失效与进程正常退出几乎同时到达 | **退出事件优先**（它是硬事实），由它决定本轮 reason 与重启决策；依赖失效随后**抑制重启**（"不重启"覆盖"重启"），终态只落一次 |
| `part-of` 父级停止，子单元账上仍有 `MANUAL` / `ACTIVATION` | **子必须真停**：`pin_stop` 压住剩余引用，只被 `unpin` / `start --unpin` / 父级重启解除（注 J）；不许出现"停了又自己爬起来" |
| 两个父 `P1`、`P2` 都 `part-of` 于 C 且都停过，随后只有 `P1` 重启 | 只移除 `P1` 那份，`P2` 的约束仍在，C 不被旧 `ACTIVATION` 拉起 |
| 父 P 重新启动 | 配对解除子身上 `P` 那一份，按需求重算；其余父的份不受影响 |
| `part-of` 之后用户 `start` | 回 `PINNEDSTOPPED`，先 `start --unpin` 或 `unpin` 才能跑；`part-of` 不是永久禁令 |
| `INTERNAL` 持有者释放后 `sum→0` | 经 `INTERNAL_RELEASE` 转 `STOPPING`；在 `STARTING` 阶段则取消启动落 `STOPPED` |
| 关机时某单元仍被依赖，或它配了 `refuse-manual-stop` | `MANAGER_SHUTDOWN` 照常停止、不被挡，审计写明"关机无视为其所需的引用" |
| 停止超时且 `pending_start` 存在 | 先落 `STOPPED(STOP_TIMEOUT)`（视图 `FAILED`），**同一条 `PROCS_GONE` 尾部**转 `STARTING(WAIT_DEPS)`；引用不作废、请求不丢失、旧实例已消失之后才启动 |
| 隔离期间用户 `start` | 拒收（`R`）：不入账引用、不写 `pending_start`，只记拒绝审计；隔离消除后必须重新发起 |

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
| 停止超时且 `pending_start` 存在 | 先落 `STOPPED(STOP_TIMEOUT)`（视图 `FAILED`），同一条 `PROCS_GONE` 尾部转 `STARTING(WAIT_DEPS)`；`pending_start` **不作废**、引用不丢失、且新实例的创建晚于旧进程集合归空 |
| `part-of` 父级停止，子单元仍有 `MANUAL` / `ACTIVATION` | 子真停且**不自己爬回来**；`ACTIVATION` 解不开 `pin_stop` |
| 子已在 `STOPPED`（或 `FAILED` 视图）时父停下 | 仍建立 `part_of_pins` 约束；随后来的连接把子拉不起来 |
| 父 `reset` 后仍未启动 | **不解**子的 pin；子仍被钉住 |
| 落终态瞬间 | `pin_stop` 不被清除（否则旧 `ACTIVATION` 下一拍就把服务拉回） |
| `part-of` 之后用户 `start` | 回 `PINNEDSTOPPED`；`start --unpin` 后能跑，且 `part_of_pins` 与 `user_pin_stop` 均已清 |
| `INTERNAL_RELEASE` 后 `sum→0` | 转 `STOPPING`；`STARTING` 阶段则取消启动落 `STOPPED`；重复释放不把计数减成负数 |
| 关机时有单元仍被依赖 / 配了 `refuse-manual-stop` | `MANAGER_SHUTDOWN` 不被挡，且 `stop_override` **未**被置位（它只属于用户意志） |
| `STARTING` + 别的服务依赖它 + 用户 `stop` | 状态不转换，启动继续走完（注 G 的反向分支） |
| 自动重启进入 `WAIT_RESTART` 后收到旧尝试的迟到 `START_TIMEOUT` / `READY` / `PROC_EXIT` | 旧事件因 `attempt_gen` 不匹配而被丢弃，不得终止或推进新一轮尝试 |
| `STOPPING` 中收到 `START` | `pending_start` 置位，落 `PROCS_GONE` 后自动进 `STARTING`，中间不出现两个实例；处理请求时不重复增加引用 |
| 停止与重启竞争：崩溃重启延时未到时用户 `stop` | 取消重启等待，落 `STOPPED(USER_STOP)`，不产生幽灵重启 |
| 首次启动就 exec 失败 | `has_exit_status = false`、`last_exit_status` 为空，`last_exec_error` 有 errno |
| `quarantined` 下 `reset --force` | 状态仍为 `STOPPING (quarantined)`，审计写明"部分生效" |

---
