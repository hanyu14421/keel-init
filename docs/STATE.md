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

**关于 `STOPPED` 的边界要说清一件事**：`STOPPED` 的判定只看**进程维度**。socket 仍 `LISTENING`、timer 仍 `ARMED` 完全允许——它们属于资源对象，不属于单元生命周期（第 9 节）。反过来说，"资源对象还在工作"绝不阻止单元进入 `STOPPED`。

---

## 3. 子阶段：只许审计，不许决策

子阶段是状态内部的进度刻度，**不构成第二套状态机**。

```
STARTING 侧  WAIT_DEPS   WAIT_CONSOLE   WAIT_RESTART   EXEC   WAIT_READY
STOPPING 侧  SIGTERM_SENT   SIGKILL_SENT   WAIT_CGROUP_EMPTY
```

三条铁律：

1. 子阶段**只在对应主状态内有效**；主状态一变，子阶段**强制清零**（不允许 `STOPPING` 上残留 `WAIT_READY`）。
2. 决策看主状态，**严禁 `if (phase == ...)` 决定行为**。子阶段只进 `keel-ctl status` 输出与日志。
3. `WAIT_RESTART` 表示"重启延时计时中"，此时主状态仍是 `STARTING`。这条是刻意选的：**对外不报 `RUNNING`，也不报 `STOPPED`**——报 `RUNNING` 是我们批评 dinit 的那个漂移窗口，报 `STOPPED` 会让依赖者误以为任务结束。

---

## 4. 终态语义

终态只有两个：`STOPPED`、`FAILED`。`RUNNING` 是**稳定态**但不是终态——它随时可被事件打断。

### 4.1 进入终态的条件（"干净"前提，不可放宽）

落终态必须同时满足：

- 无存活进程；
- cgroup 已空（若启用 cgroup）；
- 无正在执行的生命周期动作（无未完成的 fork/exec 收尾、无未处理的停止链）；
- 无待处理的内部延迟任务。

**推论一：不许 `RUNNING → FAILED` 直跳。** 运行中异常退出，一律先过 `STOPPING` 清干净，再落 `FAILED`。唯一例外：

```
STARTING → FAILED   仅限 exec 从未成功（根本没有进程可清）
```

**推论二：没有任何路径可以靠"超时"伪造终态。** 超时只意味着"停止等待"，不意味着"清理完成"。死了的进程不会因为等够了时间就变成不存在——见 4.4。

这条最容易被实现时偷懒。一旦允许"等超时了就当它干净了"，就会出现"报 `FAILED` 但进程还在跑"，这正是我们批评 dinit 的"重启期间报 `STARTED`"的反向翻版。

### 4.2 终态只由外部请求离开

终态内部不产生任何推进。离开终态的唯一途径是收到**合法外部请求**：

| 来源 | 能否离开终态 |
|---|---|
| 手动 `keel-ctl start` | 能 |
| `depends-on` 硬依赖激活 | 能 |
| socket 连接到达 | 能 |
| timer 到期 | **默认不能**（见下） |
| 内部请求（target 拉起、关机序列等） | 能 |
| `keel-ctl reset` | 能，但它**不启动**任何东西 |

**`reset` 的正确定位**：它是唯一**不伴随启动**的失败状态显式清除操作。它清 `FAILED`、`reason`、`last_failure`、重启计数与退避状态；它**不清** `milestone_reached`（那是历史事实，见 5.3）。

**新的合法启动请求**（上表前五项）可以直接开始新一轮生命周期，无需先 `reset`。但它们**不擦除上一轮失败证据**——`reason` / `last_failure` / `last_exit_status` 留到第 4.8 节规定的覆盖时机才被覆盖。于是"能重新拉起"和"reset 是唯一入口"不再冲突：前者是恢复运行，后者是恢复**遗忘**。

**timer 为什么默认不能拉起 `FAILED`**：timer 到期是**按时间自动发生**的，它等价于"自动重试"。而 `FAILED` 的全部含义就是"自动重试已经判定耗尽"。让 timer 把失败服务按点重新拉起来，等于绕过 restart-limit 的全部保护，退化成一分钟一次的崩溃循环。

需要例外时给逐单元开关，默认关：

```
timer-restart-failed = false      # 默认；true 才允许 timer 触发清除 FAILED
```

socket 与 timer 的区别正在这里：**socket 连接到达是外部真实需求，timer 到期只是时钟走动**。前者允许救人，后者不许。

### 4.3 明确禁止的两种"复活"

- **已判耗尽的自动重启流程不许偷偷续命**：进入 `FAILED` 后，重启计数与退避状态一律冻结，不存在"再等等它自己又试一次"。
- **旧实例的事件不许作用在新实例上**：见 4.6。

### 4.4 停止超时：两条分叉，绝不允许伪造终态

`SIGKILL` 之后等 cgroup 排空必须有兜底超时（`stop-timeout`，默认 10s）。**超时之后有两件事要分开看**：

| 情况 | 处理 |
|---|---|
| 超时到点，但 cgroup 随后清空、进程确实没了 | 落 `FAILED(STOP_TIMEOUT)`。这是真终态 |
| 超时到点，**仍有存活进程**（如 D 状态不可中断睡眠） | **不许落终态**。单元保持 `STOPPING`，置 `quarantined = true` |

`quarantined` 是**只读标签，不是第六个状态**——它挂在 `STOPPING` 上，表示"这个单元卡在清理里，管理器已经没有手段让它干净结束"。

`quarantined` 的语义：

- **`satisfied = false`**：依赖者立刻按依赖失效处理（硬依赖者 `DEPENDENCY_LOST` 停止），不许继续认为它在服务；
- 该单元的所有启动请求一律拒绝（它连旧实例都没清干净，不能再起第二份）；
- `keel-ctl status` 明确显示 `STOPPING (quarantined)` 并给出残留 PID 与 cgroup 列表；
- `--check` 返回码为 `5`（见第 11 节），脚本能判定"这不是在停，是停不下来"。

管理器侧的动作：停止尝试**不再自动重试**（重试只是把日志刷满）。恢复手段只有三个，全部需要人：`keel-ctl reset --force`（放弃该实例、只清账）、等不可中断睡眠自然结束、重启整台机器。

**这条的意义**：状态机可以因为极端故障而"走不完"，但它**不许说谎**。宁可永远卡在 `STOPPING (quarantined)` 并大声报告，也不要为了矩阵好看而宣布 `FAILED`。

### 4.5 终态里 `reason` 不被覆盖，时间戳只记一次

单元维护四个**独立**的历史字段，各有各的写入时机：

```
reason               当前终态的成因
last_exit_status     最近一次进程退出的原始状态（退出码或信号号）
last_transition_time 最近一次主状态切换的时间戳
last_failure         上一轮失败周期的成因（失败历史快照）
```

- `last_transition_time` 在**主状态实际变化时写一次**。"进入终态"本身是一次状态变化，所以它当然会被写——这里不矛盾。
- 进入终态**之后**，收到同向或无关事件：**不刷新时间戳**、**不改 `reason`**、**不重复写审计**、**不改 `last_exit_status`**。

即这些事件是**纯空操作**。否则 `FAILED(EXITED_FAILURE)` 之后来一条 `USER_STOP`，真实失败原因当场被洗掉，运维就再也看不到它为什么死。

### 4.6 三类代际，各校验各的

一个笼统的 `generation` 是错的：它会把"资源跨实例存活"和"实例与进程绑定"混成一件事，导致 socket 在服务重启后把新连接全部丢弃。必须分开：

| 代际 | 何时递增 | 校验哪些事件 |
|---|---|---|
| `instance_gen` | 每次**真正开始**新一轮启动 | 进程退出、就绪通知、启动超时、停止超时——一切与本实例进程绑定的事件 |
| `resource_gen` | 每次资源对象**重新 bind / 重新 arm** | 连接到达、定时到期、bind 结果——一切属于资源对象自身的事件 |
| `config_gen` | 每次配置重载 | 配置相关回调、重载过程中产生的延迟动作 |

**关键点：socket 在服务 `FAILED` 后仍保持监听，它属于单元级资源，生命周期跨越服务实例。** 所以连接事件只校验 `resource_gen`，**不校验 `instance_gen`**。否则服务失败一次、实例代际加一，之后所有新连接都会被当成旧事件丢掉——那是把一个可用性 bug 写进规范。

事件入口统一做校验，不在各模块各写一份判断。

```
instance_gen 4  ── 崩溃 ── FAILED ── 新启动 ── instance_gen 5
resource_gen 1  ──────────────────────────── resource_gen 1（未重开，继续有效）
                                              ↑
                        新连接 ───────────────┘  必须接受
```

### 4.7 管理器关闭：不可再激活，但也不许虚报干净

```
closing = true
```

置位之后**一律拒绝**：timer 触发、socket 触发、手动 start、自动 restart。

关机序列的目标是"尽力让每个单元干净停止"，但**不能预先假定一定能做到**：

| 情况 | 处理 |
|---|---|
| 单元在超时内干净停止 | 落 `STOPPED`，`reason = MANAGER_SHUTDOWN` |
| 单元清理不下去（见 4.4） | 保持 `STOPPING (quarantined)`，**如实记录**，关机流程照常继续（系统该关还得关） |

**管理器不得声称"所有单元已干净停止"。** 关机完成时如果存在 `quarantined` 单元，日志与退出码必须体现"关机带着未清理单元完成"（见第 11 节）。这跟 4.4 是同一条原则：**在极端故障下宁可报告不完美，也不许假装。**

### 4.8 exec 失败与"失败证据晚覆盖"

启动请求到达时**不擦历史失败信息**，只登记新意图。`reason` / `last_exit_status` 的覆盖时机是：新一轮走到**新的终态**时。

于是：`keel-ctl start foo` 之后启动还在 `STARTING` 就卡住或再次失败，你仍能查到**上一轮**为什么死。清得太早，排查现场就没了。

---

## 5. `satisfied` 与 `milestone_reached`：当前可用性 vs 历史达成

### 5.1 为什么必须分开

依赖者问两个不同的问题：

- **"我现在能用它吗？"** —— 当前可用性，看 `satisfied`；
- **"它曾经达成过吗？"** —— 历史事实，看 `milestone_reached`。

这两件事**不能互相推导**。一个 `remain-after-exit = true` 的 oneshot 跑完停在 `STOPPED`，历史上达成过、当前也仍然可用；一个 `process` 型服务被用户停掉，同样 `STOPPED`，但当前不可用、历史可能达成过；被 `reset` 之后再次 `STOPPED` 的 oneshot，状态与 `reason` 都看不出"它当年成功跑过"——**只靠 `(state, reason)` 推历史，必然推错**。

dinit 用 MILESTONE 类型绕开这个问题的。我们正面建两个量。

### 5.2 `satisfied`：当前可用性，派生只读

**定义**：此刻该单元能否**持续**为依赖者提供其承诺的服务。

**适用范围重新定义**：`satisfied` 只表达"当前可持续供用"，**不承载任何历史**。它的规则表见 5.4。

`satisfied` 是派生量：由 `(state, 类型配置, reason)` 算出，主状态每次转换后重算一次。**禁止任何代码直接写 `satisfied`**，否则它立刻变成第二套状态机。

### 5.3 `milestone_reached`：历史达成事实

**定义**：该单元是否**曾经成功达到可服务状态**。

- `process` 型：曾经从 `STARTING` 走到 `RUNNING`；
- `oneshot`：曾经成功执行完毕（退出状态属成功集合）；
- 它是**一次置位、长期为真**的历史事实，只能由生命周期转换置位。

**清除时机**——这里必须严格，否则 9 个模块里会有 9 种理解：

| 动作 | 是否清除 `milestone_reached` |
|---|---|
| `keel-ctl reset` | **不清**。reset 清的是失败状态，不是历史功绩 |
| 单元停止 / 失败 / 重启 | 不清 |
| 配置重载（`config_gen` 递增） | **清**。配置变了，"曾经达成"的对象已经不是同一个单元 |
| 单元被从配置中移除 | 随单元一起消失 |

于是"oneshot 成功 → `STOPPED` → `reset` → 再次 `STOPPED`"这个序列里，`milestone_reached` 仍为 `true`，`depends-ms` 依然满足。这正是纯状态推导做不到的。

### 5.4 规则表

| 单元类型 | 条件 | `satisfied` | `milestone_reached` |
|---|---|---|---|
| `process` | `RUNNING` | true | true（曾达到即置位） |
| `process` | `STARTING` / `STOPPING` | false | 保持原值 |
| `process` | `STOPPED` / `FAILED` | false | 保持原值 |
| `oneshot`，`remain-after-exit = true` | `STOPPED` 且 `reason` 属成功类 | **true** | true |
| `oneshot`，`remain-after-exit = true` | `FAILED` 或 `reason` 属失败类 | false | 保持原值 |
| `oneshot`，`remain-after-exit = false` | `STOPPED`（跑过） | **false**（见 5.5） | **true** |
| `internal` / target | 已达成目标状态 | true | true |
| 设备虚拟服务 | 设备存在 | true | true（曾出现即置位） |
| 设备虚拟服务 | 设备不存在 | false | 保持原值 |
| 任意单元 | `quarantined = true` | **false** | 保持原值 |
| 任意单元 | `closing = true` 后 | false | 保持原值 |

### 5.5 两种依赖看不同的量

这是最容易混淆的一处，必须写死：

| 依赖键 | 判定依据 | 含义 |
|---|---|---|
| `depends-ms:` | `milestone_reached == true` | **历史上曾达成**即可，之后停止无影响（与 dinit 一致） |
| `depends-on:` | `satisfied == true` | **此刻持续可用**；失效 = 进入 `FAILED`，或 `STOPPED` 且不会重启 |

两个条件**不共用同一个函数返回值**。混在一起就会写出"oneshot 跑完被当成依赖失效"或"已退出的 oneshot 被当成长期可用"这两类相反的 bug。

最后一条是重点：**普通 `depends-on` 绝不能把已退出的 `remain-after-exit = false` oneshot 认作持续可用**——它在 5.4 里的 `satisfied` 就是 `false`，这是刻意定的。

### 5.6 oneshot + `depends-on` 的误用

`remain-after-exit = false` 的 oneshot 被 `depends-on` 引用，意味着"每来一次启动请求就再跑一遍"，而且跑完就立刻算失效。多数情况下这是配置错误（作者想要的是"跑过一次就够"，即 `depends-ms`）。

`keel-check` 对此给 **warning，不给 error**：不禁止，因为你确实可能就需要"每次激活都重跑一遍"；但要提示。

---

## 6. `reason` 枚举

`reason` 描述"上一次终结的成因"，是历史，不是现状。

| 类别 | 取值 |
|---|---|
| 成功 | `EXIT_SUCCESS`（进程正常退出，退出码在 `success-exit-status` 允许集合内） |
| 自身失败 | `EXIT_FAILURE`、`SIGNAL`（被信号杀死，信号号见 `last_exit_status`）、`START_TIMEOUT`、`EXEC_FAILED`、`RESTART_EXHAUSTED`、`STOP_TIMEOUT`、`STOP_FAILED` |
| 用户 | `USER_STOP` |
| 依赖 | `DEPENDENCY_LOST`（依赖失效导致的停，**不许伪装成自身崩溃**，`state` 落 `STOPPED` 而非 `FAILED`） |
| 管理器 | `MANAGER_SHUTDOWN` |

`last_exit_status` 与 `reason` 是两个东西：`reason` 说"为什么"，`last_exit_status` 说"原始证据"（退出码 / 信号号）。**成功退出码集合不得掩盖原始信号**：即使 `success-exit-status` 允许了某个码，`last_exit_status` 仍保留原始值。

---

## 7. 每个单元维护的字段（定稿清单）

| 字段 | 性质 | 谁能写 |
|---|---|---|
| `state` | 主状态 | 只有 `transition.c` |
| `phase` | 子阶段，审计用 | 只有 `transition.c` |
| `reason` | 当前终态成因 | 只有 `transition.c`（且仅进入终态时） |
| `satisfied` | 当前可用性，派生只读 | 无人可写，转换后重算 |
| `milestone_reached` | 历史达成事实 | 只有 `transition.c`（置位）与配置重载（清零） |
| `quarantined` | 清理卡死标签，只读 | 只有 `transition.c` |
| `instance_gen` | 服务实例代数 | 只有启动入口递增 |
| `resource_gen` | 资源对象代数 | 只有资源重开/重整时递增 |
| `config_gen` | 配置代数 | 只有重载递增 |
| `last_exit_status` | 原始退出证据 | 只在实际运行结束且走到终态时写 |
| `last_transition_time` | 时间戳 | 只在主状态切换时写 |
| `last_failure` | 上一轮失败快照 | 只在新的失败覆盖时写 |
| `desired_state` | 意图（STARTED/STOPPED） | 由 `refs` 求和推出，**不许直接写** |
| `refs` | 四来源引用 | 只有引用增减接口 |

---

## 8. 转换表与非法事件

5 个状态 × 约 10 类事件 ≈ 50 格，**必须全部穷举测试**，不允许"测主要路径"。每格必须回答：

1. 允许还是拒绝；
2. 允许则落到哪个状态、哪个子阶段；
3. 拒绝时**是否零副作用**（不改 state、不改 reason、不改时间、不写审计）；
4. 是否递增 `instance_gen`、是否重算 `satisfied`、是否置位 `milestone_reached`。

非法事件的正确行为是**什么都不做，并记一条拒绝审计**（`unit`、`event`、`from_state`、`instance_gen`、拒绝原因）。默默丢弃与默默执行同样都是 bug。

---

## 9. 资源对象生命周期（与五态正交）

socket 与 timer 是**独立对象**，有自己的状态机与自己的代际，不是服务的字段：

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
| 服务 `quarantined` | 保持 `LISTENING`，但触发一律拒绝 | 保持 `ARMED`，但触发一律拒绝 |
| 配置卸载 / 管理器关闭 | `CLOSED`（`resource_gen++`） | `DISARMED`（`resource_gen++`） |

**资源的代际与服务的代际不是一回事**（见 4.6）。socket 跨服务实例存活，它的 `resource_gen` 只在真正重新 bind 时变。连接事件只校验 `resource_gen`。

**bind 失败不自动重试。** 只在三种情况下重新尝试 bind：`keel-ctl reset`、配置重载、该服务收到新的合法启动请求。否则 `EADDRINUSE` 会变成一秒一次的重试风暴。

资源只发事件（`SOCKET_CONNECTION` / `TIMER_EXPIRED`，带 `resource_gen`），**永不直接改 `desired_state`**。

---

## 10. 引用计数与自动停止

`desired_state` 不是被谁写出来的，而是**算出来的**：

```
refs = { MANUAL, DEPENDENCY, ACTIVATION, INTERNAL }
desired_state = (sum(refs) > 0) ? STARTED : STOPPED
```

### 10.1 每种引用何时增减（必须逐个写死）

| 来源 | 何时 +1 | 何时 -1 | 是否可叠加 |
|---|---|---|---|
| `MANUAL` | `keel-ctl start` 成功提交 | `keel-ctl stop`、`reset --force`、管理器关闭 | 否，布尔（重复 start 幂等） |
| `DEPENDENCY` | 某个依赖者把我纳入其启动集合 | 该依赖者不再需要（停止、被移除、改为非依赖） | 是，按依赖者计数 |
| `ACTIVATION` | 见 10.2 | 见 10.2 | 否，按来源布尔 |
| `INTERNAL` | 见 10.3 | 见 10.3 | 是，按持有者计数 |

**只有四份全部归零，才落 `STOPPED`。** 任一份 >0 就保持 `STARTED`。

### 10.2 `ACTIVATION` 的释放时机：socket 与 timer 不同

这是引用计数里最容易写成"服务刚启动就被停掉"或"永远停不下来"的地方，必须分开定：

**timer**：到期时 `timer_ref = true`，提交一次启动请求。释放时机是**该次启动请求有了明确结局之后**——服务进入 `RUNNING`、或进入终态、或请求被拒。**不能一提交就释放**，否则服务刚被拉起，引用已归零，立刻被停。

**socket**：连接到达时 `socket_ref = true`，提交启动请求。释放时机是**连接已经交付给服务（fd 传过去了）或被明确拒绝之后**，且服务已完成本轮启动。**多个连接合并为一份**，不按连接数叠加——引用表达的是"存在外部需求"，不是"需求数量"。用布尔而非计数，避免 100 个连接造成 100 份永不释放的引用。

**两者都不叠加、都与"本轮请求结局"绑定、都不允许在请求结局未定时释放。** 这条同时挡住了"刚起就停"和"永久不停"两种事故。

### 10.3 `INTERNAL` 的合法来源清单（不许随手加）

`part-of` **不产生 `INTERNAL` 引用**。`part-of` 是**停止传播关系**，不是启动需求关系；因为存在 `part-of` 就自动加一份启动引用，等于把"我停你也停"悄悄变成"我起你也起"，两个关系必须保持独立。

v1 里 `INTERNAL` 的合法持有者**只有三个**：

1. **管理器关闭序列**：保证关闭过程中单元不被意外回收；
2. **target 的成员保持**（若启用 `wants`/成员关系，需在 SERVICE-FORMAT 里单独定义）；
3. **重启接管的短暂窗口**：旧实例清理完到新实例接管之间，防止引用窗口期归零导致的错误停止。

清单之外任何地方 `INTERNAL +1` 都算 bug，`keel-check` 与代码评审都要拦。

### 10.4 与 dinit 的对应

- `MANUAL` ≈ dinit 的显式激活（`start`）；
- `DEPENDENCY` ≈ dinit 的"被活动服务依赖"（`required_by`）；
- dinit 的 `release` = 只减 `MANUAL`，且"仅当无别的活动依赖者时才真停"——这正是我们的求和规则；
- dinit 的 `stop` 在"我是别的活动服务的依赖"时会失败且无效果——这是我们 `refuse-manual-stop` 的原型，我们只是把它从"由状态推导"变成"由配置声明"。

---

## 11. `keel-ctl status --check` 返回码

| 返回码 | 含义 |
|---|---|
| 0 | `RUNNING` |
| 1 | `STARTING` / `STOPPING` |
| 2 | `STOPPED` |
| 3 | `FAILED` |
| 4 | `UNKNOWN` / 单元不存在 |
| 5 | `STOPPING` 且 `quarantined`（清理卡死，需人工） |

给脚本和容器健康检查用。`2` 与 `3` 分开是重点：**"停了"和"坏了"在退出码上必须可区分**。`5` 与 `1` 分开同样重要：**"正在停"和"停不下来"必须可区分**，否则运维会把卡死当成进度。

---

## 12. 原则（可被引用的条文）

1. 五个主状态是上限，不增不减。
2. 状态只能由 `transition.c` 改写；任何其它路径都是 bug。
3. 子阶段只审计，不决策；主状态切换即清零。
4. 终态必须"干净"进入：无进程、cgroup 空、无在途动作。
5. **超时不是干净。** 没有任何路径可以靠超时伪造终态；清不掉的落 `STOPPING (quarantined)`，如实报告，不许说谎。
6. 终态只由外部请求离开；时间不许（`timer-restart-failed` 除外）。
7. `reset` 清失败、不清历史；`milestone_reached` 只由配置重载清零。
8. 终态里 `reason` 不被覆盖，时间戳只在状态真正变化时写一次。
9. `satisfied` 表达当前可用性，`milestone_reached` 表达历史达成；两者都不可直接写。
10. `depends-on` 看 `satisfied`，`depends-ms` 看 `milestone_reached`；两个判定不共用返回值。
11. `desired_state` 由引用求和得出，不单独写；`ACTIVATION` 不叠加、必须在请求结局后才释放。
12. `part-of` 不产生启动引用；`INTERNAL` 只许三个合法来源。
13. 代际分三类（`instance_gen` / `resource_gen` / `config_gen`），各校验各的；socket 事件不看 `instance_gen`。
14. 非法事件零副作用，且必须留拒绝审计。
15. `closing = true` 之后全系统不可再激活；关机不允许声称"全部干净停止"。
16. **任何 `FAILED` 必须带可追溯 `reason` 与 `last_exit_status`**——只有"坏了"没有"为什么坏"，等于没报。
