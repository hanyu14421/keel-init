# STATE-MATRIX.md — 转换矩阵与强制测试

本文是 [`STATE.md`](STATE.md) 第 8 节的展开：20 类事件 × **5 个存储态**的完整转换规范，以及由它导出的强制测试。**语义权威仍在 `STATE.md`**，两者冲突时以 `STATE.md` 为准。

第五态 `FAILED` 现在是真状态（`STATE.md` 第 1 节），所以本表有一列叫 `FAILED`，不再有"视图列"这种写法。凡写 `FAILED` 的地方，都要顺带回答"**收干净了没有**"（`is_settled()`，`STATE.md` 4.1）。

## 1. 前置：引用操作不是状态事件

`START_REQ` / `STOP_REQ` 到达时**先做引用增减**，再由 `desired_state` 公式决定是否要转换：

```
refs 变化  →  desired_state = STARTED 且当前不是 STARTING/RUNNING  →  需要启动转换
refs 变化  →  desired_state = STOPPED 且当前不是 STOPPED/STOPPING  →  需要停止转换
refs 变化  →  desired_state 与当前一致  →  无状态转换，仅审计
```

**这条必须写在前言里**，否则矩阵会和引用计数模型互相矛盾：矩阵里的"接受/拒绝"指的是**状态转换**是否发生，不是引用是否变化。

再往下一层，"请求是否受理"与"是否发生状态转换"也是两件事：

- **受理但没有转换**（幂等或排队）：引用照 §1 增减，只写审计，状态不动；
- **不受理（拒绝，矩阵记 `R`）**：引用也**不入账**，状态/相位/原因/时间戳/退出证据全不动，只写拒绝审计。

所以矩阵里凡是写 `R` 的格子，都不许顺手改引用；凡是"引用照减"的格子，都不算 `R`。

**排队不是转换**：`pending_start` 是"下一轮的请求"，它**不改本轮的 `desired_state`、不改本轮的清理目标**（原则 24）。本轮清理与下一轮请求两本账。

## 2. 事件清单

`START_REQ`（来源 manual / dependency / socket / timer / internal）、`STOP_REQ`（manual）、`PART_OF_STOP`、`INTERNAL_RELEASE`、`MANAGER_SHUTDOWN`、`UNPIN`、`DEPS_READY`、`DEPS_FAILED`、`EXEC_STARTED`、`EXEC_FAILED`、`READY`、`PROC_EXIT_OK`、`PROC_EXIT_FAIL`、`START_TIMEOUT`、`RESTART_DELAY_ELAPSED`、`PROCS_GONE`、`STOP_TIMEOUT`、`RESET`、`CONFIG_RELOAD`、`CLOSING`、`DEVICE_UP`、`DEVICE_DOWN`。

**停止不再是一个笼统的 `STOP_REQ`**：`stop` 只是用户手动那一种；依赖失效走 `DEPS_FAILED`、父级停止走 `PART_OF_STOP`、引用归零走 `INTERNAL_RELEASE`、关机走 `MANAGER_SHUTDOWN`。四条路径不许互相顶替。

**`PROCS_GONE` 的两个产生者（重要）**：这个事件不是"cgroup 空了"，而是"**该单元名下已无任何存活进程**"。

| 场景 | 产生方式 |
|---|---|
| 启用 cgroup | cgroup 的 `cgroup.events` 报 `populated 0` |
| **未启用 cgroup** | 管理器把该单元名下最后一个被跟踪进程收割干净（含子孙经 subreaper 收尸），进程集合归空 |

没有 cgroup 的环境（容器内、精简系统）照样能收尾，绝不允许出现"没 cgroup 就永远停不下来"。

`R` = **请求不受理**：不入账引用，不改 `state`/`phase`/`cause`/`clear_result`/时间戳/退出证据，只记一条拒绝审计（含来源、`attempt_gen`、拒绝原因）。"引用照减"的格子**不是** `R`。

## 3. 每个状态的四个必答问题

矩阵的格子只写转换，下面这张表回答"这个状态本身承诺了什么"：

| 状态 | `satisfied` | 依赖者收到什么通知 | 启动请求怎么办 | 起新一轮要过几道门 |
|---|---|---|---|---|
| `STOPPED` | false（`oneshot` 例外见 `STATE.md` 5.4） | 落定时"正常离开可用状态" | 受理 → 转换 | 0 道（pin 另算） |
| `STARTING` | false | 不通知 | 受理并排队 | 0 道 |
| `RUNNING` | true | 无 | 无转换 | — |
| `STOPPING` | **false（进态即变）** | **`satisfied` true→false 那一刻发一次**（`PLANNED_STOP` / `DEPENDENCY_LOST` / `SELF_FAILURE`） | 受理并排队 | 0 道 |
| `FAILED` | **false，进入即刻** | **`satisfied` 翻转即发一次**（`SELF_FAILURE` / `DEPENDENCY_LOST` / `PLANNED_STOP`），不因 `TERMINATING` 延后 | 受理并排队，**不改本轮清理** | **`is_settled()` ∧ 重启策略 ∧ 预算（3 道）** |

## 4. 矩阵

`FAILED` 列按 `is_settled()` 分写：`F(settled)` = 已收干净，`F(term)` = 仍带残留。

**读法约定**：格子里写 `FAILED(*, TERMINATING)` 表示"进 `FAILED`，通常带残留"，但**子阶段一律由 `is_settled()` 当场判定**——资源已清空的进入即 `SETTLED`。子阶段不是命令结果、也不是超时事件推出来的（`FAILED.md` 2.2）。

| 事件 | STOPPED | STARTING | RUNNING | STOPPING | F(term) | F(settled) |
|---|---|---|---|---|---|---|
| `START_REQ`（manual/dep/socket/internal） | →`STARTING(WAIT_DEPS)`，`attempt_gen++`；`pin_stop` 为真时 R（`PINNEDSTOPPED`），除非带 `--unpin` | 无转换（幂等） | 无转换（幂等） | 记 `pending_start`（引用入账），停干净再起；`pin_stop` 为真时 R | **受理并排队**，`pending_start` 置位，清理照旧 | →`STARTING(WAIT_DEPS)`，`attempt_gen++` |
| `START_REQ`（timer） | 同 manual | 无转换 | 无转换 | 同 manual | **R**（默认，注 D） | **R**（默认，注 D） |
| `STOP_REQ`（manual） | 无转换（引用照减；撤销 `ACTIVATION`/`MANUAL`，置 `stop_override`） | 见注 H | 见注 H | 无转换（幂等） | 无转换（引用照减；**不许**取消或缩短本轮清理） | 无转换（引用照减，审计） |
| `PART_OF_STOP` | 无转换，但**要建约束**：`part_of_pins += P` | `exec` 未成功→`STOPPED(PART_OF_STOP)`；已有进程→`FAILED(PART_OF_STOP, TERMINATING)`；两种都 `part_of_pins += P` | →`STOPPING(PART_OF_STOP)`，`part_of_pins += P` | 无转换（幂等）；`pin_start` 为真则 R | 无转换，`part_of_pins += P`；`pin_start` 为真则 R | 同左 |
| `INTERNAL_RELEASE` | 无转换（引用照减，重算） | 照减后按 §1 重算：可能取消启动落 `STOPPED` | 照减后重算：`sum→0` 时 →`STOPPING` | 无转换 | 无转换 | 无转换 |
| `UNPIN` | 清 pin 后重算：可能 →`STARTING` | 清 pin 后重算：可能取消启动 | 清 pin 后重算：`sum→0` →`STOPPING` | 无转换（清 pin，停止照旧走完） | 无转换（清 pin，审计） | 可能 →`STARTING` |
| `MANAGER_SHUTDOWN` | 无转换 | 无进程→`STOPPED(MANAGER_SHUTDOWN)`；有进程→`STOPPING(MANAGER_SHUTDOWN)` | →`STOPPING(MANAGER_SHUTDOWN)` | 无转换 | 无转换（如实保留；`pending_start` 撤销，注 L） | 无转换（如实保留） |
| `DEPS_READY` | R | 无主状态变化，`phase→EXEC`/`WAIT_CONSOLE` | R | R | R | R |
| `DEPS_FAILED` | R | 无进程→`STOPPED(DEPENDENCY_LOST)`；有进程→`STOPPING(DEPENDENCY_LOST)` | →`STOPPING(DEPENDENCY_LOST)` | 无转换 | R | R |
| `EXEC_STARTED` | R | `phase→WAIT_READY`（非就绪型直接 `RUNNING`） | R | R | R | R |
| `EXEC_FAILED` | R | →`FAILED(EXEC_FAILED, SETTLED)`（无进程可清） | R | R | R | R |
| `READY` | R | →`RUNNING`，`milestone=true` | 无转换 | R | R | R |
| `PROC_EXIT_OK` | R | 注 A | 注 B | 注 C | R | R |
| `PROC_EXIT_FAIL` | R | 注 A | 注 B | 注 C | R | R |
| `START_TIMEOUT` | R | 无进程→`FAILED(START_TIMEOUT, SETTLED)`；有进程→`FAILED(START_TIMEOUT, TERMINATING)` | R | R | R | R |
| `RESTART_DELAY_ELAPSED` | R | `phase→WAIT_DEPS`（沿用进入 `WAIT_RESTART` 时的 `attempt_gen`） | R | R | R | R |
| `PROCS_GONE` | R | R | R | 注 E | →`F(settled)`：推子阶段，**状态不变**；随后按注 E 第 0 步兑现 `pending_start` 或停住 | R（已空，幂等） |
| `STOP_TIMEOUT` | R | R | R | **不做转换**：记 `stop_timed_out=true`，继续等 `PROCS_GONE` | R | R |
| `RESET` | R | R | R | 注 F | **R**（拒绝，审计"清理未完成"） | →`STOPPED(CLEARED)` |
| `CONFIG_RELOAD` | 无变化，`config_gen++`、`milestone=0` | 无状态变化 | 置 `reload_pending` | 无状态变化 | 无状态变化 | 无状态变化 |
| `CLOSING` | 无状态变化 | 见注 I | 见注 I | 无转换 | 无转换（如实保留） | 无转换 |
| `DEVICE_UP` | 设备单元→`RUNNING`，`milestone=true`；其它 R | 重新评估依赖 | R | R | R | R |
| `DEVICE_DOWN` | 设备单元→`STOPPED`；其它 R | 按 `DEPS_FAILED` 处理 | →`STOPPING(DEPENDENCY_LOST)` | R | R | R |

## 5. 注解（每个注都是一条契约）

**注 A：`STARTING` 期间进程退出 / 启动类失败**。只要本轮曾创建过被跟踪进程，进程退出就一律进 `FAILED(TERMINATING)`，由它在内部收尾；**不得**因为主进程退出了就认为"已经停干净"，也不得凭此直接进 `WAIT_RESTART`。`PROCS_GONE`（子阶段转 `SETTLED`）之后按注 E 决定：有重启余量且**本轮曾经进过 `RUNNING`** → `STARTING(WAIT_RESTART)`；从未进过 `RUNNING` 的一轮**不算"重启用尽"**：按实际失败原因定案（`EXIT_FAILURE` / `SIGNAL` / `START_TIMEOUT` / `EXEC_FAILED` / `START_FAILED`），落 `FAILED(*, SETTLED)`；只有从 `RUNNING` 掉下来且预算耗尽才是 `RESTART_EXHAUSTED`。只有"从未创建任何进程"的 `EXEC_FAILED` / `START_FAILED` / `START_TIMEOUT`，才允许按 `STATE.md` 4.1 跳过 `STOPPING`，直接落 `FAILED(*, SETTLED)`。

**裁定（禁止启动失败自动重启）**：`STARTING` 期间的启动动作失败——`EXEC_FAILED`、`START_FAILED`、`START_TIMEOUT`，以及"第一次拉起就退了"这类从未进过 `RUNNING` 的退出——**一律不进 `WAIT_RESTART`**，不管重启预算还剩多少。重启预算只适用于**已经成功进入 `RUNNING` 之后**的运行期故障。理由是启动失败意味着服务尚未证明自己能建起一个可用的运行实例，自动重试只会把配置错、权限错、可执行文件缺失这类确定性故障变成反复重试，掩盖真正的失败原因。要再试只能走人工 `START_REQ`（`FAILED(SETTLED)` 开门）或 `reset`。

**注 B：`RUNNING` 期间进程退出**。所有真实退出（正常、非零、信号）都先落 `FAILED(TERMINATING)`（清理与确认动作在 `FAILED` 内部完成，**不退回 `STOPPING`**）。`SETTLED` 之后按类型与退出结果定案：`process` 正常退出且非长驻→有重启余量 `STARTING(WAIT_RESTART)`，否则 `STOPPED(EXIT_SUCCESS)`；异常退出→有重启余量 `STARTING(WAIT_RESTART)`，耗尽则 `FAILED(RESTART_EXHAUSTED, SETTLED)`；`oneshot` 成功→`STOPPED(EXIT_SUCCESS)`（`remain-after-exit` 只影响 `satisfied`）。重启延时期间保持 `STARTING(WAIT_RESTART)`。**重启预算的适用范围受注 A 的裁定约束：只有从 `RUNNING` 掉下来的实例才有资格进 `WAIT_RESTART`。**

**注 C：`FAILED` 期间进程退出 / `STOPPING` 期间进程退出**。都只是中间事实，不产生终态变化：`STOPPING` 由注 E 判定出口；`FAILED` 只推进子阶段（`is_settled()` 为真→`SETTLED`）。

**注 D：`FAILED` 收到 `START_REQ` 的来源区分**。manual / dependency / socket / internal 一律受理；**timer 默认 `R`**，除非 `timer-restart-failed = true`。多个来源同时到达（同一轮内）：**第一条触发兑现，其余只加引用**，每源进审计。`F(term)` 期一律排队，不兑现。

**注 E：`PROCS_GONE` 的优先级必须定死**。`pending_start` 不是额外引用（引用已在 `START_REQ` 时入账）。按顺序判，前一件成立就不再看后一件：

0. **每次都先问 `is_settled()`**：为真才允许推进下一步；为假→什么都不做，等下一个 `PROCS_GONE`。
1. **`stop_timed_out == true`** → 定案 `FAILED(STOP_TIMEOUT)`；随后看需求：`refs == 0` → 停住；`refs > 0` / `pending_start` 非空 → 兑现 `pending_start`，`FAILED(SETTLED) → STARTING(WAIT_DEPS)`（`attempt_gen++`）。
2. **`pending_start` 存在** → `STARTING(WAIT_DEPS)`（`attempt_gen++`，`cause` 作为历史保留）。对应引用已在到达时入账，**不得重复增加**。外部启动意图优先于自动重启策略。
3. **无 `pending_start`，但重启策略判定要重启** → `STARTING(WAIT_RESTART)`，在该转换中递增 `attempt_gen`（使旧尝试的迟到事件失效），退避到期不再递增。
4. **都不成立** → 按本轮成因落 `STOPPED` 或 `FAILED(*, SETTLED)`。

`pending_start` 与重启策略可以同时满足：同时成立时只启动一轮，优先按 `pending_start` 立即进启动准备，不再安排额外退避，引用只记一次。

**注 F：`RESET` 只有一道门**。`F(term)` 期一律拒绝（审计"清理未完成"），不做"先清账、状态不变"的部分生效；`F(settled)` → `STOPPED(CLEARED)`。**`reset --force` 不许落 `STOPPED`**：状态说停干净了、系统里还有它名下的活动资源，这是根本矛盾。人工接管的语义（残留所有权转移、新旧实例隔离、是否允许重启）尚未定义，因此 `--force` 在 `F(term)` 期同样**拒绝**并给出明确提示（`FAILED.md` 第 6 节）。

**注 H：`STOP_REQ(source=manual)` 在 `STARTING` / `RUNNING` 的处理 = `STATE.md` 10.6 的授权规则。本注只规定用户 `keel-ctl stop`，不得把 `internal`、`part-of`、`dependency-lost` 或 `closing` 的停止事件套用到手动停止授权规则。**

- 普通 `stop` 遇到 `DEPENDENCY` 引用 → 拒绝转换；`--force` 必须先向依赖者传播 `DEPENDENCY_LOST`，由依赖者自己的停止流程释放引用，禁止直接清空 `required_by`。
- 存在 `INTERNAL` 引用 → 普通 `stop` 与 `stop --force` 均拒绝，报告持有者。
- 没有阻挡时 → 撤销 `MANUAL` 与当前 `ACTIVATION` 来源，置 `stop_override`，进 `STOPPING`（`STARTING` 阶段若进程尚未创建则直通 `STOPPED(USER_STOP)`，见注 G）。
- `pin_start` 为真 → 拒绝，回 `PINNEDSTARTED`，**`--force` 也穿不透**，必须先 `unpin`。
- `stop --pin` → 照常停，另置 `pin_stop`；此后 `start` 回 `PINNEDSTOPPED`。
- 被 `refuse-manual-stop`、`closing`、`FAILED(TERMINATING)` 拦住的情形按 `STATE.md` 10.6 表格处理。

`STOP_REQ` 的其余来源**已全部有定义**：`MANAGER_SHUTDOWN` 见注 I、`PART_OF_STOP` 见注 J、`INTERNAL_RELEASE` 见注 K、依赖失效走 `DEPS_FAILED`。它们**都不设置也不清除 `stop_override`**。

判据不是简单的 `sum(refs)`：必须同时检查引用类别及其所有者。

**注 G：`STARTING` 收到 `STOP_REQ` 且 `desired_state` 确实转为 `STOPPED`**。此时才看有没有进程：`exec` 未成功 → 取消启动，落 `STOPPED(USER_STOP)`，不发任何信号；`exec` 已成功 → `FAILED(USER_STOP, TERMINATING)` 收尾。**若 `desired_state` 仍为 `STARTED`（还有别的引用），一律拒绝转换——启动必须继续。**

**注 I：`MANAGER_SHUTDOWN` 与 `CLOSING` 是两件事**。`CLOSING` 是全局约束置位（此后一切激活全拒）；`MANAGER_SHUTDOWN` 是逐单元按依赖后序下发的停止请求。三条硬约束：**不置 `stop_override`**、**一份引用也不动**、**不被 `DEPENDENCY`/`INTERNAL`/`refuse-manual-stop` 挡住**。`FAILED(TERMINATING)` 单元在关机时保持原状态、撤销 `pending_start`、如实记账（`STATE.md` 4.7）。

**注 J：`PART_OF_STOP` = 强制停 + 按父计数的 `pin_stop`（dinit 的 `stop(true)` + `pinned_stopped`），不做优先级排序**。执行时清该单元 `MANUAL`、期望态压 `STOPPED`、把该父加进 `part_of_pins`；**不设 `stop_override`**。四条性质：

1. **按父计数，不是单标签**：`part_of_pins` 是集合，`pin_src` 回答不了"这份 pin 是谁的"。
2. **在 `STOPPED` / `FAILED` 收到也必须建约束**：终态不是拒收的理由，否则账上的旧 `ACTIVATION` 下一刻就能把它拉起来。这一格只加约束、不做进程清理。
3. **约束跨越 `STOPPING` 与终态持续存在**，直到对应父级真正重新启动、或用户显式 `unpin` / `start --unpin`、或关机强解。**父级 `reset` 不解除**。
4. **落终态时绝不清 pin**。

**注 K：`INTERNAL_RELEASE` 只由持有者发出，是账务不是授权**。减一后按 §1 重算，唯一可能引发转换的是 `sum→0` 的 `STOPPING`（以及在 `STARTING` 取消启动落 `STOPPED`）。不能清别的来源、不能置 `stop_override`、不能减成负数；重复释放幂等并记审计。

**注 L：`pending_start` 与"清理目标"隔离**。收到 `START_REQ` 时，管理器**只做两件事**：入账引用、把 `pending_start` 置位。**禁止**：把本轮 `desired_state` 改成 `STARTED`、取消或缩短正在进行的终止/回收、恢复旧实例、提前创建新实例。当前轮清理与下一轮请求必须分账，否则"start 一下就把清理停掉"会直接造出"上一轮残留与下一轮并存"（M1 的 P0）。

**注 M：`attempt_gen` 的递增点**。它是**轮次身份**，不是"进程 id"：进 `WAIT_DEPS`、进 `WAIT_RESTART` 时递增。**收请求不增、清理超时不增、子阶段转 `SETTLED` 不增。** 迟到的旧尝试事件一律按 `attempt_gen` 丢弃。

**注 O：代际隔离不等于资源隔离**。`attempt_gen` 只能挡住旧事件污染新一轮状态，不能让旧进程凭空消失。旧 `attempt` 的残留进程仍归旧 `attempt` 所有；看不到它、丢光它的事件，都不构成"新实例可以安全启动"的证据。这条是人工接管语义的地基（见 `docs/TAKEOVER.md`）。

**注 N：依赖失效与"怎么结束"是两个维度**。`DEPENDENCY_LOST` 说明"服务失去了可用条件"，**不是自身失败**，所以它的第一跳是 `STOPPING`（`cause=DEPENDENCY_LOST`），落点由 `clear_result` 决定：`OK → STOPPED`、`TIMEOUT → FAILED(STOP_TIMEOUT, SETTLED)`、`FAILED → FAILED(STOP_FAILED, TERMINATING)`。**禁止**把 `DEPENDENCY_LOST` 直接写成 `FAILED`——那是把"为什么退出"编码成"怎么结束"（`FAILED.md` 2.1）。`F(term)`/`F(settled)` 期间收到 `DEPS_FAILED` 一律无转换（已有的失败定案不被改写），只加法记账。

## 6. 竞争场景的定论

| 场景 | 定论 |
|---|---|
| `STOPPING` 时收到新 `START` | **不中断停止**，记 `pending_start`，停干净后进 `STARTING`。不在半清理状态起第二个实例 |
| `FAILED(TERMINATING)` 时收到新 `START` | **受理并排队**，不拒收、不作废引用，但**不动本轮清理**（注 L）；兑现严格晚于 `is_settled()` |
| `FAILED(TERMINATING)` 时收到 `reset` | **拒绝**（注 F），审计写明"清理未完成" |
| `STARTING` 时收到 `STOP` | 先重算 `desired_state`：仍有别的引用→拒绝，启动继续；确实转 `STOPPED`→`exec` 未成功则直通 `STOPPED(USER_STOP)`、已成功则进 `FAILED(USER_STOP, TERMINATING)` |
| `FAILED(settled)` 时收到多个不同来源的启动 | 第一条触发 `STARTING`，其余只记引用与审计；来源不合并、不投票 |
| `closing` 时收到内部请求 | **一律 R**。`closing` 期间 refs 只减不增 |
| socket 激活的常驻服务，用户 `stop` | **能停**：清 `socket_refs`、置 `stop_override` |
| 用户 `stop` 之后又来新连接 | `stop_override` 清除，引用重新计入，服务被重新拉起 |
| 被依赖者仍需要的服务，用户 `stop` | **拒绝**；`--force` 先传播 `DEPENDENCY_LOST`，等依赖者释放引用 |
| 依赖失效与进程正常退出几乎同时到达 | **退出事件优先**（硬事实），由它定 `cause`；依赖失效随后抑制重启；终态只落一次 |
| `part-of` 父级停止，子单元账上仍有 `MANUAL`/`ACTIVATION` | **子必须真停**：`pin_stop` 压住剩余引用，只被 `unpin`/`start --unpin`/父级重启解除 |
| 两个父 `P1`、`P2` 都停过，随后只有 `P1` 重启 | 只移除 `P1` 那份，`P2` 的约束仍在 |
| 父 P 重新启动 | 配对解除子身上 `P` 那一份，按需求重算 |
| `part-of` 之后用户 `start` | 回 `PINNEDSTOPPED`，先 `unpin` 才能跑 |
| `INTERNAL` 持有者释放后 `sum→0` | 经 `INTERNAL_RELEASE` 转 `STOPPING`；`STARTING` 阶段则取消启动 |
| 关机时某单元仍被依赖，或配了 `refuse-manual-stop` | `MANAGER_SHUTDOWN` 照常停止、不被挡，审计写明"关机无视引用" |
| 停止超时且 `pending_start` 存在 | 落 `FAILED(STOP_TIMEOUT, SETTLED)`，随后兑现 `pending_start` → `STARTING(WAIT_DEPS)`；引用不作废、请求不丢失、新实例晚于旧进程集合归空 |
| `FAILED(TERMINATING)` 期间反复 `start`/`stop`/`restart` | 每个请求只记账，清理目标不变；`SETTLED` 后只兑现一次，不得并发两个实例 |
| `STARTING` 时 `stop` 被拒后启动失败 | `cause` 由失败事件定（`EXEC_FAILED` / `START_TIMEOUT` / `EXIT_FAILURE`），**不是 `USER_STOP`**；**通知不发**（`satisfied` 从未为 true）；被拒的 `stop` 不产生 `pending_start` |
| `STARTING` 时 `stop` 被受理（进程已创建），随后启动失败 | `cause` 取实际失败事件（硬事实优先，与"依赖失效 vs 退出"同款）；`stop_override` 保持；`pending_start` 仍为空（`stop` 不是启动请求） |
| `STOPPING` 期间出现自身异常 | `cause` 保持进入时定的 `PLANNED_STOP` / `DEPENDENCY_LOST`；异常只进 `last_exit_status` 与审计；严重则推进 `clear_result`；**通知不重发** |
| `FAILED` 清理中，回调与扫描同时发现 settled | 子阶段只跃迁一次、审计一条、通知零次、决算一次；后到者空操作 |
| 启动失败且 `desired_state` 仍 `STARTED` | **不自动重启**，停在 `FAILED`；`stop_override` 不改变落点与 `cause` |
| `SETTLED` 后 `pending_start` 兑现 | 与 `reset` 走同一门槛（第 0 步 `is_settled()`），同一原子提交内完成"转 `STOPPED` + 开新一轮"，`attempt_gen` 恰好 +1 |
| 旧代际回调迟到 | 代际不符即丢弃，不推进子阶段、不决算、不通知 |

## 7. 由本矩阵直接导出的强制测试项

矩阵每一格都要有测试；下面这些格**漏掉就是真事故**，单独列为必测：

| 测试 | 必须观察到什么 |
|---|---|
| 无 cgroup 环境下正常停止 | `PROCS_GONE` 由收尸产生，能落 `STOPPED`；不许永久 `STOPPING` |
| 两个 socket 都触发，先结束其中一个 | 剩余那份 `socket_ref` 保留，服务不许被停 |
| 同一个 socket 连续多个连接 | 只保持一份引用，不累加 |
| 某个 socket 的请求被拒绝 | 只清它自己那份，绝不释放另一个 socket 的引用 |
| timer 触发后服务到 `RUNNING` | 不许"启动完成即被停" |
| socket 激活的常驻服务 `RUNNING` 时 `stop` | 必须真的停下，不许因 `socket_refs` 非空而拒绝 |
| 上述服务停下后再来一次连接 | 重新拉起，`stop_override` 已清除 |
| **停止超时 + `pending_start`** | 落 `FAILED(STOP_TIMEOUT, SETTLED)`，随后 `STARTING`；`pending_start` 不作废、引用不丢失、新实例晚于旧集合归空 |
| **`FAILED(TERMINATING)` 反复 `start` / `stop` / `restart`** | 清理目标不变，不并发第二实例，`pending_start` 只兑现一次 |
| **`FAILED(TERMINATING)` 的清理异步完成 / 失败 / 超时交错** | 每条路径都只推子阶段，不改状态值；迟到事件按 `attempt_gen` 丢弃 |
| **`FAILED(TERMINATING)` + `reset`** | 拒绝并审计；`FAILED(settled)` + `reset` 才回 `STOPPED(CLEARED)` |
| **清理完成仍是 `FAILED`** | `--check` 从 `5` 变 `3`，`status` 显示 settled，但状态名不变 |
| `part-of` 父级停止，子仍有 `MANUAL`/`ACTIVATION` | 子真停且不自己爬回来 |
| 子已在 `STOPPED`/`FAILED` 时父停下 | 仍建立 `part_of_pins`；随后来连接拉不起来 |
| 父 `reset` 后仍未启动 | **不解**子的 pin |
| 落终态瞬间 | `pin_stop` 不被清除 |
| `part-of` 之后用户 `start` | 回 `PINNEDSTOPPED`；`start --unpin` 后能跑 |
| `INTERNAL_RELEASE` 后 `sum→0` | 转 `STOPPING`；`STARTING` 阶段取消启动；重复释放不减成负数 |
| 关机时有单元仍被依赖 / 配了 `refuse-manual-stop` | `MANAGER_SHUTDOWN` 不被挡，`stop_override` 未被置位 |
| `STARTING` + 有依赖 + 用户 `stop` | 状态不转换，启动走完（注 G 反向分支） |
| `WAIT_RESTART` 后收到旧尝试的迟到 `START_TIMEOUT`/`READY`/`PROC_EXIT` | 因 `attempt_gen` 不匹配被丢弃 |
| 停止与重启竞争：退避未到时用户 `stop` | 取消重启等待，不产生幽灵重启 |
| 首次启动就 exec 失败 | `has_exit_status=false`、`last_exit_status` 为空、`last_exec_error` 有 errno |
| `DEPENDENCY_LOST` 且清场干净 | `RUNNING → STOPPING（cause=DEPENDENCY_LOST）→ STOPPED`；**不出现 `FAILED`** |
| `DEPENDENCY_LOST` 且清场超时 | 落 `FAILED(STOP_TIMEOUT, SETTLED)`，`cause` 仍是 `DEPENDENCY_LOST` |
| `F(term)` 期 `reset --force` | **拒绝**并提示语义未定义；不得出现"状态 STOPPED、进程仍在" |
| `STARTING` + `stop` 被拒 + 启动失败 | 通知码 `SELF_FAILURE`、`cause` 是失败事件、`pending_start` 为空（三件事一起断言） |
| `STOPPING` 期间主进程异常退出 | `cause` 仍为 `PLANNED_STOP`/`DEPENDENCY_LOST`，`last_exit_status` 记录真实退出，通知不重发 |
| settled 双来源（清理回调 + 资源扫描） | 子阶段一次跃迁、决算一次、通知零次；重复触发不产生第二条审计 |
| 进 `STOPPING` / `FAILED` 时的依赖通知 | 通知在 `satisfied` 翻转那一刻发出，与是否落 `FAILED` 无关；**同一轮只发一次**（`STOPPING→FAILED(TERM)→FAILED(SETTLED)` 不得重复） |
| 通知码与 `clear_result` 的组合 | `cause=DEPENDENCY_LOST` + `clear_result=TIMEOUT` + `FAILED(SETTLED)` 合法并存；三码互斥、无隐式映射 |
