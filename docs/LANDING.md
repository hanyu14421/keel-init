# LANDING.md — 落点判定：两个出口，一个收尾门

这份文件只解决一件事：**一个实例结束之后，谁来决定"落到哪、`cause` 与 `clear_result` 是什么、还起不起下一轮"**。

答案是：**一个函数、两张表，不许多处各判一遍。** 出口只有两个：`STOPPED`（干净）与 `FAILED`（可能带残留）。

## 1. 问题在 dinit 里是什么样

dinit 的落点判定散在三个函数里，每处各写了其中一部分：

| 位置 | 里面混着的东西 |
|---|---|
| `service.cc:133 stopped()` | 控制台归还、`force_stop=false`、`bool will_restart = desired_state==STARTED && !pinned_stopped`、断软依赖、通知依赖者、重启则改走 `initiate_start()`、否则清 `start_explicit` / `service_inactive()`、写日志、`start_on_completion` 链、`notify_listeners(STOPPED)` |
| `service.cc:579 failed_to_start()` | 期望态压 `STOPPED`、退控制台、清 `start_explicit`、取消依赖者的启动、记 `stop_reason` |
| `service.cc:726 do_stop()` | 再判一次要不要自动重启（`desired_state==STARTED` 且 `auto_restart` 模式匹配 `stop_reason`）、决定 `keep_soft_links`、决定要不要 `stop_dependents()`、处理 `STARTING` 的中断 |

后果很具体：**"要不要重启"存在两处独立实现**（`stopped()` 里一个表达式、`do_stop()` 里一段 if 链），两者判据不完全一致；`stop_reason` 在三个函数里各写各的。这不是算法错，是判据分叉。

dinit 还缺一件我们必须要的东西：**它没有"已失败、但资源还没收干净"的表达**。它的 `do_stop()` 结束后就是一个 `STOPPED`，失败只留在 `stop_reason` 里。于是"服务已经不可用"和"这一轮已经完了"被迫共用同一格——这正是第五态要拆开的东西。

我们的做法：**把这些全部收进 landing，start / stop 两条路径都不许自己写终态。**

## 2. 三条路径的分工

| 路径 | 只负责 | 明确不许做 |
|---|---|---|
| **start 路径**（`START_REQ` / `DEPS_READY` / `EXEC_STARTED` / `READY` / `START_TIMEOUT` / 重启到期） | 把单元往前推，或**放弃**这次尝试（发一个"本轮失败/结束"的输入给 landing） | 不写 `state`、不写 `cause`、不写 `clear_result`、不写 `last_exit_status`、不清 `pending_start`、不清 `pin`；**不许先判 `is_settled()` 再决定要不要上报失败** |
| **stop 路径**（`STOP_REQ` / `PART_OF_STOP` / `MANAGER_SHUTDOWN` / 信号与清理） | 发信号、等进程排空、产生 `PROCS_GONE` | 同上；也不许因为"已经发完 SIGKILL"就自认结束；不许因为收到新 `START_REQ` 就中断清理 |
| **landing** | 判"这一轮是不是失败"、写 `state` 与 `cause` / `clear_result`、判 `is_settled()`、决定"兑现下一轮还是停住"、发副作用 | 不做进程操作、不发信号、不动引用账 |

一句话：**start 与 stop 是"动作"，landing 是"判决"。动作不许判决。**

**关键差别（与四态版）**：`FAILED` 的进入**不等清理**。landing 一判失败就立刻写 `state=FAILED`、`cause`、`satisfied=false`；`clear_result` 由资源事实定（有残留则待收尾推进，无残留即 `OK`），并**当场通知依赖者**；清理是随后在 `FAILED` 内部继续的动作。**"失败"与"收干净"是两个时刻**，由 `is_settled()` 连接，不由状态名假装。

## 3. landing 的输入（全部只读既有字段）

不许为它新增任何"影子状态"。输入就是这些：

| 输入 | 来源 |
|---|---|
| 触发本轮的结束事件类型 | 事件本身（`PROC_EXIT_*`、`EXEC_FAILED`、`START_TIMEOUT`、`PROCS_GONE`、`DEPS_FAILED`、`PART_OF_STOP`…） |
| `state` / `phase` | 现有字段 |
| `had_procs`（本轮是否真的创建过进程） | 4.6 的门禁字段 |
| `terminal.has_exit_status` / `terminal.last_exit_status` | 4.8，**只记主进程真实 wait 状态**；终态记录组只由本文件写 |
| `stop_timed_out` | 4.4，**过程组**：停止路径在 `STOPPING` 里写，landing 只读 |
| `is_settled()` 的真实输入（进程集合、cgroup 状态、在途动作、延迟任务） | 4.1，谓词现算，不缓存 |
| 重启预算（已试次数、退避档位、策略） | 现有 |
| `sum(refs)`、`closing`、`stop_override`、`pin_stop` | 10.1 的派生输入 |
| `pending_start` | 注 E / 注 L（**只记下一轮，不改本轮目标**） |

**没有"第三处真源"**：如果 landing 需要的信息拿不到，说明某个字段该补，而不是就地再算一个临时变量。

## 4. 判决表

判决分两段，**顺序不许调换**：先定"这一轮算不算失败"，再（等条件成立后）定"下一轮怎么开始"。

### 4.1 第一段：进入判决（**不等干净**）

```
0. 本轮未创建任何被跟踪进程（had_procs == false） → 跳过 STOPPING，直接落终态：
      cause ∈ SELF_FAILURE_SET（EXEC_FAILED / START_FAILED / START_TIMEOUT）→ FAILED(*, SETTLED)
      cause 正常类（USER_STOP / MANAGER_SHUTDOWN / PART_OF_STOP / DEPENDENCY_LOST）→ STOPPED
1. 本轮创建过进程，且 cause ∈ SELF_FAILURE_SET
      → 立刻落 FAILED；cause 由结束事件定，子阶段与 clear_result 都由资源事实定
        （无残留 → SETTLED / OK；有残留 → TERMINATING，clear_result 留待收尾推进）
        ＊例外：exec 失败后如果停止命令本身也失败（进程可能已创建但 exec 状态未知），
          不得直接 SETTLED，必须按 STOPPING 阶段是否干净判定（见 FAILED.md 2.1）
2. 本轮创建过进程，cause 属正常类（含 DEPENDENCY_LOST）
      → 先进 STOPPING（cause 记下），由 clear_result 决定落点：
        OK → STOPPED；TIMEOUT → FAILED(STOP_TIMEOUT)；FAILED → FAILED(STOP_FAILED)
```

**第 1 行是第五态的全部意义**：失败判定不等清理。清理慢了、卡了、SIGKILL 打不动，状态如实是 `FAILED(TERMINATING)`，不会退化成"还在停止中"。

### 4.2 第二段：离开判决（`is_settled()` 是硬门）

```
0. is_settled() 为假                      → 不判，保持当前状态等下一个 PROCS_GONE
1. 当前是 FAILED 且子阶段转 SETTLED        → 只推子阶段，状态值不变（失败不会因干净而变 STOPPED）
2. stop_timed_out == true                 → 定案 FAILED(STOP_TIMEOUT)，子阶段 SETTLED
3. pending_start 存在                      → 兑现一次：STARTING(WAIT_DEPS)，attempt_gen++
4. sum(refs) > 0 且重启策略与预算允许      → STARTING(WAIT_RESTART)，attempt_gen++
5. 其余                                    → 停住：STOPPED（正常成因）或 FAILED(*, SETTLED)（失败成因）
```

**第 3 行和第 4 行都要过两道门**：`is_settled()`（本文件）与重启策略（`STATE.md` 6 节）。两道门不许合成一道——"清干净了"不代表"允许重启"，"允许重启"也不代表"旧实例已经消失"。

`cause` 由**结束事件类型**决定（`PROC_EXIT_OK`+0 → `EXIT_SUCCESS`；非 0 → `EXIT_FAILURE`；信号 → `SIGNAL`；依赖失效 → `DEPENDENCY_LOST`；受人指使 → `USER_STOP` / `PART_OF_STOP` / `MANAGER_SHUTDOWN`），**不许调用方传入**——那等于让"谁调的"决定"为什么结束"。`clear_result` 由停止路径的实测结果决定，二者**互不覆盖**。

`pending_start` 与重启策略同时成立时只起一轮：优先第 3 行，不额外退避，引用只记一次。

### 4.3 失败类的唯一清单

`SELF_FAILURE_SET = { EXIT_FAILURE, SIGNAL, START_TIMEOUT, EXEC_FAILED, START_FAILED, RESTART_EXHAUSTED }` ——**这是 `cause` 的集合**，只收"自身失败"这一类离开原因，`STOP_TIMEOUT` / `STOP_FAILED` **不在里面**（它们是 `clear_result` 的取值，不是离开原因，见 `STATE.md` 6 节）；**只在 `landing.c` 里定义一份**，别处一律引用（`--check` 的 `3`/`5`、`on-failure` 动作链、日志的 "failed" 字样都调它）。

## 5. 副作用也归它

落点之后的四件事必须和判决在同一处发生，否则又会长出第二份实现：

1. **审计**：一条记录，含 `cause`、`clear_result`、通知码、`attempt_gen`、证据（退出码或 exec errno）、`is_settled()` 结果、`pin` 状态；
2. **事件通知**：触发点是 **`satisfied` 由 true 变 false 的那一刻**（进 `STOPPING` 或 `FAILED` 都一样），不是"进入 `FAILED`"。三个互斥码：`SELF_FAILURE`（自身失败）、`DEPENDENCY_LOST`（依赖失效失去满足条件）、`PLANNED_STOP`（明确的停止请求）。**不许三码共用**，也**不许与 `clear_result` 做隐式映射**（`SELF_FAILURE` 不等于 `TERMINATING`，`DEPENDENCY_LOST` 可以最终落 `STOPPED`，`PLANNED_STOP` 也可能收尾超时），且**同一轮只发一次**（`STOPPING→FAILED(TERM)→SETTLED` 不重复）。
3. **依赖传播**：只在这里发一次，别处不许顺手补发；
4. **日志**：`log_service_stopped` 之类只在这里调一次，别的路径不许再打一条"已停止"。

## 6. 与 dinit 的差异（两处判据，必须写清）

dinit 的重启判据是 `desired_state == STARTED && !pinned_stopped`（`stopped()` 里），另一处是 `auto_restart` 模式匹配 `stop_reason`（`do_stop()` 里）。

我们用**派生期望态**，所以判据换成：

```
要重启  ⟺  is_settled()                      # 旧实例必须已经不在了
          ∧ sum(refs) > 0                    # 期望态为 STARTED
          ∧ !closing ∧ !stop_override ∧ !pin_stop
          ∧ 重启策略与预算允许
```

这不是换算法，是把 dinit 那两个分散判据合成一条式子——**因为我们的期望态是算出来的，本来就不该出现第二个判据**。

第二处差异：dinit 没有"失败但未收尾"的状态，它的清理失败（`TERMINATED_FAILED`）仍然只是一个 `stop_reason`。我们用 `FAILED(TERMINATING)` 如实表达，并因此必须付一个代价：**任何"起下一轮"的路径都要先问 `is_settled()`**，包括 `reset`（注 F 的一道门：只在 `FAILED(SETTLED)` 生效）。

## 7. 文件归属（不新增写者，只减）

| 文件 | 内容 | 行数上限 |
|---|---|---|
| `landing.c` | 第 4 节两张表 + 第 5 节副作用 + `SELF_FAILURE_SET` | ≤700，预计 200~300 |
| `state_table.c` | 事件 × 状态的合法性与拒绝（矩阵） | ≤700 |
| `transition.c` | **唯一**的 `state` 写者；调用 `landing`，自己不判落点 | ≤700 |
| `start.c` / `stop.c` | 动作：推进 / 清场 | 各 ≤700 |

`landing` 是 `transition` 的子模块，**不是第二个写者**：它产出"判决结果"，由 `transition` 落地。这样"状态只能由一个模块改写"（原则 2）仍然只有一个执行点。

## 8. 由本文件导出的测试

| 测试 | 必须观察到什么 |
|---|---|
| `PROCS_GONE` 时 `stop_timed_out` 真/假 | 真 → `FAILED(STOP_TIMEOUT, SETTLED)`；假 → 走第 3/4/5 行 |
| `STARTING` 半路退出，`had_procs=false` / `true` | false → 失败类落 `FAILED(*, SETTLED)`、正常类落 `STOPPED`；true → 立刻 `FAILED(TERMINATING)`，不许先等干净 |
| 进 `FAILED` / 进 `STOPPING` 时的通知 | `satisfied` false 的那一刻发，早于 `SETTLED`；`RUNNING→STOPPING` 那一格也有通知 |
| 清理完成后状态名 | 仍是 `FAILED`，只有子阶段变 `SETTLED`；`--check` 从 `5` 变 `3` |
| `FAILED(TERMINATING)` 期间收到 `start` + `reset` | `start` 排队、`reset` 拒绝；本轮清理目标与 `desired_state` 未变 |
| `is_settled()` 为假时任何"起下一轮"的尝试 | 一律不发生：既不起实例，也不落 `STOPPED` |
| 落点同时 `pending_start` 与重启策略都成立 | 只起一轮，按 `pending_start`，不额外退避 |
| `pin_stop` 为真时落点 | `pin_stop` 不被清除；随后 `start` 回 `PINNEDSTOPPED` |
| `STOPPING` 期间主进程异常退出 | `cause` 不变（仍 `PLANNED_STOP`/`DEPENDENCY_LOST`），只写 `last_exit_status` 与审计；通知不重发 |
| settled 由回调与扫描同时发现 | 子阶段跃迁一次、决算一次（兑现/落点只做一次）、通知零次 |
| `STARTING` 收到被拒的 `stop` 后启动失败 | `cause` 是失败事件、**通知不发**（从未 `RUNNING`）、无 `pending_start` |
| 启动失败后 `desired_state == STARTED` | 停在 `FAILED`，不进退避重试；重启只能经 `reset` |
| 决算中断（状态已 `SETTLED`、决算未完成） | 不得出现"已 settled 但无决算"的终局；补决算与重复决算都必须由代际标志排除 |
| `pending_start` 兑现 | 与 `reset` 用同一门槛，同一提交内开新一轮，只开一次 |
| `closing` 中落点 | `cause=MANAGER_SHUTDOWN`，`refs` 一份未动，`pending_start` 撤销 |
| 任意落点 | 审计恰好一条、日志恰好一条"已停止"、依赖传播恰好一次 |
| 全局不变量 | `landing` 之外没有任何代码写 `state` / `cause` / `clear_result` / `last_exit_status`（CI 用 grep 检查） |

最后一条是这份文件真正的价值：**它把一个架构承诺变成了可自动检查的条件**——`state` 的赋值只许出现在 `transition.c` 的一处，`cause` / `clear_result` 的赋值只许出现在 `landing.c` 的一处。
