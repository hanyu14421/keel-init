# 资源模型：归属、生命周期与清理契约（R1-A）

状态：**R1-A 冻结候选，等待评审**。这一份只有约束，没有实现；`src/` 一行未改，
`keel_unit` 的字段也不动。R1-B 之后写的 `fork`/`kill` 必须满足这里的每一条，
反过来不许用实现反过来改这里的语义。

## 0. 这份文档要解决什么

M1 的五态状态机是纯记忆模型：`proc_exists` / `group_empty` / `action_inflight` /
`delayed` 都是"别人告诉我的事实"，状态机自己不 fork、不 kill、不碰 fd。
一旦接上真实资源，最容易出的事故不是状态枚举错，而是**归属错**：旧一轮的 PID
被新一轮当成自己的、主进程退出就以为整组空了、清理失败被洗成"已停"。
所以先把三个问题钉死：**谁拥有这个资源、它什么时候消失、什么事实才算清完了。**

## 1. 三个身份，不许混用

- `attempt_gen`：**事件代际**，标识"这是第几次尝试"。它只用于丢弃迟到的旧事件，
  `docs/STATE-MATRIX.md` 注 O 已经写明：**_代际隔离 ≠ 资源隔离_**。
- `pid`：操作系统给的进程标识，会被回收复用，**不能单独作为归属凭证**。
- `pgid`：进程组标识，每个 attempt 一个组；组是"清理单位"，不是"身份单位"。

规则（后续实现必须逐条成立）：

- **R1 归属**：一个 PID 属于"创建它的那个 attempt"。归属在 fork 返回那一刻确定，
  之后不因状态变化而转移。
- **R2 组归属**：进程组残余（包括主进程的后代）归旧 attempt 管理，**不归当前 attempt**。
  当前 attempt 只负责"等它排空"，不负责"认领它"。
- **R3 身份三元组**：判定一个进程"是不是我的"，必须同时满足
  `pid 精确匹配` ∧ `创建时代际 == 当前记录的时代际` ∧ `pgid 属于该代际的组`。
  只靠 `kill(pid, 0)` 判存活是不够的（PID 复用会让它误判为"还活着"）。
- **R4 代际隔离**：旧代际的异步结果（收尸回调、清理回调、扫描结果）**只能被记录，
  不能被当作当前 attempt 的推进依据**；当前 attempt 的状态与资源账目不得因它改变。
- **R5 资源事实优先**：任何"已清理"的结论都必须来自操作系统事实，不能来自意图、
  不能来自"我发过信号了"、不能来自"主进程退了"。
- **R6 reset 只清账**：`reset` 清引用、清 `cause`、清通知记录，**不灭任何进程**。
  它能把 `FAILED` 变回 `STOPPED` 的唯一前置是"资源已事实上清干净"。
- **R7 清理失败保持 FAILED**：清理动作失败（超时后仍无法终止 / 关闭 fd 失败 /
  组无法排空）必须留在 `FAILED`，`clear_result = FAILED`，不许落 `STOPPED`。
- **R8 未清理不许新实例**：残留资源未清完时，即使收到启动请求也只能排队
  （`pending_start`），不许开新 attempt。

## 2. PID 生命周期

真实事实链：`fork()` 成功 → `pid` 存在且是"我的直接子进程" → 子进程 `exec` 成功或失败
（exec 失败由子进程通过握手管道回报，不靠退出码猜） → 子进程退出变成 zombie →
`waitpid(pid, …)` 收尸 → PID 与 fd 一起消失。

要点：

- `proc_exists` 的真值来源只能是"fork 成功且尚未收尸"。zombie 也算存在：
  未收尸就仍然是父进程的责任，`is_settled()` 不许为真。
- 退出证据 `has_exit_status` / `exit_status` 只在 `waitpid` 返回后写入；
  `WIFSIGNALED` 时写信号号（低 7 位，1..64），`WIFEXITED` 时写退出码（8..15 位）。
  `EINTR` 只重试，不产生证据；`ECHILD` 表示"已经被别人收走了"，按归属错误处理，
  不当成正常退出。
- 一个 attempt 只有一个直接子进程（M1 的单槽模型），R1 不扩展成多进程管理；
  后代进程只以"组成员"身份出现，不作为独立被管理对象。

## 3. 进程组与排空

dinit 的参照（`dinit-master` 源码）：子进程在 `run-child-proc.cc:281` 调 `setsid()`
成为会话 + 组首，或在 `:297` 调 `setpgid(0,0)` 自成一个组；发信号时
`baseproc-service.cc:402-409` 先 `getpgid(pid)` 再 `kill(-pgid, signo)` 打整组；
停止超时后 `proc-service.cc:923` 用 `kill(-pgid, SIGKILL)`。

但 dinit **不判断"组是否空"**：它的停止完成以直接子进程退出为准（SIGCHLD 收尸），
残留后代交给 cgroup（`run_in_cgroup`）或下一次关机时的 `kill(-1)` 兜底。
Keel 的要求更严，差别必须写清：

- **R9 组排空判据**：`group_empty` 的真值来源是"组内已无任何进程"，判定手段按顺序：
  1. `kill(-pgid, 0)` 返回 `-1` 且 `errno == ESRCH` → 组空；
  2. 返回 `0` 或 `EPERM` → 组内仍有进程（`EPERM` 说明有别人家的进程在同组，同样不算空）；
  3. 组首已被收尸、`pgid` 可能被复用，此时**不许**再用 `kill(-pgid,0)` 判定，
     改用"该组内进程均为本 attempt 记录过的 PID 集合子集"这一正向清单核验。
- **R10 主进程退出 ≠ 组空**：主进程被收尸后，后代仍在同组存活是合法且常见的情形
  （守护进程常见的 double-fork 落点）。此时 `proc_exists = false` 但 `group_empty = false`，
  `is_settled()` 必须为假——这正是真实测试要抓的那一类。
- **R11 组不跨 attempt**：新 attempt 必须新开一个组（新的 `setsid`/`setpgid`），
  pgid 不得与旧 attempt 的组相同；旧组排空是旧 attempt 的收尾条件，不是新 attempt 的前置。
- **R12 信号顺序**：停止先 `SIGTERM` 打整组，等一个显式期限（由调度层给，不由状态机定时），
  仍排不空再 `SIGKILL` 打整组。两次都打组，不打单个 PID——打单个 PID 会把后代漏掉。

## 4. 文件描述符

- **R13 CLOEXEC**：管理端持有的所有 fd（事件管道、日志、控制 socket、pidfd）
  一律 `O_CLOEXEC` / `FD_CLOEXEC`，子进程 exec 后不得继承。
- **R14 服务 fd**：服务自己需要继承的 fd（socket 激活、日志重定向）必须在 fork 前显式
  标记为非 CLOEXEC，且登记在"本轮 fd 表"里；表随 attempt 建立、随 attempt 结束销毁。
- **R15 不跨代复用**：新 attempt 不得继承或复用旧 attempt 的 fd 编号；旧 attempt 的 fd
  在 attempt 结束（组排空 + 收尸完成）时统一关闭。
- **R16 无泄漏判据**：一个 attempt 结束后，管理端 `open` 数必须回到开轮前的基线
  （真实测试用 `ls /proc/self/fd` 计数或 `open`/`close` 记账，不靠 eyeball）。

## 5. 清理契约

清理不是"发个信号就完"，它有四个必须分开记录的事实：

1. 信号已发出（`action_inflight`）；
2. 直接子进程已收尸（`proc_exists = false`，退出证据已写）；
3. 组已排空（`group_empty = true`）；
4. 本轮登记的 fd 已关闭（`fd 表为空`）。

`is_settled()` 的现有定义是"无存活进程 ∧ 组空 ∧ 无在途动作 ∧ 无延迟任务"，
接真实资源后它的每个输入都对应上面 2/3/1 三项事实，`delayed` 对应"还有定时器等在那"。
**清理完成 = 2 ∧ 3 ∧ 4 同时成立，且没有在途动作。** 缺一项就还在 `FAILED(TERMINATING)`。

清理失败（R7）：`kill` 打不动、组在期限后仍有成员、fd 关闭报错，都写 `clear_result = FAILED`
并留 `FAILED`。此时 `cause` 保持第一次写入的值（写一次即锁），不许被"清理失败"覆盖成新原因。

## 6. 五态与真实资源事实的映射表

| 状态 | `proc_exists` | `group_empty` | `action_inflight` | `delayed` | 进入该态的真实依据 |
| --- | --- | --- | --- | --- | --- |
| `STOPPED` | false | true | false | false | 没有本 attempt 的子进程、没有本 attempt 的组残余 |
| `STARTING` | fork 前 false；fork 后 true | 新组尚未建立 → 视为 true | fork/exec 握手在途 → true | 退避/激活 → true | fork 已发起，或等 exec 握手 |
| `RUNNING` | true | false | false | false | 已收 exec 成功，子进程与组都在 |
| `STOPPING` | 收尸前后都可能 | false（这正是它在等的东西） | 信号已发 → true | false | 停止意图已生效，等收尸 + 组排空 |
| `FAILED(TERMINATING)` | 任意 | 任意（未排空就是 false） | 任意 | 任意 | 出现失败事实，但资源还没清完 |
| `FAILED(SETTLED)` | false | true | false | false | 上面四项事实全部成立 |

字段级来源：`has_exit_status` / `exit_status` ← `waitpid` 的 `wstatus`；
`group_empty` ← R9 的判据；`action_inflight` ← 信号已发未收尸 / 回调未返回；
`delayed` ← 定时器或激活等待存在；`refs` ← 启动方计数（仍不含来源身份，见 §7）。

## 7. 未决，不许在 R1 里顺便解决

- `refs` 是聚合计数，不带来源身份。R1 的真实进程测试**不给它背书**：多来源撤销
  （`DEPS_FAILED` / `STOP_REQ` 各撤一份）仍按 `docs/PLAN-TESTS.md` §12.6 登记为未决，
  等 `INTERNAL_RELEASE` / `UNPIN` 一起引入按来源拆分的结构。
- `pidfd` 是否采纳未定。它能消除 PID 复用带来的竞态，但会引入 Linux-only 依赖，
  与 `docs/PORTABILITY.md` 的可移植口径冲突；R1-B 之前必须裁定。
- 是否用 cgroup 作为"排空"的权威判据未定。用 cgroup 更可靠（`cgroup.kill`、`cgroup.events`），
  但要求 cgroup v2 已挂载；R9 目前给的是"不用 cgroup 也能成立"的最小判据。

## 8. R1-A 明确不做

`Job`、第六态、重设计五态、完整依赖管理、自动重启策略、完整 PID 1 启动流程、
生产级配置解析与服务描述文件、未验证的性能优化、`refs>1` 的来源拆分。
