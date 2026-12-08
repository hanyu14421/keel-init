# PRINCIPLES.md — 可被引用的条文

编号**稳定不变**（文档之间互相引用时写"原则 N"）。新增条文只能追加在末尾，不许重排。

## 一、状态模型

1. **四个存储态**（`STOPPED/STARTING/RUNNING/STOPPING`）+ **一个派生视图**（`FAILED`）是上限，不增不减。视图不是存储态：它没有自己的转换、不新增列，判定只走 `is_failed()`。
2. 主状态只能由 `transition.c` 改写；终态记录（`terminal.reason` 等）只能由落点 `landing.c` 改写。任何其它路径都是 bug，CI 用 grep 检查。
3. 子阶段只审计，不决策；主状态切换即清零。
4. 终态必须"干净"进入：无进程、cgroup 空、无在途动作。
5. **超时不是干净。** 没有任何路径可以靠超时伪造终态；清不掉的落 `STOPPING (quarantined)`。
6. 终态只由外部请求离开；时间不许（`timer-restart-failed` 除外）。

## 二、终态与证据

7. `reset` 清失败、不清历史；`milestone_reached` 只由配置重载原子清零。
8. 终态里 `reason` 不被覆盖；唯一例外是 `reset`（`CLEARED`）。时间戳只在状态真正变化时写一次。
9. **没有新的进程退出，就不许覆盖 `last_exit_status`**；exec 错误另立 `last_exec_error`。
10. `satisfied` 是当前可用性，`milestone_reached` 是历史达成；两者都不可直接写。
11. `depends-on` 看 `satisfied`，`depends-ms` 看 `milestone_reached`；不共用返回值。
12. `desired_state` 由公式推出（不学 dinit 做成可写字段，避免两个真源）；`closing` 与 `stop_override` 改写期望态，`pin` **不改写期望态，只封住转换**；关闭期间 `refs` 只减不增。

## 三、依赖、引用与停止

13. `ACTIVATION` 是 HOLD 语义，释放点只能是**该轮生命周期结束**；`socket_refs` 按对象计、幂等；被拒的激活立即释放。早放必抖，晚放必永不停。
14. `part-of` 不产生启动引用；`INTERNAL` 只许两个来源。
15. 代际分三类，各校验各的；socket 事件只看 `resource_gen`，不看 `attempt_gen`。
16. **"请求是否受理"与"是否发生状态转换"是两件独立的事**。被拒绝的请求：不入账引用、不改 `state`/`phase`/`reason`/时间戳/生命周期/退出证据，只写一条拒绝审计（来源、代际、原因）。被受理的请求照 10.2 增减引用，即使它不产生任何状态转换（幂等）。把这两件事混成一句"零副作用"，必然丢掉该减的那一份引用。
17. `closing` 之后全系统不可再激活；关机不允许声称"全部干净停止"。
18. **任何 `FAILED` 必须带可追溯的失败原因与对应证据**。只有发生过真实进程退出时，才要求存在 `last_exit_status`（配 `has_exit_status`）；exec 失败、启动超时等**从未创建进程**的情形，证据是 `last_exec_error` 或超时记录，不是退出码。任何情形都**不许编造退出码**。

## 四、请求与拒绝

19. 停止有五个来源、五条路径：手动（`stop_override`）、依赖失效（`DEPENDENCY_LOST`）、父级停止（`PART_OF_STOP` + `pin_stop`）、引用归零（`INTERNAL_RELEASE` 及激活释放的求和）、关机（`MANAGER_SHUTDOWN`）。**只有手动来源能写 `stop_override`**；不许把它们压成一条优先级阶梯。
20. `INTERNAL` 只能由持有者经 `INTERNAL_RELEASE` 释放；`MANAGER_SHUTDOWN` 是管理器级停止，不得复用用户手动停止规则，也不得被 `refuse-manual-stop` 挡住。
21. 停止期间受理的启动意图**不是垃圾**：它要么在清理完成后兑现，要么明确作废并留下痕迹；**不许无声消失**，也不许在旧实例消失之前兑现。
22. `pin` 不是"意思变了"，而是"意思没变、暂时不执行"：`pin_stop` 让期望态 `STARTED` 也拒绝启动，`pin_start` 让期望态 `STOPPED` 也拒绝停止，`dept_pin_start` 沿 `depends-on` 传递。解除只有四条路径——`unpin`、`start --unpin`、`part-of` 父级重启的配对解除、关机强解；**没有"需求到达自动解除"**。`--force` 改得了期望态，改不了 `pin`。

## 五、路线约束

23. **不另造机制**：新概念先问 dinit 有没有（10.9 那张表），有就用它的名字和语义；没有才写新增理由。目前真正新增的只有 `ACTIVATION`、`INTERNAL`、`closing` 三项，加上 `FAILED` 这个**派生视图**（不算存储态）。

