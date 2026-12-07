# STATE.md — 单元状态模型

本文定义 `keel-init` 里"一个单元处于什么状态"的全部语义。它回答四个问题：

1. 状态有哪些，每个状态的**判定条件**是什么；
2. 状态怎么变，谁有权让它变；
3. 进入状态时留下什么证据，证据**什么时候被覆盖**；
4. 依赖者怎么判断一个单元"够不够用"。

**本文是唯一的状态权威。** `transition.c` 之外任何代码、任何 Job、任何激活源、任何 ctl 命令，**都不许直接写 `state`**。

---

## 1. 主状态：五个，不再增加

```
STOPPED   STARTING   RUNNING   STOPPING   FAILED
```

这五个是**互斥的主状态**，同一时刻只能有一个。它们描述的是**单元自身生命周期推进到哪一步**，不描述别的事情。

任何"看起来像状态"的东西都必须落在下面三类之一，**不许扩主状态**：

| 想表达的东西 | 落到哪里 |
|---|---|
| 走到了哪一步 | 子阶段（第 3 节，仅审计，不参与决策） |
| 为什么停下来 | `reason`（第 6 节，历史维度） |
| 依赖者眼里够不够用 | `satisfied`（第 5 节，独立派生属性） |
| 谁在要求它运行 | `refs` 引用计数（第 10 节） |

这条是硬约束：主状态膨胀到十几个，矩阵就穷举不完，穷举不完就测不完，测不完就不可信。

---

## 2. 每个状态的定义

| 状态 | 含义 | 判定条件（全部满足才算） |
|---|---|---|
| `STOPPED` | 没有在运行，且没有任何内部动作在推进 | 无存活进程（含 cgroup 空）、无未完成动作、无待处理延迟任务（restart 定时器、stop 超时器均已撤销） |
| `STARTING` | 正在从静止走向可服务 | 有明确启动意图，已进入启动流程（等依赖 / 等控制台 / 执行 exec / 等就绪通知 任一阶段） |
| `RUNNING` | 已可服务 | 启动流程已完成且未被中断。**"进程还活着"不等于 `RUNNING`**：就绪型服务以就绪信号为准；`accept=yes` 父服务本身永远不报 `RUNNING`（监听者身份属于 socket 对象） |
| `STOPPING` | 正在从运行走向静止 | 已下停止意图，正在发信号 / 杀进程组 / 等 cgroup 排空 任一阶段 |
| `FAILED` | 启动失败或运行中败退，且不再自动重试 | 曾进入启动流程但未能完成，或运行中异常退出且重启策略已判耗尽；重启循环已终止，无待处理定时器 |

`STOPPED` 与 `FAILED` 是**终态**，语义见第 4 节。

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

### 4.1 进入终态的条件（"干净"前提）

落终态必须同时满足：

- 无存活进程；
- cgroup 已空；
- 无正在执行的生命周期动作（无未完成的 fork/exec 收尾、无未处理的停止链）；
- 无待处理的内部延迟任务。

**推论：不许 `RUNNING → FAILED` 直跳。** 运行中异常退出，一律先过 `STOPPING` 清干净，再落 `FAILED`。唯一例外：

```
STARTING → FAILED   仅限 exec 从未成功（根本没有进程可清）
```

这条最容易被实现时偷懒。一旦允许 `RUNNING → FAILED` 直跳，就会出现"报 `FAILED` 但进程还在跑"——这正是我们批评 dinit 的"重启期间报 `STARTED`"的反向翻版。

### 4.2 终态只由外部请求离开

终态内部不产生任何推进。离开终态的唯一途径是收到**合法外部意图**：

| 来源 | 能否离开终态 |
|---|---|
| 手动 `keel-ctl start` | 能 |
| `depends-on` 硬依赖激活 | 能 |
| socket 连接到达 | 能 |
| timer 到期 | **默认不能**（见下） |
| 内部激活（target 拉起、`part-of` 保持等） | 能 |
| `keel-ctl reset` | 能，且是清除 `FAILED` 的唯一语义化入口 |

**timer 为什么默认不能拉起 `FAILED`**：timer 到期是**按时间自动发生**的，它等价于"自动重试"。而 `FAILED` 的全部含义就是"自动重试已经判定耗尽"。让 timer 把失败服务按点重新拉起来，等于绕过了 restart-limit 的全部保护，退化成一分钟一次的崩溃循环。

需要例外时给逐单元开关，默认关：

```
timer-restart-failed = false      # 默认；true 才允许 timer 触发清除 FAILED
```

socket 与 timer 的区别正在这里：**socket 连接到达是外部真实需求，timer 到期只是时钟走动**。前者允许救人，后者不许。

### 4.3 明确禁止的两种"复活"

- **已判耗尽的自动重启流程不许偷偷续命**：进入 `FAILED` 后，重启计数与退避状态一律冻结，不存在"再等等它自己又试一次"。
- **旧代际事件不许作用在新实例上**：见 4.6。

### 4.4 `STOPPING` 必须有超时

`SIGKILL` 之后等 cgroup 排空，必须有兜底超时（`stop-timeout`，默认 10s）。超时也落 `FAILED`，`reason = STOP_TIMEOUT`。

没有这条，`STOPPING` 是唯一能永久悬挂的状态——而悬挂的 `STOPPING` 会永久占住重启权限，比 `FAILED` 危险得多。

### 4.5 终态里 `reason` 不被覆盖

单元维护四个**独立**的历史字段，各自有各自的写入时机：

```
reason              当前终态的成因
last_exit_status    最近一次进程退出的原始状态（退出码或信号号）
last_transition_time 最近一次主状态切换的时间戳
last_failure        上一轮失败周期的成因（失败信息历史快照）
```

进入终态后：

- **不更新 `reason`**；
- **不更新时间戳**；
- **不重复写审计**。

即：终态收到同向事件或无关事件，是**纯空操作**——不改 state、不改 reason、不改时间、不写日志。否则 `FAILED(EXITED_FAILURE)` 之后来一条 `USER_STOP`，真实失败原因当场被洗掉，运维就再也看不到它为什么死。

### 4.6 `generation` 是终态的防污染护栏

每次真正进入 `STARTING`（实际开始新一轮启动），`generation` 递增。

**所有异步事件都必须携带产生时的 `generation`，并与之比对**，不匹配即丢弃：

```
generation 4  ── 崩溃 ── FAILED ── 新启动请求 ── generation 5
                                                    ↑
                          generation 4 的 timer 到期 ──── 必须丢弃
```

`generation` 校验统一放在事件入口，不在各模块各写一份判断。这是"不存在第二条改状态路径"的具体落点。

### 4.7 管理器关闭：全系统不可再激活

```
closing = true
```

置位之后**一律拒绝**：timer 触发、socket 触发、手动 start、自动 restart。关闭序列中的每个单元落 `STOPPED`，`reason = MANAGER_SHUTDOWN`。

不设这条，关机过程中 socket 或 timer 会不断把服务重新拉起来，关机永远走不完。

### 4.8 exec 失败与"失败信息晚清理"

启动意图到达时**不清历史失败信息**，只标记新意图。`reason` / `last_exit_status` 在**新一轮真正开始运行并走到终态时**才被覆盖。

于是：`keel-ctl start foo` 之后启动还在 `STARTING` 就卡住或再失败，你仍能查到**上一轮**为什么死。清得太早，排查现场就没了。

---

## 5. `satisfied`：依赖满足度，与五态分离

### 5.1 为什么必须独立

`state` 回答"它自己怎么了"，`satisfied` 回答"依赖者能不能用它"。这两件事**不能互相推导**：

- 一个 `remain-after-exit = true` 的 oneshot，跑完停在 `STOPPED`，但它**完全满足**依赖；
- 一个 `process` 型服务，被用户手动停掉，也是 `STOPPED`，它**不满足**；
- 同样的 `STOPPED`，两种截然相反的依赖含义。

如果只有一个状态字段，`depends-on` 一个已退出的 oneshot 时，语义就糊了——dinit 是用 MILESTONE 绕开这个问题的，我们正面建一个维度。

### 5.2 它是派生量，不是状态

`satisfied` **只读**。它由 `(state, 配置, reason)` 按下面的规则表算出，在每次主状态转换后重算一次。

**禁止任何代码直接写 `satisfied`。** 一旦有人能写它，它立刻变成第二套状态机。

### 5.3 规则表

| 单元类型 | 条件 | satisfied |
|---|---|---|
| `process` | `RUNNING` | true |
| `process` | `STARTING` / `STOPPING` / `STOPPED` / `FAILED` | false |
| `oneshot`，`remain-after-exit = true` | `STOPPED` 且 `reason` 属成功类 | **true** |
| `oneshot`，`remain-after-exit = true` | `FAILED` 或 `reason` 属失败类 | false |
| `oneshot`，`remain-after-exit = false` | `STOPPED`（跑过） | **true**（仅对 `depends-ms` 有意义，见下） |
| `internal` / target | 已达成目标状态 | true |
| 设备虚拟服务 | 设备存在 | true |
| 设备虚拟服务 | 设备不存在 | false |
| 任意单元 | `closing = true` 后 | false |

### 5.4 两种依赖的判定条件分开写

这是最容易混淆的一处，必须写死：

- **`depends-on` 的"已满足"** = 被依赖者 `satisfied == true`；
- **`depends-on` 的"失效"** = 被依赖者进入 `FAILED`，或进入 `STOPPED` 且不会重启（终止性停止）。

两个条件独立判断，不共用同一个函数返回值。混在一起就会写出"oneshot 跑完被当成依赖失效"这类 bug。

### 5.5 oneshot + `depends-on` 的误用

`remain-after-exit = false` 的 oneshot 被 `depends-on` 引用，意味着"每来一次启动意图就再跑一遍"。多数情况下这是配置错误（作者想要的是"跑过一次就够"，即 `depends-ms`）。

`keel-check` 对此给 **warning，不给 error**：不禁止，因为你确实可能就需要"每次激活都重跑一遍"；但要提示。

---

## 6. `reason` 枚举

`reason` 描述"上一次终结的成因"，是历史，不是现状。

| 类别 | 取值 |
|---|---|
| 成功 | `EXIT_SUCCESS`（进程正常退出，退出码在 `Accept`-allow 集合内） |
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
| `satisfied` | 派生只读 | 无人可写，转换后重算 |
| `generation` | 代数 | 只有启动入口递增 |
| `last_exit_status` | 原始退出证据 | 只在实际运行结束且走到终态时写 |
| `last_transition_time` | 时间戳 | 只在主状态切换时写 |
| `last_failure` | 上一轮失败快照 | 只在新的失败覆盖时写 |
| `desired_state` | 意图（STARTED/STOPPED） | 由 `refs` 求和推出，**不许直接写** |
| `refs` | 四来源引用计数 | 只有引用增减接口 |

在批注给的六项（state / satisfied / reason / generation / last_exit_status / last_transition_time）之上，本文额外固定了 `phase`、`last_failure`、`desired_state`、`refs` 四项——原因是引用计数与"启动未成功时仍可查旧失败"这两条必须有人承载，否则会临时塞进状态里。

---

## 8. 转换表与非法事件

5 个状态 × 约 10 类事件 ≈ 50 格，**必须全部穷举测试**，不允许"测主要路径"。每格必须回答：

1. 允许还是拒绝；
2. 允许则落到哪个状态、哪个子阶段；
3. 拒绝时**是否零副作用**（不改 state、不改 reason、不改时间、不写审计）；
4. 是否递增 `generation`、是否重算 `satisfied`。

非法事件的正确行为是**什么都不做，并记一条拒绝审计**（`unit`、`event`、`from_state`、`generation`）。默默丢弃与默默执行同样都是 bug。

---

## 9. 资源对象生命周期（与五态正交）

socket 与 timer 是**独立对象**，有自己的状态机，不是服务的字段：

```
socket: CLOSED → LISTENING → TRIGGERED → LISTENING
timer : DISARMED → ARMED → FIRED → ARMED
```

| 事件 | socket | timer |
|---|---|---|
| 服务 `STOPPED` | 保持 `LISTENING` | 保持 `ARMED` |
| 服务 `FAILED` | 保持 `LISTENING` | 保持 `ARMED` |
| 服务 `STARTING` | 保持 | 保持 |
| 服务进入 `RUNNING`（`accept=no`） | 可移交 fd 后继续监听 | 保持 |
| 配置卸载 / 管理器关闭 | `CLOSED` | `DISARMED` |

**bind 失败不自动重试。** 只在三种情况下重新尝试 bind：`keel-ctl reset`、配置重载、该服务收到新的合法启动意图。否则 `EADDRINUSE` 会变成一秒一次的重试风暴。

资源只发事件（`SOCKET_CONNECTION` / `TIMER_EXPIRED`，均带 `generation`），**永不直接改 `desired_state`**。

---

## 10. 引用计数与自动停止

`desired_state` 不是被谁写出来的，而是**算出来的**：

```
refs = { MANUAL, DEPENDENCY, ACTIVATION, INTERNAL }
desired_state = (sum(refs) > 0) ? STARTED : STOPPED
```

| 来源 | 谁持有 | 释放时机 |
|---|---|---|
| `MANUAL` | `keel-ctl start` 成功提交 | `keel-ctl stop`、`reset`、管理器关闭 |
| `DEPENDENCY` | 依赖者的启动意图 | 依赖者停止或不再需要 |
| `ACTIVATION` | socket 触发 / timer 触发 | 本轮激活处理完成 |
| `INTERNAL` | 管理器自身（target 保持、`part-of` 等） | 内部规则解除 |

**只有四份全部归零，才落 `STOPPED`。** 任一份 >0 就保持 `STARTED`。

这条修正了我早期的一个错误说法（"`required_by` 归零就停"）：手动启动一个无人依赖的服务，计数为 0，会被立刻停掉。dinit 用 `start_explicit` 兼一份引用恰好绕过这个坑——我们把它正规化为四来源模型。

`refuse-manual-stop` 只挡 `MANUAL` 那份引用的**释放请求**，其它来源照常释放；`--force` 可绕过但必须写审计。

---

## 11. `keel-ctl status --check` 返回码

| 返回码 | 含义 |
|---|---|
| 0 | `RUNNING` |
| 1 | `STARTING` / `STOPPING` |
| 2 | `STOPPED` |
| 3 | `FAILED` |
| 4 | `UNKNOWN` / 单元不存在 |

给脚本和容器健康检查用。`2` 与 `3` 分开是重点：**"停了"和"坏了"在退出码上必须可区分**，否则探活只能靠解析文本。

---

## 12. 原则（可被引用的条文）

1. 五个主状态是上限，不增不减。
2. 状态只能由 `transition.c` 改写；任何其它路径都是 bug。
3. 子阶段只审计，不决策；主状态切换即清零。
4. 终态必须"干净"进入：无进程、cgroup 空、无在途动作。
5. 终态只由外部意图离开；时间不许。
6. 终态里 `reason` 不被覆盖，时间戳不被刷新。
7. `satisfied` 是派生只读量，不是第二个状态机。
8. `desired_state` 由引用求和得出，不单独写。
9. 所有异步事件过 `generation` 校验。
10. 非法事件零副作用，且必须留拒绝审计。
11. `closing = true` 之后全系统不可再激活。
12. **任何 `FAILED` 必须带可追溯 `reason` 与 `last_exit_status`**——只有"坏了"没有"为什么坏"，等于没报。
