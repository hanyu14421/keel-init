# STATE.md — 单元状态模型

本文定义 `keel-init` 里"一个单元处于什么状态"的全部语义。它回答四个问题：

1. 状态有哪些，每个状态的**判定条件**是什么；
2. 状态怎么变，谁有权让它变；
3. 进入状态时留下什么证据，证据**什么时候被覆盖**；
4. 依赖者怎么判断一个单元"够不够用"。

**本文是唯一的状态权威。** `transition.c` 之外任何代码、任何请求处理、任何激活源、任何 ctl 命令，**都不许直接写 `state`**。

本文不出现"job"这个概念：所有外部意图统一称为**请求（request）**，所有异步通知统一称为**事件（event）**，两者都只能通过 `transition` 入口生效。

---

## 1. 主状态：五个，不再增加

```
STOPPED   STARTING   RUNNING   STOPPING   FAILED
```

这五个是**互斥的主状态**，同一时刻只能有一个。它们描述**单元自身生命周期推进到哪一步**，不描述别的事情。

任何"看起来像状态"的东西都必须落在下面几类之一，**不许扩主状态**：

| 想表达的东西 | 落到哪里 |
|---|---|
| 走到了哪一步 | 子阶段（第 3 节，仅审计，不参与决策） |
| 为什么停下来 | `reason`（第 6 节，历史维度） |
| 依赖者此刻能不能用它 | `satisfied`（第 5.2 节，当前派生） |
| 依赖者历史上是否曾经达成 | `milestone_reached`（第 5.3 节，历史事实） |
| 清理不下去、杀不掉 | `quarantined`（第 4.4 节，只读标签，不是状态） |
| 谁在要求它运行 | `refs` 引用计数（第 10 节） |

这条是硬约束：主状态膨胀到十几个，矩阵就穷举不完，穷举不完就测不完，测不完就不可信。

---

## 2. 每个状态的定义

| 状态 | 含义 | 判定条件（全部满足才算） |
|---|---|---|
| `STOPPED` | 没有在运行，且没有任何内部动作在推进（进程维度） | 无存活进程、cgroup 空（若启用）、无未完成的生命周期动作、无待处理延迟任务（重启定时器与停止超时器均已撤销） |
| `STARTING` | 正在从静止走向可服务 | 有合法启动意图，已进入启动流程（等依赖 / 等控制台 / 重启延时 / 执行 exec / 等就绪通知 任一阶段） |
| `RUNNING` | 已可服务 | 启动流程已完成且未被中断。**"进程还活着"不等于 `RUNNING`**：就绪型服务以就绪信号为准；`accept=yes` 父服务本身永远不报 `RUNNING`（监听者身份属于 socket 对象） |
| `STOPPING` | 正在从运行走向静止 | 已下停止意图，正在发信号 / 杀进程组 / 等 cgroup 排空 任一阶段 |
| `FAILED` | 启动失败或运行中败退，且不再自动重试 | 曾进入启动流程但未能完成，或运行中异常退出且重启策略已判耗尽；重启循环已终止，无待处理定时器 |

`STOPPED` 与 `FAILED` 是**终态**，语义见第 4 节。

**关于 `STOPPED` 的边界**：`STOPPED` 的判定只看**进程维度**。socket 仍 `LISTENING`、timer 仍 `ARMED` 完全允许——它们属于资源对象，不属于单元生命周期（第 9 节）。资源对象还在工作绝不阻止单元进入 `STOPPED`。

---

## 3. 子阶段：只许审计，不许决策

```
STARTING 侧  WAIT_DEPS   WAIT_CONSOLE   WAIT_RESTART   EXEC   WAIT_READY
STOPPING 侧  SIGTERM_SENT   SIGKILL_SENT   WAIT_PROCS_GONE
```

三条铁律：

1. 子阶段**只在对应主状态内有效**；主状态一变，子阶段**强制清零**。
2. 决策看主状态，**严禁 `if (phase == ...)` 决定行为**。子阶段只进 `keel-ctl status` 输出与日志。
3. `WAIT_RESTART` 表示"重启延时计时中"，主状态仍是 `STARTING`。这条是刻意选的：**对外不报 `RUNNING`，也不报 `STOPPED`**——报 `RUNNING` 是我们批评 dinit 的那个漂移窗口，报 `STOPPED` 会让依赖者误以为任务结束。

---

## 4. 终态语义

终态只有两个：`STOPPED`、`FAILED`。`RUNNING` 是**稳定态**但不是终态——它随时可被事件打断。

### 4.1 进入终态的条件（"干净"前提，不可放宽）

落终态必须同时满足：无存活进程、cgroup 已空（若启用）、无正在执行的生命周期动作、无待处理的内部延迟任务。

**推论一：不许 `RUNNING → FAILED` 直跳。** 运行中异常退出，一律先过 `STOPPING` 清干净，再落 `FAILED`。唯一例外：

```
STARTING → FAILED   仅限 exec 从未成功（根本没有进程可清）
```

**推论二：没有任何路径可以靠"超时"伪造终态。** 超时只意味着"停止等待"，不意味着"清理完成"。死掉的进程不会因为等够了时间就变成不存在——见 4.4。

### 4.2 终态只由外部请求离开

| 来源 | 能否离开终态 |
|---|---|
| 手动 `keel-ctl start` | 能 |
| `depends-on` 硬依赖激活 | 能 |
| socket 连接到达 | 能 |
| timer 到期 | **默认不能**（见下） |
| 内部请求（target 拉起等） | 能 |
| `keel-ctl reset` | 能，但它**不启动**任何东西 |

**`reset` 的正确定位**：唯一**不伴随启动**的失败状态显式清除操作。它把 `reason` 置为 `CLEARED`、清重启计数与退避状态；**不清** `milestone_reached`，**不清** `last_exit_status`。

`reset` 是**唯一被允许覆盖 `reason` 的动作**（4.5 的"终态不覆盖 `reason`"有一处显式例外，就是它）：因为这是用户主动发起的"我不再看这次失败了"，且必然写审计。除它之外没有任何路径能改写终态 `reason`。

**新的合法启动请求**可以直接开始新一轮生命周期，无需先 `reset`；但**不擦除上一轮失败证据**。于是"能重新拉起"与"reset 是唯一入口"不冲突：前者恢复运行，后者恢复遗忘。

**timer 为什么默认不能拉起 `FAILED`**：timer 到期是**按时间自动发生**的，它等价于"自动重试"。而 `FAILED` 的全部含义就是"自动重试已判定耗尽"。让 timer 把失败服务按点拉起，等于绕过 restart-limit 的全部保护，退化成一分钟一次的崩溃循环。例外需显式开关：

```
timer-restart-failed = false      # 默认；true 才允许 timer 触发清除 FAILED
```

socket 与 timer 的区别正在这里：**socket 连接到达是外部真实需求，timer 到期只是时钟走动**。

### 4.3 明确禁止的两种"复活"

- **已判耗尽的自动重启流程不许偷偷续命**：进入 `FAILED` 后重启计数与退避冻结。
- **旧实例的事件不许作用在新实例上**：见 4.6。

### 4.4 停止超时：`PROCS_GONE` 是唯一出口

`SIGKILL` 之后等进程排空（有 cgroup 时以 cgroup `populated 0` 为准，无 cgroup 时以收尸到进程集合为空为准）必须有兜底超时（`stop-timeout`，默认 10s）。

**超时本身不做状态转换**，它只做两件事：

1. 记录事实 `stop_timed_out = true`（并写审计）；
2. 看一眼进程集合：**仍有存活进程 → 置 `quarantined = true`**（拒绝一切启动请求，`satisfied = false`）；**进程已空 → 什么都不做，等 `PROCS_GONE`**。

于是 `STOPPING` 的出口只有一个：

| 到达 `PROCS_GONE` 时的情形 | 落点 |
|---|---|
| `stop_timed_out == false` | 按注 E 的正常优先级（`pending_start` > 重启策略 > 终态） |
| `stop_timed_out == true` | `FAILED(STOP_TIMEOUT)` —— 超时事实已被记下，这里才落终态 |
| `quarantined == true` 且进程集合重新为空 | `FAILED(STOP_TIMEOUT)`，`quarantined` 随之清除 |

**这样两条规则不再冲突**：`STOP_TIMEOUT` 不是"出口"，它只是"记录 + 决定要不要隔离"；真正把单元送进终态的永远是 `PROCS_GONE`。超时后进程才慢慢消失的情形也因此自然正确——落 `FAILED(STOP_TIMEOUT)`，而不是落成"正常停止"。

`quarantined` 是**只读标签，不是第六个状态**，挂在 `STOPPING` 上，表示"管理器已经没有手段让它干净结束"。

`quarantined` 的语义：

- **`satisfied = false`**：依赖者立刻按依赖失效处理（硬依赖者 `DEPENDENCY_LOST` 停止）；
- 该单元的一切启动请求**拒绝**（旧实例没清干净，不能再起第二份）；
- `keel-ctl status` 显示 `STOPPING (quarantined)` 并给出残留 PID 与 cgroup 列表；
- `--check` 返回码为 `5`（第 11 节）。

停止尝试**不再自动重试**（重试只是把日志刷满）。离开 `quarantined` 只有两条路：残留进程自己消失（走 `PROCS_GONE`，落 `FAILED(STOP_TIMEOUT)`）、或整机重启。`reset --force` **不能**清掉它（见 8.4）。

**这条的意义**：状态机可以因为极端故障"走不完"，但它**不许说谎**。

### 4.5 终态里 `reason` 不被覆盖，时间戳只记一次

- `last_transition_time` 在**主状态实际变化时写一次**。"进入终态"本身是一次状态变化，当然会写——这里不矛盾。
- 进入终态**之后**，收到同向或无关事件：不刷新时间戳、不改 `reason`、不重复写审计、不改 `last_exit_status`（纯空操作）。

否则 `FAILED(EXIT_FAILURE)` 之后来一条 `USER_STOP`，真实失败原因当场被洗掉。

### 4.6 三类代际，各校验各的

一个笼统的 `generation` 是错的：它会把"资源跨实例存活"和"实例与进程绑定"混成一件事。

| 代际 | 何时递增 | 校验哪些事件 |
|---|---|---|
| `attempt_gen` | 每次**开始一次新的进程创建尝试**：(a) 进入 `STARTING` 时一次；(b) 重启延时结束、重新开始启动时再一次 | 进程退出、就绪通知、启动超时、停止超时——属于该轮尝试的一切 |
| `resource_gen` | 每次资源对象**重新 bind / 重新 arm** | 连接到达、定时到期、bind 结果——属于资源对象自身的一切 |
| `config_gen` | 每次配置重载 | 配置回调、重载过程中产生的延迟动作 |

**关键点：socket 在服务 `FAILED` 后仍保持监听，它属于单元级资源，生命周期跨越服务实例。** 连接事件只校验 `resource_gen`，**不校验 `attempt_gen`**。否则服务失败一次、尝试代际加一，之后所有新连接都被当旧事件丢掉。

**`attempt_gen` 的语义是"尝试"，不是"进程实例"**，这一点必须说清：在 `WAIT_DEPS` 阶段被 `DEPS_FAILED` 取消的启动，从未创建过进程，但它的 `attempt_gen` **照样已经递增过**。这是有意的——**那一轮尝试已经作废，任何声称属于它的迟到事件（比如某个早已放弃的 fork 的完成通知）都必须被丢弃**。只有"从未进行过尝试"才不递增；"尝试过但没成功"照样递增。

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
| 单元在超时内干净停止 | 落 `STOPPED`，`reason = MANAGER_SHUTDOWN` |
| 单元清理不下去（4.4） | 保持 `STOPPING (quarantined)`，**如实记录**，关机流程继续 |

**管理器不得声称"所有单元已干净停止"。** 存在 `quarantined` 单元时，日志与退出码必须体现"关机带着未清理单元完成"。

### 4.8 失败证据的覆盖：`last_exit_status` 不许被不存在的退出码污染

| 终结方式 | `reason` | `last_exit_status` | `last_exec_error` |
|---|---|---|---|
| 进程正常退出 | `EXIT_SUCCESS` | 更新为退出码 | 不变 |
| 进程非 0 退出 | `EXIT_FAILURE` | 更新为退出码 | 不变 |
| 进程被信号杀死 | `SIGNAL` | 更新为信号号 | 不变 |
| **exec 失败（从未创建进程）** | `EXEC_FAILED` | **不变，保留上一轮真实证据** | 记录 exec 的 errno |
| 启动超时（无进程） | `START_TIMEOUT` | **不变** | 不变 |
| 停止超时 | `STOP_TIMEOUT` | **不变** | 不变 |
| reset | `CLEARED` | **不变**（证据保留） | 不变 |

**核心一条：没有新的进程退出，就不许覆盖 `last_exit_status`。** 否则会出现"`FAILED(EXEC_FAILED)` 却带着上一轮的退出码 0"，等于用不存在的新证据覆盖真实历史。exec 的错误另立 `last_exec_error`。

**`last_exit_status` 允许"空"**，并且必须有一个 `has_exit_status` 布尔与之配对。原因很实在：首次启动就 exec 失败时，这个单元**从未有过退出码**——此时 `last_exit_status = 0` 会被读成"正常退出"。用一个显式的 `has_exit_status = false` 表示"从未有过真实退出"，比给它填 0 或填 -1 都诚实。

于是"失败必须可追溯"这条要按**证据类型**分别要求，而不是一律要求退出码（见 12 条原则第 18 条）。

历史失败由 `last_failure` 单独承载；`reason` / `last_exit_status` 的覆盖时机是"新一轮走到**新的终态**时"。

---

## 5. `satisfied` 与 `milestone_reached`

### 5.1 为什么必须分开

依赖者问两个不同的问题：**"我现在能用它吗？"**（`satisfied`）与**"它曾经达成过吗？"**（`milestone_reached`）。

两者不能互相推导：`remain-after-exit = true` 的 oneshot 跑完停在 `STOPPED`，历史上达成、当前仍可用；被 `process` 服务被用户手动停掉，同样 `STOPPED`，当前不可用；被 `reset` 之后再次 `STOPPED` 的 oneshot，状态与 `reason` 都看不出"它当年成功跑过"——**只靠 `(state, reason)` 推历史，必然推错**。

### 5.2 `satisfied`：当前可用性，派生只读

**定义**：此刻该单元能否**持续**为依赖者提供其承诺的服务。**不承载任何历史**。

派生量，完整输入是五项——**少一项就会有两个"状态相同、配置相同、reason 相同"的单元得出不同的 `satisfied`**：

```
satisfied = f(state, type_config, reason, quarantined, closing)
```

重算触发点（少一个都会让值过期）：

1. 主状态**实际变化**时；
2. `quarantined` 置位或清除时；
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
| `oneshot`，`remain-after-exit = true` | `STOPPED` 且 `reason` 属成功类 | **true** | true |
| `oneshot`，`remain-after-exit = true` | `FAILED` 或 `reason` 属失败类 | false | 保持原值 |
| `oneshot`，`remain-after-exit = false` | `STOPPED`（跑过） | **false** | **true** |
| `internal` / target | 已达成目标状态 | true | true |
| 设备虚拟服务 | 设备存在 | true | true |
| 设备虚拟服务 | 设备不存在 | false | 保持原值 |
| 任意单元 | `quarantined = true` | **false** | 保持原值 |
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

## 6. `reason` 枚举

| 类别 | 取值 |
|---|---|
| 成功 | `EXIT_SUCCESS` |
| 自身失败 | `EXIT_FAILURE`、`SIGNAL`、`START_TIMEOUT`、`EXEC_FAILED`、`RESTART_EXHAUSTED`、`STOP_TIMEOUT`、`STOP_FAILED` |
| 用户 | `USER_STOP`、`CLEARED`（仅 `reset` 产生） |
| 依赖 | `DEPENDENCY_LOST`（依赖失效导致的停，**不许伪装成自身崩溃**，`state` 落 `STOPPED` 而非 `FAILED`） |
| 管理器 | `MANAGER_SHUTDOWN` |

**成功退出码集合不得掩盖原始信号**：即使 `success-exit-status` 允许了某个码，`last_exit_status` 仍保留原始值。

---

## 7. 每个单元维护的字段

| 字段 | 性质 | 谁能写 |
|---|---|---|
| `state` | 主状态 | 只有 `transition.c` |
| `phase` | 子阶段，审计用 | 只有 `transition.c` |
| `reason` | 当前终态成因 | 只有 `transition.c`（进入终态时、或 reset） |
| `satisfied` | 当前可用性，派生只读 | 无人可写，转换后重算 |
| `milestone_reached` | 历史达成事实 | 转换置位；仅配置重载清零 |
| `quarantined` | 清理卡死标签，只读 | 只有 `transition.c` |
| `attempt_gen` | 尝试代数 | 启动入口递增 |
| `resource_gen` | 资源代数 | 资源重开/重整时递增 |
| `config_gen` | 配置代数 | 重载递增 |
| `last_exit_status` | 原始退出证据 | 仅真实进程结束时写（4.8） |
| `has_exit_status` | 是否存在真实退出证据 | 与 `last_exit_status` 同写 |
| `last_exec_error` | exec 系统调用错误 | 仅 exec 失败时写 |
| `last_transition_time` | 时间戳 | 仅主状态切换时写 |
| `last_failure` | 上一轮失败快照 | 新的失败覆盖时写 |
| `reload_pending` | 有配置变更待生效 | 重载时置位 |
| `stop_timed_out` | 本轮停止已超时 | 停止超时时置位；新尝试清零 |
| `had_procs` | 本轮是否创建过进程 | 每次尝试起点清零，创建首个进程时置位 |
| `desired_state` | 意图 | 由公式推出，**不许直接写** |
| `refs` | 四来源引用 | 只有引用增减接口 |

---

## 8. 转换矩阵（规范本体）

### 8.0 前置：引用操作不是状态事件

`START_REQ` / `STOP_REQ` 到达时**先做引用增减**，再由 `desired_state` 公式决定是否要转换：

```
refs 变化  →  desired_state  = STARTED 且当前不是 STARTING/RUNNING  →  需要启动转换
refs 变化  →  desired_state  = STOPPED 且当前不是 STOPPED/STOPPING  →  需要停止转换
refs 变化  →  desired_state 与当前一致        →  无状态转换，仅审计
```

**这条必须写在前言里**，否则矩阵会和引用计数模型互相矛盾：矩阵里的"接受/拒绝"指的是**状态转换**是否发生，不是引用是否变化。

### 8.1 事件清单

`START_REQ`（来源 manual / dependency / socket / timer / internal）、`STOP_REQ`（manual / internal / part-of / dependency-lost / closing）、`DEPS_READY`、`DEPS_FAILED`、`EXEC_STARTED`、`EXEC_FAILED`、`READY`、`PROC_EXIT_OK`、`PROC_EXIT_FAIL`、`START_TIMEOUT`、`RESTART_DELAY_ELAPSED`、`PROCS_GONE`、`STOP_TIMEOUT`、`RESET`、`CONFIG_RELOAD`、`CLOSING`、`DEVICE_UP`、`DEVICE_DOWN`。

**`PROCS_GONE` 的两个产生者（重要）**：这个事件不是"cgroup 空了"，而是"**该单元名下已无任何存活进程**"。它由两条路径产生——

| 场景 | 产生方式 |
|---|---|
| 启用 cgroup | cgroup 的 `cgroup.events` 报 `populated 0` |
| **未启用 cgroup** | 管理器把该单元名下最后一个被跟踪进程 `waitpid` 收割干净（含子孙经 subreaper 收尸），进程集合归空 |

所以 `PROCS_GONE` 是**语义事件**，cgroup 只是它的一种实现来源。没有 cgroup 的环境（容器内、精简系统）照样能落终态，绝不允许出现"没 cgroup 就永远停不下来"。

`R` = 拒绝状态转换，**零副作用**（不改 state / reason / 时间 / 证据），只记一条拒绝审计（含来源、`attempt_gen`、拒绝原因）。

### 8.2 矩阵

| 事件 | STOPPED | STARTING | RUNNING | STOPPING | FAILED |
|---|---|---|---|---|---|
| `START_REQ` | →`STARTING(WAIT_DEPS)`，`attempt_gen++` | 无转换（幂等，审计） | 无转换（幂等） | 记 `pending_start`，停干净再起 | →`STARTING`，`attempt_gen++`（timer 来源见注 D） |
| `STOP_REQ` | R（引用照减，`sum>0` 时审计 "still referenced"） | **先重算 `desired_state`**：仍 `STARTED` → R（只记引用与审计）；转为 `STOPPED` → 见注 G | 同左：`sum==0`→`STOPPING(SIGTERM)`；`sum>0`→R | 无转换（幂等） | R（引用照减） |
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

### 8.3 注解（每个注都是一条契约）

**注 A：`STARTING` 期间进程退出**（启动中半路死掉）。有重启余量 → `phase=WAIT_RESTART`，主状态仍 `STARTING`；耗尽 → 无残留进程则直接 `FAILED(RESTART_EXHAUSTED)`，有残留则 `STOPPING` 后落 `FAILED`。`last_exit_status` 照 4.8 更新。

**注 B：`RUNNING` 期间进程退出**。`process` 型正常退出 0 且非长驻 → 有重启余量则 `STARTING(WAIT_RESTART)`，否则 `STOPPED(EXIT_SUCCESS)`；异常退出 → 有重启余量则 `STARTING(WAIT_RESTART)`，耗尽则 `STOPPING` 后 `FAILED(RESTART_EXHAUSTED)`。`oneshot` 成功退出 → 一律 `STOPPED(EXIT_SUCCESS)`（`remain-after-exit` 只影响 `satisfied`，不影响状态落点）。**`RUNNING → STARTING` 是允许的转换**，这是重启循环的正常形状。

**注 C：`STOPPING` 期间进程退出**。这只是停止过程中的中间事实，不产生终态；终态仍由 `PROCS_GONE`（注 E）判定。

**注 D：`FAILED` 收到 `START_REQ` 的来源区分**。manual / dependency / socket / internal 一律允许；timer 默认 R，除非 `timer-restart-failed = true`。多个不同来源同时到达（同一轮内）：**第一条触发转换，其余只加引用**，每条来源都进审计。

**注 E：`PROCS_GONE` 是 `STOPPING` 的唯一出口，且优先级必须定死**。四件事按顺序判，前一件成立就**不再看后一件**：

1. **`stop_timed_out == true`** → `FAILED(STOP_TIMEOUT)`，清除 `quarantined`。超时事实优先于一切：已经等爆过一次，落点必须如实是"超时"。
2. **`pending_start` 存在** → `STARTING`（`attempt_gen++`，`reason` 保留本次停止成因，因为它是历史）。此时**不看重启策略**——已经有外部请求要它跑。
3. **无 `pending_start`，但重启策略判定要重启** → `STARTING(WAIT_RESTART)`（`attempt_gen++`）。
4. **都不成立** → 按本次停止成因落 `STOPPED` 或 `FAILED`。

**`pending_start` 与重启策略不会同时有意义**，前提互斥：前者要求"refs 归零后又被新请求拉起"，后者要求"refs 归零且没人要它"。实现上必须断言——同时为真是引用记账错了。

**注 F：`quarantined` 状况下的 `RESET`**。`reset --force` 只清 `MANUAL` 引用、重启计数、`last_failure`，**状态保持 `STOPPING (quarantined)` 不变**，审计记录"已清账，但仍处于隔离，需人工处理残留"。这是**部分生效**，不是"reset 成功"——因为残留进程还在，宣称它已恢复就是撒谎。

**注 G：`STARTING` 收到 `STOP_REQ` 且 `desired_state` 确实转为 `STOPPED`**。此时才看有没有进程：`exec` 未成功 → 取消启动，落 `STOPPED(USER_STOP)`，不发任何信号；`exec` 已成功 → 走 `STOPPING`。**反过来，若 `desired_state` 仍为 `STARTED`（还有依赖者或别的引用），一律拒绝转换——启动必须继续。** 这条是上一版漏掉的错：只减 `MANUAL` 引用不管剩余引用，会让"被别的服务依赖、正在启动的服务"因为用户按了一下 stop 就被掐死。

### 8.4 六个竞争场景的定论

| 场景 | 定论 |
|---|---|
| `STOPPING` 时收到新 `START` | **不中断停止**，记 `pending_start`，停干净后自动进 `STARTING`。绝不在半清理状态起第二个实例 |
| `STARTING` 时收到 `STOP` | **先重算 `desired_state`**：仍有别的引用（`sum>0`）→ 拒绝，启动照常继续；确实转为 `STOPPED` → `exec` 未成功则取消启动落 `STOPPED(USER_STOP)`、已成功则走 `STOPPING`。不做"不可中断启动"那套 |
| `FAILED` 时收到多个不同来源的启动 | 第一条触发 `STARTING`，其余只记引用与审计；来源不合并、不投票 |
| `quarantined` 时收到 `reset` | 部分生效（注 F），状态不变 |
| `closing` 时收到内部请求 | **一律 R**。`closing` 期间 refs 只减不增 |
| 依赖失效与进程正常退出几乎同时到达 | **退出事件优先**（它是硬事实），由它决定本轮 reason 与重启决策；依赖失效随后**抑制重启**（"不重启"覆盖"重启"），终态只落一次 |

### 8.5 由本矩阵直接导出的强制测试项

矩阵里每一格都必须有对应测试；下面这些格**因为容易被漏掉、漏掉就是真事故**，单独列为必测：

| 测试 | 必须观察到什么 |
|---|---|
| 无 cgroup 环境下正常停止 | `PROCS_GONE` 由收尸产生，单元能落 `STOPPED`；不许出现永久 `STOPPING` |
| 两个 socket 都触发，先结束其中一个 | 剩余那份 `socket_ref` 必须保留，服务**不许**因此被停 |
| 同一个 socket 连续多个连接 | 只保持一份引用，不累加，因此不会被"锁死" |
| 某个 socket 的请求被拒绝 | 只清它自己那份，绝不释放另一个 socket 的引用 |
| timer 触发后服务到达 `RUNNING` | **不许**出现"启动完成即被停"的抖动（10.3 的核心断言） |
| `STARTING` + 别的服务依赖它 + 用户 `stop` | 状态不转换，启动继续走完（注 G 的反向分支） |
| `STOPPING` 中收到 `START` | `pending_start` 置位，落 `PROCS_GONE` 后自动进 `STARTING`，中间不出现两个实例 |
| 停止与重启竞争：崩溃重启延时未到时用户 `stop` | 取消重启等待，落 `STOPPED(USER_STOP)`，不产生幽灵重启 |
| 首次启动就 exec 失败 | `has_exit_status = false`、`last_exit_status` 为空，`last_exec_error` 有 errno |
| `quarantined` 下 `reset --force` | 状态仍为 `STOPPING (quarantined)`，审计写明"部分生效" |

---

## 9. 资源对象生命周期（与五态正交）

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
| 服务 `quarantined` | 保持 `LISTENING`，触发一律 R | 保持 `ARMED`，触发一律 R |

**"保持 `LISTENING`"要分清两件事**：内核层面的监听（`listen()` 的队列照旧存在）与管理器层面的接受激活。`quarantined` 时前者的目的是**不丢内核里已经排队的连接**，后者的规则是**拒绝一切激活请求**。所以这个状态下的真实行为是：连接会在内核 backlog 里排队，队列满了内核丢新的；管理器不去 `accept()`，也不提交任何启动请求。

逐单元开关：

```
quarantined-listen = keep      # 默认 keep：不主动 close，保留内核队列
                   = close     # 主动关闭监听，彻底放弃该 socket
```

默认 `keep` 的理由是：隔离应只冻结"启动"，不该顺手破坏一个可能马上被人工恢复的资源；但必须写明 backlog 有上限，别让人以为"队列无限、连接一定不丢"。
| 配置卸载 / 管理器关闭 | `CLOSED`（`resource_gen++`） | `DISARMED`（`resource_gen++`） |

**资源的代际与服务的代际不是一回事**（4.6）。socket 跨服务实例存活，`resource_gen` 只在真正重新 bind 时变。

**bind 失败不自动重试**：只在 `keel-ctl reset`、配置重载、该服务收到新的合法启动请求时重试。否则 `EADDRINUSE` 会变成每秒一次的重试风暴。

资源只发事件（`SOCKET_CONNECTION` / `TIMER_EXPIRED`，带 `resource_gen`），**永不直接改 `desired_state`**。

---

## 10. 引用计数与自动停止

### 10.1 公式（`closing` 是约束，不是引用）

```
desired_state = closing ? STOPPED
                        : (sum(refs) > 0 ? STARTED : STOPPED)

refs = { MANUAL, DEPENDENCY, ACTIVATION, INTERNAL }
ACTIVATION = (socket_refs ≠ ∅) || timer_ref
```

`socket_refs` 是**集合**（每个 socket 对象一份），不是一个布尔；`timer_ref` 是布尔。两者都只表示"这个来源有没有需求"，不表示需求数量。

`closing` **不进 `refs`**。它是全局约束，直接把目标状态压成 `STOPPED`。关闭期间任何 `+1` 请求都被拒绝，`refs` 只减不增。

### 10.2 每种引用何时增减

| 来源 | 何时 +1 | 何时 -1 | 叠加 |
|---|---|---|---|
| `MANUAL` | `keel-ctl start` 成功提交 | `keel-ctl stop`、`reset --force` | 否，布尔 |
| `DEPENDENCY` | 某个依赖者把我纳入其启动集合 | 该依赖者不再需要 | 是，按依赖者计数 |
| `ACTIVATION` | 见 10.3 | 见 10.3 | socket 按对象计，timer 一个布尔 |
| `INTERNAL` | 见 10.4 | 见 10.4 | 是，按持有者计数 |

**只有四份全部归零，才落 `STOPPED`。**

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

**`REJECT` 的激活也要释放**：连接被拒（`overload=reject`、无可用实例、`quarantined`、`closing`）时，那一份引用在"拒绝已经完成"后立刻清掉，不能留着——否则一次被拒的连接就能把一个服务永久按住。

### 10.4 `INTERNAL` 只许两个来源

`part-of` **不产生** `INTERNAL` 引用（它是停止传播，不是启动需求）。管理器关闭**也不产生**它（用 10.1 的 `closing` 约束）。

v1 里 `INTERNAL` 的合法持有者只有两个：

1. **target 的成员保持**（若启用，需在 SERVICE-FORMAT 单独定义）；
2. **重启接管的短暂窗口**：旧实例清理完到新实例接管之间，防止引用窗口期归零导致错误停止。

清单外任何 `INTERNAL +1` 都算 bug。

### 10.5 与 dinit 的对应

- `MANUAL` ≈ dinit 显式激活；`DEPENDENCY` ≈ dinit 的 `required_by`；
- dinit 的 `release` = 只减 `MANUAL`、且"仅当无别的活动依赖者时才真停"——即我们的求和规则；
- dinit 的 `stop` 在"我是别的活动服务的依赖"时失败且无效果——是我们 `refuse-manual-stop` 的原型。

---

## 11. `keel-ctl status --check` 返回码

| 返回码 | 含义 |
|---|---|
| 0 | `RUNNING` |
| 1 | `STARTING` / `STOPPING` |
| 2 | `STOPPED` |
| 3 | `FAILED` |
| 4 | `UNKNOWN` / 单元不存在 |
| 5 | `STOPPING` 且 `quarantined` |

`2` 与 `3` 分开：**"停了"和"坏了"必须可区分**。`5` 与 `1` 分开：**"正在停"和"停不下来"必须可区分**。

---

## 12. 原则（可被引用的条文）

1. 五个主状态是上限，不增不减。
2. 状态只能由 `transition.c` 改写；任何其它路径都是 bug。
3. 子阶段只审计，不决策；主状态切换即清零。
4. 终态必须"干净"进入：无进程、cgroup 空、无在途动作。
5. **超时不是干净。** 没有任何路径可以靠超时伪造终态；清不掉的落 `STOPPING (quarantined)`。
6. 终态只由外部请求离开；时间不许（`timer-restart-failed` 除外）。
7. `reset` 清失败、不清历史；`milestone_reached` 只由配置重载原子清零。
8. 终态里 `reason` 不被覆盖；唯一例外是 `reset`（`CLEARED`）。时间戳只在状态真正变化时写一次。
9. **没有新的进程退出，就不许覆盖 `last_exit_status`**；exec 错误另立 `last_exec_error`。
10. `satisfied` 是当前可用性，`milestone_reached` 是历史达成；两者都不可直接写。
11. `depends-on` 看 `satisfied`，`depends-ms` 看 `milestone_reached`；不共用返回值。
12. `desired_state` 由公式推出；`closing` 是约束不是引用；关闭期间 `refs` 只减不增。
13. `ACTIVATION` 是 HOLD 语义，释放点只能是**该轮生命周期结束**；`socket_refs` 按对象计、幂等；被拒的激活立即释放。早放必抖，晚放必永不停。
14. `part-of` 不产生启动引用；`INTERNAL` 只许两个来源。
15. 代际分三类，各校验各的；socket 事件只看 `resource_gen`，不看 `attempt_gen`。
16. 非法事件零副作用，且必须留拒绝审计。
17. `closing` 之后全系统不可再激活；关机不允许声称"全部干净停止"。
18. **任何 `FAILED` 必须带可追溯的失败原因与对应证据**。只有发生过真实进程退出时，才要求存在 `last_exit_status`（配 `has_exit_status`）；exec 失败、启动超时等**从未创建进程**的情形，证据是 `last_exec_error` 或超时记录，不是退出码。任何情形都**不许编造退出码**。
