# PRINCIPLES.md — 可被引用的条文

编号**稳定不变**（文档之间互相引用时写"原则 N"）。新增条文只能追加在末尾，不许重排。

## 一、状态模型

1. **五个存储态**（`STOPPED/STARTING/RUNNING/STOPPING/FAILED`）是上限，不增不减。`FAILED` 是真状态，不是视图、不是标签，有独立进入条件（异常结束）与独立出门条件（先 `is_settled()` 再外部请求）。
2. 主状态只能由 `transition.c` 改写；终态记录（`terminal.cause`、`terminal.clear_result` 等）只能由落点 `landing.c` 改写。任何其它路径都是 bug，CI 用 grep 检查。
3. 子阶段只审计，不决策；主状态切换即清零。
4. 两个终态的干净要求不同：`STOPPED` 必须 `is_settled()`（无进程、cgroup 空、无在途动作、无延迟任务）；`FAILED` **允许带残留**，但必须能回答"收干净了没有"。
5. **超时不是干净。** 没有任何路径可以靠超时伪造收尾；超时后清不掉的落 `FAILED(TERMINATING)`，停在 `STOP_FAILED`，不许落成 `STOPPED`。
6. 终态只由外部请求离开；时间不许（`timer-restart-failed` 除外）。`FAILED` 的离开必须先 `is_settled()`：未收干净时只排队，不兑现。

## 二、终态与证据

7. `reset` 清失败、不清历史；**但只在 `FAILED(SETTLED)` 生效**（原则 25）。`milestone_reached` 只由配置重载原子清零。
8. 终态里 `cause` 不被覆盖：它在离开可用状态的那一刻定稿，**清理完成、子阶段转 `SETTLED` 都不改它**。`clear_result` 只由停止路径的实测结果推进。唯一例外是 `reset`（把 `cause` 写成 `CLEARED`）。时间戳只在状态真正变化时写一次。
9. **没有新的进程退出，就不许覆盖 `last_exit_status`**；exec 错误另立 `last_exec_error`。
10. `satisfied` 是当前可用性，`milestone_reached` 是历史达成；两者都不可直接写。
11. `depends-on` 看 `satisfied`，`depends-ms` 看 `milestone_reached`；不共用返回值。
12. `desired_state` 由公式推出（不学 dinit 做成可写字段，避免两个真源）；`closing` 与 `stop_override` 改写期望态，`pin` **不改写期望态，只封住转换**；关闭期间 `refs` 只减不增。

## 三、依赖、引用与停止

13. `ACTIVATION` 是 HOLD 语义，释放点只能是**该轮生命周期结束**；`socket_refs` 按对象计、幂等；被拒的激活立即释放。早放必抖，晚放必永不停。
14. `part-of` 不产生启动引用；`INTERNAL` 只许两个来源。
15. 代际分三类，各校验各的；socket 事件只看 `resource_gen`，不看 `attempt_gen`。
16. **"请求是否受理"与"是否发生状态转换"是两件独立的事**。被拒绝的请求：不入账引用、不改 `state`/`phase`/`cause`/`clear_result`/时间戳/生命周期/退出证据，只写一条拒绝审计（来源、代际、原因）。被受理的请求照 10.2 增减引用，即使它不产生任何状态转换（幂等）。把这两件事混成一句"零副作用"，必然丢掉该减的那一份引用。
17. `closing` 之后全系统不可再激活；关机不允许声称"全部干净停止"。
18. **任何 `FAILED` 必须带可追溯的失败原因与对应证据**。只有发生过真实进程退出时，才要求存在 `last_exit_status`（配 `has_exit_status`）；exec 失败、启动超时等**从未创建进程**的情形，证据是 `last_exec_error` 或超时记录，不是退出码。任何情形都**不许编造退出码**。

## 四、请求与拒绝

19. 停止有五个来源、五条路径：手动（`stop_override`）、依赖失效（`DEPENDENCY_LOST`）、父级停止（`PART_OF_STOP` + `pin_stop`）、引用归零（`INTERNAL_RELEASE` 及激活释放的求和）、关机（`MANAGER_SHUTDOWN`）。**只有手动来源能写 `stop_override`**；不许把它们压成一条优先级阶梯。
20. `INTERNAL` 只能由持有者经 `INTERNAL_RELEASE` 释放；`MANAGER_SHUTDOWN` 是管理器级停止，不得复用用户手动停止规则，也不得被 `refuse-manual-stop` 挡住。
21. 停止期间受理的启动意图**不是垃圾**：它要么在 `is_settled()` 之后兑现，要么明确作废并留下痕迹；**不许无声消失**，也不许在旧实例消失之前兑现，更不许因它的到来而中断本轮清理（原则 24）。
22. `pin` 不是"意思变了"，而是"意思没变、暂时不执行"：`pin_stop` 让期望态 `STARTED` 也拒绝启动，`pin_start` 让期望态 `STOPPED` 也拒绝停止，`dept_pin_start` 沿 `depends-on` 传递。解除只有四条路径——`unpin`、`start --unpin`、`part-of` 父级重启的配对解除、关机强解；**没有"需求到达自动解除"**。`--force` 改得了期望态，改不了 `pin`。

## 五、路线约束

23. **不另造机制**：新概念先问 dinit 有没有（10.9 那张表），有就用它的名字和语义；没有才写新增理由。目前真正新增的是 `ACTIVATION`、`INTERNAL`、`closing` 三项，加上 `FAILED` **第五存储态**与 `is_settled()`——理由：dinit 把失败塞进 `stop_reason`，没有"已失效但未收尾"的表达。

## 六、第五态的两本账（`FAILED` 之后追加）

24. **`pending_start` 只记下一轮，不改本轮。** `FAILED(TERMINATING)`（以及 `STOPPING`）期间收到启动请求，只做两件事：入账引用、置 `pending_start`。**禁止**把本轮 `desired_state` 改成 `STARTED`、取消或缩短正在进行的终止与回收、恢复旧实例、提前创建新实例。当前轮清理与下一轮请求必须分账，否则"start 一下就把清理停掉"直接造出"上一轮残留与下一轮并存"。 **排队不携带授权**：`pending_start` 不是启动许可，它兑现的那一步必须显式再走一遍 `is_settled()` 与 `reset` 门槛（`FAILED(SETTLED)`），与"先 `reset` 再启动"是同一条路。
25. **`reset` 只有一道门。** 普通 `reset` 只在 `FAILED(SETTLED)` 生效（`cause=CLEARED` → `STOPPED`）；`FAILED(TERMINATING)` 期间一律拒绝并写审计。**`reset --force` 不许伪造 `STOPPED`**：状态说停干净了而系统里还有它名下的活动资源，是根本矛盾（后续会并发新实例、旧进程继续用资源、旧事件污染新一轮）。人工接管的语义未定义前，`--force` 一律拒绝。
26. **`is_settled()` 是唯一的"本轮完了没有"判据。** 任何"起下一轮"的动作都要同时过两道门：`is_settled()` 与重启策略与预算。`attempt_gen` 只在真正开新实例时递增（进 `WAIT_DEPS` / `WAIT_RESTART`）；收请求、超时、子阶段转 `SETTLED` 都不递增。

27. **落点由两个维度决定，不许把一个编码成另一个。** 维度一：`terminal.cause`（为什么离开可用状态：正常 / 依赖失效 / 自身失败）；维度二：`terminal.clear_result`（这一轮收尾干不干净：`OK` / `TIMEOUT` / `FAILED`）。自身失败类 → 直接 `FAILED(TERMINATING)`；正常类（**含 `DEPENDENCY_LOST`**）→ 先进 `STOPPING`，由 `clear_result` 决定落 `STOPPED` 还是 `FAILED`。`DEPENDENCY_LOST` 直接写 `FAILED` 是禁止写法。
28. **依赖通知绑定 `satisfied` 由 true 变 false 的那一刻**，不绑定"进入 `FAILED`"。`RUNNING → STOPPING` 时服务已不再满足依赖条件，通知必须当场发出；`FAILED(TERMINATING)` 也不许因"还在清理"而延后。通知码三档互斥（`SELF_FAILURE` / `DEPENDENCY_LOST` / `PLANNED_STOP`），不许共用，也不许与 `clear_result` 做隐式映射；**同一轮生命周期内 `satisfied` 翻转只触发一次通知**，`STOPPING → FAILED(TERMINATING) → FAILED(SETTLED)` 不重复。
29. **人工接管不得复用 `STOPPED`。** 残留资源的所有权转移、新旧实例隔离、此后是否允许重启，三条语义未定义前，任何"强制"动作都只能拒绝；定义之后也只许新增独立的接管状态/动作，不许把"还没清干净"说成"已经停了"。

30. **通知语义、终止原因、清理结果、最终状态四个维度相互独立。** 通知码回答"对依赖者发布什么"（`SELF_FAILURE` / `DEPENDENCY_LOST` / `PLANNED_STOP`，互斥、无隐式映射）；`terminal.cause` 回答"本轮为什么离开"；`terminal.clear_result` 回答"本轮清理结果如何"；最终状态回答"当前生命周期处于什么状态"。**不许让其中一个字段替代另外三个**，也不许把 `SETTLED` 读成"这一轮所有操作都成功"——它只说本轮资源清理完成。
