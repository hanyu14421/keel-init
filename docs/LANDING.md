# LANDING.md — 落点判定：终态只由一个地方写

这份文件只解决一件事：**一个实例结束之后，谁来决定"落到哪、`reason` 是什么、还起不起下一轮"**。

答案是：**一个函数、一张表，不许多处各判一遍。**

## 1. 问题在 dinit 里是什么样

dinit 的落点判定散在三个函数里，每处各写了其中一部分：

| 位置 | 里面混着的东西 |
|---|---|
| `service.cc:133 stopped()` | 控制台归还、`force_stop=false`、`bool will_restart = desired_state==STARTED && !pinned_stopped`、断软依赖、通知依赖者、重启则改走 `initiate_start()`、否则清 `start_explicit` / `service_inactive()`、写日志、`start_on_completion` 链、`notify_listeners(STOPPED)` |
| `service.cc:579 failed_to_start()` | 期望态压 `STOPPED`、退控制台、清 `start_explicit`、取消依赖者的启动、记 `stop_reason` |
| `service.cc:726 do_stop()` | 再判一次要不要自动重启（`desired_state==STARTED` 且 `auto_restart` 模式匹配 `stop_reason`）、决定 `keep_soft_links`、决定要不要 `stop_dependents()`、处理 `STARTING` 的中断 |

后果很具体：**"要不要重启"这个判断存在两处独立实现**（`stopped()` 里一个表达式、`do_stop()` 里一段 if 链），两者判据不完全一致；`stop_reason` 在三个函数里各写各的。这正是"重启限流有慢速崩溃循环漏洞"那类问题的土壤——不是算法错，是判据分叉。

我们的做法：**把这些全部收进 landing，start / stop 两条路径都不许自己写终态。**

## 2. 三条路径的分工

| 路径 | 只负责 | 明确不许做 |
|---|---|---|
| **start 路径**（`START_REQ` / `DEPS_READY` / `EXEC_STARTED` / `READY` / `START_TIMEOUT` / 重启到期） | 把单元往前推，或**放弃**这次尝试（发一个"本轮结束"的输入给 landing） | 不写 `state`、不写 `reason`、不写 `last_exit_status`、不清 `pending_start`、不清 `pin` |
| **stop 路径**（`STOP_REQ` / `PART_OF_STOP` / `MANAGER_SHUTDOWN` / 信号与清理） | 发信号、等进程排空、产生 `PROCS_GONE` | 同上；也不许因为"已经发完 SIGKILL"就自认结束 |
| **landing** | 决定 `state=STOPPED`、写 `reason` 与退出证据、决定"继续下一轮还是停在这"、发副作用（审计 / 事件通知 / 依赖传播） | 不做进程操作、不发信号、不动引用账 |

一句话：**start 与 stop 是"动作"，landing 是"判决"。动作不许判决。**

## 3. landing 的输入（全部只读既有字段）

不许为它新增任何"影子状态"。输入就是这些：

| 输入 | 来源 |
|---|---|
| 触发本轮的结束事件类型 | 事件本身（`PROC_EXIT_*`、`EXEC_FAILED`、`START_TIMEOUT`、`PROCS_GONE`、`DEPS_FAILED`、`PART_OF_STOP`…） |
| `state` / `phase` | 现有字段 |
| `had_procs`（本轮是否真的创建过进程） | 4.6 的门禁字段 |
| `main_gone` / `pgid`（整组是否清空） | 4.1：主进程收尸 ≠ 服务结束，整组还有活成员就不是落点 |
| `terminal.has_exit_status` / `terminal.last_exit_status` | 4.8，**只记主进程真实 wait 状态**；终态记录组只由本文件写 |
| `stop_timed_out` / `quarantined` | 4.4，两者都**不是**终态记录组：超时事实由停止路径在 `STOPPING` 里写（落点只读），`quarantined` 是 `STOPPING` 的标签 |
| 重启预算（已试次数、退避档位、策略） | 现有 |
| `sum(refs)`、`closing`、`stop_override`、`pin_stop` | 10.1 的派生输入 |
| `pending_start` | 注 E |

**没有"第三处真源"**：如果 landing 需要的信息拿不到，说明某个字段该补，而不是就地再算一个临时变量。

## 4. 判决顺序（一张表，不许改序）

```
0. 前提：本轮必须已经"干净"（无进程、cgroup 空、无在途动作）；不干净就不是落点，是 STOPPING。
1. quarantined 仍在                                    → 不落点（保持 STOPPING，只记事实）
2. stop_timed_out == true                              → 落 STOPPED(STOP_TIMEOUT)（视图 FAILED）
                                                         然后按 refs 决定是否立刻转 STARTING
3. pending_start 存在                                   → 不落停，转 STARTING(WAIT_DEPS)
4. sum(refs) > 0 且重启策略判要重启                       → 转 STARTING(WAIT_RESTART)
5. 其余                                                 → 落 STOPPED，reason 由本轮结束事件定
```

第 5 行的具体 `reason` 由**结束事件的类型**决定（`PROC_EXIT_OK` + 0 → `EXIT_SUCCESS`；非 0 → `EXIT_FAILURE`；信号 → `SIGNAL`；依赖失效 → `DEPENDENCY_LOST`；受人指使 → `USER_STOP` / `PART_OF_STOP` / `MANAGER_SHUTDOWN`），**不许由调用方传一个 reason 进来**——那等于让"谁调的"决定"为什么结束"，是最容易骗过审计的写法。

## 5. 副作用也归它

落点之后的三件事必须和判决在同一个地方发生，否则又会长出第二份实现：

1. **审计**：一条记录，含 `reason`、`attempt_gen`、证据（退出码或 exec errno）、是否带 `quarantined` / `pin`；
2. **事件通知**（`STOPPED` / `FAILED` 视图变化）与依赖传播（`DEPENDENCY_LOST` 给依赖者）；
3. **日志**：`log_service_stopped` 之类只在这里调一次，别的路径不许再打一条"已停止"。

## 6. 与 dinit 的差异（只有一处判据，必须写清）

dinit 的重启判据是 `desired_state == STARTED && !pinned_stopped`（`stopped()` 里），另一处是 `auto_restart` 模式匹配 `stop_reason`（`do_stop()` 里）。

我们用**派生期望态**，所以判据换成：

```
要重启  ⟺  sum(refs) > 0            # 期望态为 STARTED
          ∧ !closing ∧ !stop_override ∧ !pin_stop
          ∧ 重启策略与预算允许
```

这不是换算法，是把 dinit 那两个分散判据合成一条式子——**因为我们的期望态是算出来的，本来就不该再出现第二个判据。**

## 7. 文件归属（不新增写者，只减）

| 文件 | 内容 | 行数上限 |
|---|---|---|
| `landing.c` | 第 4 节那张表 + 第 5 节副作用 | ≤700，预计 200~300 |
| `state_table.c` | 事件 × 状态的合法性与拒绝（矩阵） | ≤700 |
| `transition.c` | **唯一**的 `state` 写者；调用 `landing`，自己不判落点 | ≤700 |
| `start.c` / `stop.c` | 动作：推进 / 清场 | 各 ≤700 |

`landing` 是 `transition` 的子模块，**不是第二个写者**：它产出"判决结果"，由 `transition` 落地。这样"状态只能由一个模块改写"（原则 2）仍然只有一个执行点。

## 8. 由本文件导出的测试

| 测试 | 必须观察到什么 |
|---|---|
| 同一事件两种输入：`PROCS_GONE` 时 `stop_timed_out` 真/假 | 真 → `STOPPED(STOP_TIMEOUT)`；假 → 走第 3/4/5 行 |
| `STARTING` 半路退出，本轮 `had_procs=false` / `true` | false → 直接落点（无需清理）；true → 必须先 `STOPPING` |
| 落点同时 `pending_start` 与重启策略都成立 | 只起一轮，按 `pending_start`，不额外退避 |
| `pin_stop` 为真时落点 | 落 `STOPPED`，`pin_stop` 不被清除；随后 `start` 回 `PINNEDSTOPPED` |
| `closing` 中落点 | `reason=MANAGER_SHUTDOWN`，`refs` 一份未动 |
| 任意落点 | 审计恰好一条、日志恰好一条"已停止"、依赖传播恰好一次 |
| 全局不变量 | `landing` 之外没有任何代码写 `state` / `reason` / `last_exit_status`（可用 grep 在 CI 里做） |

最后一条是这份文件真正的价值：**它把一个架构承诺变成了可自动检查的条件**——`state` 的赋值只许出现在 `transition.c` 的一处，`reason` 的赋值只许出现在 `landing.c` 的一处。
