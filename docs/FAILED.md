# FAILED.md — 第五态的完整生命周期

这份文件承接 `FAILED` 的全部细节：怎么进、里面做什么、什么时候算完、怎么出去、`reset` 与人工接管的边界。**`STATE.md` 只保留主状态定义与核心不变量**，细节以本文件为准，两份不许各自定义一遍。

## 1. `FAILED` 为什么是状态，不是标签

一件事有两个时刻，四态模型只有一个格子：

```
服务失效的时刻  ≠  资源收干净的时刻
```

派生视图（`STOPPED + reason∈失败集`）把两者压进一个格子，代价是"状态不再回答这一轮完了没有"。`FAILED` 把它拆成**状态 + 子阶段**：

```
FAILED(TERMINATING)   已判定失败，尚不满足 settled（仍需继续清理，或清理无法完成）
FAILED(SETTLED)       已判定失败，且本轮资源清理确实完成
```

**`SETTLED` 只描述本轮清理，不描述历史**：它**不表示**这一轮的所有操作都成功过、也不表示失败原因已被抵消。它只回答"这一轮的资源收干净了没有"。清理曾经失败、后来成功了，仍然是 `SETTLED`（`clear_result` 保留 `TIMEOUT`）；清理失败的历史由 `terminal.last_failure` 与审计承载，**不许把它混进 settled 的含义里**。

子阶段只做展示与 `--check`，**任何决策都问谓词，不问子阶段**。

### 1.1 全景图（五态生命周期主图，含两条容易画错的边）

**这张图是五态生命周期的主图**；其它文档里的转换说明都以它为骨架，遇到画法不一致时以图 + 本文件正文为准。

```
STARTING ─┬─ 启动成功 ──────────────> RUNNING
          ├─ 启动失败（无进程） ─────> FAILED(SETTLED)          # EXEC_FAILED / START_FAILED / START_TIMEOUT
          └─ 启动失败（有进程） ─────> FAILED(TERMINATING)      # 子阶段仍由 is_settled() 定

RUNNING ─┬─ 正常停止 ─────> STOPPING ─┬─ clear_result = OK ──> STOPPED
         │                            └─ TIMEOUT / FAILED ───> FAILED
         ├─ 自身失败 ─────────────────> FAILED(TERMINATING) ──> FAILED(SETTLED)
         └─ 依赖失效 ─────> STOPPING ─┬─ clear_result = OK ──> STOPPED
                                      └─ TIMEOUT / FAILED ───> FAILED
```

这张图有两条**容易画错**的边，画掉它们就等于把 `cause` 又编码成状态：

1. **「正常停止」也可能落 `FAILED`。** `PLANNED_STOP` 只说明"为什么离开"，不代表停止一定成功；收尾超时就是 `FAILED(STOP_TIMEOUT)`、清不掉就是 `FAILED(STOP_FAILED)`。只画到 `STOPPED` 的图是错的。
2. **入口是 `STARTING` 与 `RUNNING` 两个**。只看 `RUNNING` 会漏掉"启动就失败"这一整类，而它恰恰是最常见的失败来源。

图上每个分支不写 `cause` 的名字而写"什么事件"是刻意的：`cause` 与状态是两条正交的轴，图只画状态轴。

## 2. 进入 `FAILED` 的顺序（三条，不许调换）

```
1) state = FAILED        ← 立刻，不等清理
2) satisfied = false
3) 通知硬依赖者 DEPENDENCY_LOST
4) 开始或继续资源清理
```

**第 3 步不许因为"还在 TERMINATING"而延后。** 失败已经发生、服务已经不可用；清理是另一件事。把通知压到清理完成之后，依赖者会白等一个可能永远不来的时刻。

这也说明：`FAILED(TERMINATING)` **不是 `STOPPING` 的别名**。它是失败终态路径，只是还背着没做完的回收工作；它的 `satisfied` 已经是 false，它的依赖者已经收到通知，它的 `--check` 已经报 `5`。

### 2.1 什么事件把单元送进 `FAILED`

落点由**两个独立维度**决定，不许把一个编码成另一个：

| 维度 | 字段 | 取值 |
|---|---|---|
| 为什么离开可用状态 | `terminal.cause` | 正常类（`EXIT_SUCCESS` / `USER_STOP` / `PART_OF_STOP` / `MANAGER_SHUTDOWN` / `DEPENDENCY_LOST`）／自身失败类（`EXIT_FAILURE` / `SIGNAL` / `START_TIMEOUT` / `EXEC_FAILED` / `START_FAILED` / `RESTART_EXHAUSTED`） |
| 这一轮收尾干不干净 | `terminal.clear_result` | `OK` / `TIMEOUT` / `FAILED` |

```
自身失败类 cause                          → 直接进 FAILED，子阶段由 is_settled() 当场定
正常类 cause（含 DEPENDENCY_LOST）        → 先进 STOPPING，收尾结果再决定落点
   clear_result = OK                      → STOPPED
   clear_result = TIMEOUT                 → FAILED(STOP_TIMEOUT)
   clear_result = FAILED                  → FAILED(STOP_FAILED)
本轮从未创建任何进程                       → 跳过 STOPPING，落点直接由 cause 决定
   自身失败类 cause                       → FAILED
   正常类 cause                           → STOPPED
   两种情形子阶段都只由 is_settled() 判定
```

**子阶段不由命令结果决定**：落 `FAILED` 之后，`SETTLED` 与 `TERMINATING` 只由 `is_settled()` 判定——为真则 `SETTLED`，为假（仍需继续清理、或清理无法完成）则 `TERMINATING`。`STOP_TIMEOUT` / `STOP_FAILED` 只是 `clear_result` 的取值，用来解释"为什么没干净"，**不是**子阶段的判据。

**`DEPENDENCY_LOST` 不是自身失败。** 它只说明"服务失去了可用条件"，因此它的第一跳是 `STOPPING`（正常清场）；只有当这次清场本身失败或超时，才进 `FAILED`。把 `DEPENDENCY_LOST` 直接写成 `FAILED`，等于把"为什么退出"编码成"怎么结束"，这是本文件存在的第一原因。

### 2.2 控制命令执行失败 ≠ 资源清理失败

这两件事必须分开：

- **停止命令执行失败**：控制动作没有成功完成（`fork()` 失败、`exec()` 失败、`kill()` 返回 `ESRCH` 等）；
- **服务清理失败**：服务名下仍有资源，或者**无法证明**资源已经清理完成。

| 事件 | 能否单独判定"清理失败" |
|---|---|
| stop 命令 `fork()` / `exec()` 失败 | **不能**——控制动作没跑起来，什么都没证明 |
| `kill()` 返回 `ESRCH` | **不能**——通常说明目标进程已不在，但仍要核实其它资源 |
| 停止超时 | 不能直接判定最终结果，只进超时后的处置流程（记 `stop_timed_out`） |
| 进程退出但 cgroup 仍有成员 | **能**——可判定尚未清理完成 |
| 进程、cgroup、在途动作均已清空 | **能**——可判定 `settled` |

所以：

> **控制命令执行失败不等同于资源清理失败。所有失败路径的 `settled` 判定均以本轮资源事实为准，不以命令启动结果、信号发送结果或超时事件单独替代 `is_settled()`。**

推论一（必须写进实现）：如果 stop 命令根本没启动，而本轮又没有任何服务进程、cgroup 成员或在途动作，**不许为了记录一次命令执行错误，凭空造出一个需要终止的资源清理阶段**。命令错误照实记进审计，状态按资源事实落。

推论二（反向同样成立）：**历史上发生过 stop 命令执行失败，也不阻止进入 `FAILED(SETTLED)`**。只要清理动作已完成、资源事实满足谓词，就按谓词落；命令失败是审计事实，不是状态判据。

### 2.3 `STOPPING` 期间又发生异常：`cause` 不变，只推进 `clear_result`

进入 `STOPPING` 时本轮 `cause` 已经定稿（`PLANNED_STOP` 或 `DEPENDENCY_LOST`）。此后清理过程中主进程异常退出、组里其它成员崩溃、需要补发 `SIGKILL`，**都不许改写 `cause`**：

| 发生的额外事实 | 写到哪里 | 不改什么 |
|---|---|---|
| 主进程以信号/非零码退出 | `last_exit_status` + 审计（清理阶段事件） | `cause` |
| 需要补发 `SIGKILL` 才停住 | `clear_result = TIMEOUT` | `cause` |
| 组里仍有成员清不掉 | `clear_result = FAILED` | `cause` |

所以「计划停止，但清场失败」是**合法组合**：`cause = PLANNED_STOP` + `clear_result = FAILED` + `FAILED(STOP_FAILED)`。把 `cause` 改成 `SIGNAL` 是错的——那会让"用户让它停"变成"它自己崩了"，等于让清理细节冒充离开原因。

**`last_exit_status` 与 `clear_result` 是两件事**：前者是进程退出事实（怎么死的、退出码多少），后者是本轮清理结果（资源有没有收干净）。**进程异常退出本身不蕴含清理失败**——它可能恰好是被停止信号打死的正常结果。只有资源事实（进程仍在、cgroup 未空）或明确的清理失败判据（`SIGKILL` 后仍不空）才允许推进 `clear_result`。

**通知也不重发**：依赖者在 `satisfied` 第一次翻转时已经收到 `PLANNED_STOP` / `DEPENDENCY_LOST`，`STOPPING → FAILED` 不构成第二次通知（4.5 第 3 条）。

唯一例外是**新一轮**：如果这次异常触发重启策略、进入下一轮 `STARTING`，那下一轮有它自己的 `cause` 与 `attempt_gen`，与本轮无关。

### 2.4 `stop_override` 与"启动失败后不许自动重启"

`stop_override` **只是本轮"已受理的停止请求"这一事实的存档位**，语义写死为：

> `stop_override` 记录本轮确有停止请求被受理；它**不改变**本轮失败事件的 `cause`、**不改变**通知码、**不改变** `FAILED` 落点，也**不阻止**失败状态成立。

四条推论：

1. 它不能让落点变成 `STOPPED(USER_STOP)`——请求被受理 ≠ 停止已完成。
2. 它不能把 `cause` 从失败事件改写成 `USER_STOP`——`cause` 由结束本轮的事件定（2.1）。
3. 它不参与 `is_settled()` 计算——意图不是资源。
4. 它只在审计与 `status` 里可见，用于回答"这一轮到底有没有人要求停"。

**启动失败之后不许自动重启。** `desired_state` 仍为 `STARTED` **不是重启授权**：`FAILED` 是终态，从 `FAILED` 出去只有 5 节那两条出口，"重启策略允许"只是出口一的**附加条件之一**，不能单独成立。所以：

- 启动失败 → `FAILED(…)`，即便 `desired_state == STARTED`，也**停在 `FAILED`**，不进入退避重试的下一轮。
- 想再跑，必须先 `reset`（`FAILED(SETTLED)` → `STOPPED(CLEARED)`），再从 `STOPPED` 正常启动；`attempt_gen` 在真正开新实例时递增。
- 唯一不受此限的是"本轮从未创建进程"的情形：那时直接落 `FAILED(*, SETTLED)`，同样要过 `reset`，不存在"失败即重试"的捷径。

## 3. 里面的清理

| 事项 | 规则 |
|---|---|
| 谁执行清理 | stop 路径（发信号、杀进程组、等排空），**不是** landing；landing 只判决 |
| 有没有兜底超时 | 有，`stop-timeout`（默认 10s）；超时只记 `stop_timed_out = true`，**不做状态转换** |
| 超时之后还重试吗 | **不重试**。重试只是把日志刷满；第二次结果与第一次同样不可信 |
| `SIGKILL` 之后仍空不掉 | 停在 `FAILED(STOP_FAILED, TERMINATING)`，一直停在那里，如实等人工处理 |
| 清理期间收到 `start` / `stop` / `restart` | 只记账（`refs`、`pending_start`、`stop_override`），**不许**改本轮 `desired_state`、不许取消或缩短终止、不许提前起新实例（原则 24） |
| 清理期间收到 `reset` | **拒绝**，审计"清理未完成"（原则 25） |
| socket / timer 资源 | 保持监听 / 保持 armed；触发后**只排队不兑现**（`failed-listen = keep`） |

## 4. 收尾完成的唯一判据

```
is_settled(u) ≜ 无存活进程 ∧ cgroup 空（若启用）∧ 无在途生命周期动作 ∧ 无延迟任务
```

**「在途生命周期动作」必须包含异步清理动作本身**：信号已发但未收尸、正在等 cgroup 排空、清理回调尚未返回到管理器，都算在途。反例：

```
进程数 = 0
cgroup 成员 = 0
异步清理动作 = 仍在执行        → 不能判定 settled
```

**谓词，不是状态，不缓存。** "这一轮完了没有"永远现算，任何地方都只许问它一次、问同一个定义。

子阶段 `TERMINATING → SETTLED` 只在这个谓词为真时推进，**状态值不变**：清理完成不等于失败被洗成正常。

## 4.5 对外通知：三个互斥的码，一次触发

依赖者收到的通知**不是 `cause` 的别名**，而是一套独立语义（原则 30）：

| 通知码 | 含义 | 典型来源 |
|---|---|---|
| `SELF_FAILURE` | 服务自身失败 | `EXIT_FAILURE` / `SIGNAL` / `START_TIMEOUT` / `EXEC_FAILED` / `START_FAILED` / `RESTART_EXHAUSTED` |
| `DEPENDENCY_LOST` | 服务因依赖失效而失去满足条件 | 硬依赖不可用导致本轮停 |
| `PLANNED_STOP` | 服务因明确的停止请求而退出 | `USER_STOP` / `PART_OF_STOP` / `MANAGER_SHUTDOWN` |

三条必须写死：

1. **三码互斥**，各自表达"本轮离开运行态"的直接语义，不许混用、不许一个事件给两个码。
2. **码与 `clear_result` 之间不许有隐式映射**。`SELF_FAILURE` 不等于 `FAILED(TERMINATING)`（它说的是失败来源，不是清理进度）；`DEPENDENCY_LOST` 不等于 `FAILED`（依赖失效可以最终正常落 `STOPPED`）；`PLANNED_STOP` 也不代表停止一定成功（过程中仍可能 `STOP_TIMEOUT` / `STOP_FAILED`）。合法的组合像这样并存：

```
terminal.cause      = DEPENDENCY_LOST
terminal.clear_result = TIMEOUT
最终状态             = FAILED(SETTLED)      # 曾超时，后续清理完成，最终 settled
```

3. **同一轮生命周期内，`satisfied` 从 true 变 false 只触发一次通知——强制不变量，不是实现建议。** `STOPPING → FAILED(TERMINATING) → FAILED(SETTLED)` 这条路上，通知只在第一次翻转时发一次；**重复事件不得重发**（重复 `DEPS_FAILED`、重复 `PROCS_GONE`、清理期间的重复 `START_REQ`，都不构成第二次通知）。实现上用「本轮已通知」的布尔位守住，翻转检查与置位在同一提交点完成。

## 4.6 收敛只发生一次

`SETTLED` 的判定可能同时被两个来源发现：清理完成回调、以及周期性的资源扫描。两者都看到 `is_settled() == true` 时必须保证**只收敛一次**：

**状态跃迁与本轮决算必须在同一个原子提交边界内完成**，不能"先置 `SETTLED`、再慢慢决算"：

```
1. 校验代际：event.attempt_gen == u.attempt_gen，否则丢弃
2. 校验本轮尚未 SETTLED、尚未决算
3. 再确认 is_settled(u)
4. 原子提交：u.failed_sub = SETTLED; u.decided_at_gen = u.attempt_gen; u.notified 已为 true
5. 执行一次后续决算动作（兑现 / 落点 / 重启决策）
```

第 4 步是**同一个提交点**：子阶段、决算标志、通知位一起改。第 5 步只做一次。若把 4 和 5 拆开，会出现"状态已 `SETTLED`、决算没做完"的窗口——另一个来源看到 `SETTLED` 直接返回，决算就永远丢了。

反例（禁止的写法）：

```
回调 A: failed_sub = SETTLED        ← 只改了状态
回调 B: 看到 SETTLED，直接返回
回调 A: 尚未来得及兑现 pending_start，进程异常
结果：状态 SETTLED，决算缺失
```

三条硬要求：

1. **子阶段推进幂等**：`SETTLED` 是一次性跃迁，不允许"回退到 `TERMINATING`"，也不允许重复写审计。
2. **通知不重发**：通知已在进入时发过；收敛阶段只写一条"收尾完成"审计，不发依赖通知。
3. **决算只做一次，且标志绑定轮次身份**：一次性标志不是一个裸布尔量，而是 `decided_at_gen = attempt_gen`（或等价的"已决算代际"）。只写 `bool decided` 会在下一轮启动后又变成"未决算"，让旧回调拿到一个看似有效的空位；绑定 `attempt_gen` 后，旧代际的任何到达都直接判定为迟到。

**迟到事件按 `attempt_gen` 丢弃**：旧一轮的回调若在新一轮启动后才到达，属于旧代际，不得推进新一轮的任何字段。

## 5. 出口只有两条

| 出口 | 门槛 | 结果 |
|---|---|---|
| 兑现排队请求 | `FAILED(SETTLED)` ∧ 重启策略与预算允许 | 同一原子提交内：过 `reset` 门槛（`FAILED→STOPPED(CLEARED)`）后开新一轮 `STARTING(WAIT_DEPS)`，`attempt_gen++` |
| 普通 `reset` | `FAILED(SETTLED)` | `STOPPED(CLEARED)`，清失败台账、**不清** `milestone` / `last_exit_status` |

**`pending_start` 只是排队意图，不携带启动授权。** 它在排队时只做两件事：记账、记住"收干净之后有人要它跑"。它**不能**授权开新一轮，也**不能**把 `reset` 门槛降级为可选——兑现那一步必须显式走一遍门槛（第 0 步 `is_settled()` 已通过才继续），所以"兑现"与"reset 后启动"是同一条路，不是两条。反过来，若门槛不满足（`F(term)`），排队保持、请求作废只在关机时发生。

**从未达到 `RUNNING` 的一轮不发通知。** `satisfied` 在 `STARTING` 期间就是 false（从未为 true），所以启动失败没有"true→false 翻转"，依赖者本来也没被满足过。这种轮次 `cause` 照实写自身失败类，通知码记为**未发出**并在审计注明"从未满足、无需通知"——**不许为了"有失败就该有通知"硬发一条**（原则 30：通知码与 `cause` 互相独立）。

**`FAILED(TERMINATING)` 期间这两个出口都不开**：一个是「还没收干净」，一个是「还没收干净」。

**门槛对「所有能改状态的入口」生效，不只对 `reset` 命令生效**：自动恢复、显式启动、停止请求、异步清理完成回调、关机流程，**没有一个能绕过 `is_settled()`**。特别是「清理完成回调」这条：它只能把子阶段推到 `SETTLED`，**不许顺手兑现 `pending_start` 或落 `STOPPED`**——兑现必须走下一次判决。

`attempt_gen` 只在真正开新实例时递增（进 `WAIT_DEPS` / `WAIT_RESTART`）；收请求、超时、子阶段转 `SETTLED` 都不递增。

## 6. `reset --force`：语义未定义，实现必须拒绝

**当前裁定：不允许 `--force` 直接落 `STOPPED(CLEARED)`。** 理由是一条根本矛盾：

> 状态机说服务已经 `STOPPED`，但系统里仍然存在它名下的活动资源。

这不是审计信息不全，而是会真实影响后续行为：新一轮启动可能与旧进程并存；旧进程可能继续访问服务资源；旧一轮的异步事件可能污染新一轮；管理器可能误以为资源已释放。这些都不能靠"审计里多写一行"补救。

所以：

- `reset`：正常清除失败状态，必须满足 `settled`。
- `--force`：**可以**作为人工接管的入口，但**不许**用伪造 `STOPPED` 的方式实现。它必须先回答三件事——残留资源的所有权如何转移、旧实例与新实例如何隔离、此后是否允许重新启动。

这三条语义**尚未定义**，因此 M1 里 `--force` 一律拒绝并给出明确提示（"残留资源仍在，暂无安全接管路径"）。定义之后也只许新增一个**独立的接管状态/动作**，不许复用 `STOPPED`。

## 7. 对外表现

| 渠道 | `FAILED(TERMINATING)` | `FAILED(SETTLED)` |
|---|---|---|
| `keel-ctl status` | `FAILED (terminating)` + 残留 PID / cgroup 列表 | `FAILED (settled)` |
| `--check` | `5` | `3` |
| 依赖者视角 | `satisfied=false`，已收 `DEPENDENCY_LOST` | 同左 |
| 审计 | 记 `cause` / `clear_result` / `attempt_gen` / 证据 | 同左，另加一条"收尾完成" |
| 关机 | 保持原状态、撤销 `pending_start`、如实记账，退出码非 0 | 同左 |

## 8. 由本文件导出的必测项

| 测试 | 必须观察到什么 |
|---|---|
| 进 `FAILED` 的三步顺序 | `satisfied` 与通知**早于**清理完成；不因 `TERMINATING` 延迟通知 |
| `DEPENDENCY_LOST` 的正常路径 | `RUNNING → STOPPING（cause=DEPENDENCY_LOST）→ STOPPED`，**不经过 `FAILED`** |
| `DEPENDENCY_LOST` + 清理超时 | 落 `FAILED(STOP_TIMEOUT, SETTLED)`，`cause` 仍是 `DEPENDENCY_LOST` |
| 自身失败 + 进程已死 | 立刻 `FAILED(TERMINATING)`，不先进 `STOPPING` |
| `SIGKILL` 后仍空不掉 | 停在 `FAILED(STOP_FAILED, TERMINATING)`，`--check` 恒为 `5`，不自动重试 |
| `TERMINATING` 期间 `start` / `stop` / `reset` | 前两者只记账且不改本轮目标，`reset` 被拒 |
| `SETTLED` 之后 `reset` | 回 `STOPPED(CLEARED)`，`milestone` 与 `last_exit_status` 保留 |
| `SETTLED` 之后 `start` | 只兑现一次，`attempt_gen` 恰好加一，不并发两个实例 |
| `--force` | 一律拒绝并给出提示；不得出现"状态 STOPPED 但进程仍在" |
| `stop_override` 存档 | 落点仍是 `FAILED`，`cause` 仍是失败事件；通知'按有没有 `RUNNING` 过'决定（从未 `RUNNING` 则不发）；`stop_override` 只在 `status`/审计可见 |
| 启动失败后 `desired_state == STARTED` | **停在 `FAILED`**，不进入退避重试；只有 `reset` 之后才可能再跑 |
| 决算过程中被打断（第 4 步已提交、第 5 步未执行） | 不得留下"`SETTLED` 但未决算"；重启后要么补决算一次，要么整轮未决（二选一必须确定且不重复） |
| 旧代际回调迟到 | 新一轮已 `STARTING(attempt N+1)` 后到达 `attempt N` 的回调 → 丢弃，不推进任何字段 |
| `pending_start` 与 `reset` 交错 | 排队不构成授权：门槛不满足时排队只等待；兑现与 `reset` 走同一门槛，只开一轮 |
