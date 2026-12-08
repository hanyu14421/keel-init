# 真实资源生命周期验证计划（R1-A）

状态：**冻结候选，等待评审**。本文件只写"要验证什么、什么算失败"，不写生产资源管理代码；
状态机一行不动，M1 的五态语义是稳定基线。

配套约束在 `docs/RESOURCE-MODEL.md`（归属与清理契约，规则编号 R1–R16，本文引用其编号）。

## 1. 分四个小阶段，不一次做完

- **R1-A（本次）**：资源模型 + 测试辅助程序设计 + 五态映射表 + 本计划。纯文档。
- **R1-B**：单进程真实生命周期。`fork` / `exec` / 退出 / `waitpid` / `TERM` / `KILL`，
  验证单进程的创建与清理闭环。仍**不接状态机**。
- **R1-C**：进程组与旧 attempt 隔离。后代进程、残留、异步清理、代际隔离。
- **R1-D**：把真实资源事实接进五态状态机，验证 `FAILED` / `SETTLED` / `RESET` / 新 attempt。

每阶段结束都要能回答"这一步抓到了什么"，抓不到就说明场景设计不够狠，而不是"通过了"。

## 2. 测试辅助程序（R1-A 交付的设计）

名字：`tests/helpers/svcprobe`（一个可执行，模式由参数选）。**独立于被测状态机**，
不 import `keel_lifecycle.c` 的任何东西；它只做进程与 fd 的事，判定由测试侧做。
这样状态机接真实资源之前，进程行为本身就能被单独验证。

### 2.1 约定

- fd 3：通知管道（子进程 → 测试）。首个字节起是文本行，`READY <pid>\n`、
  `CHILD <pid>\n`（每创建一个后代报一次）、`DONE <kind> <value>\n`。
- fd 4：命令管道（测试 → 子进程）。行命令：`spawn <n>`、`close-fd <n>`、`quit`。
- 退出码：`0` 正常、`3` 收到并处理了 `SIGTERM`、`其他非零` 按该模式约定。
- `svcprobe` 自己不 sleep 轮询、不主动退出（除模式规定），所有等待都是阻塞读 fd 4。

### 2.2 模式

- `ok`：写 `READY` 后立即 `_exit(0)`。验证基本收尸与退出码 0。
- `exit-code <n>`：写 `READY` 后 `_exit(n)`。验证非零退出码写入 8..15 位。
- `sleep`：写 `READY` 后阻塞在 fd 4。验证长存与 TERM/KILL。
- `ignore-term`：`signal(SIGTERM, SIG_IGN)` 后写 `READY` 并长存。验证"TERM 打不动 → 期限后 KILL"。
- `spawn <n>`：创建 n 个后代（后代继承同一进程组，写 `CHILD <pid>` 回报），主进程长存。
  验证组内多进程与整组信号。
- `parent-exit`：创建 1 个长存后代后，主进程立即 `_exit(0)`。验证"主进程退出但组未空"。
- `exec-fail`：被 `execv("/nonexistent/keel-probe", …)`，必然失败。验证启动失败路径。
- `hold-fd <path>`：打开 `path` 持有并写 `READY`；`close-fd` 命令后关闭并回报。
  验证 fd 记账与泄漏判据。
- `fd-count`：写 `READY` 前把 `ls /proc/self/fd` 的条目数写进通知行。用于继承核对。

### 2.3 确定性纪律

- **不许用固定 sleep 碰运气**。等待一律用"fd 3 上出现约定行"或 `pidfd`（若裁定采纳）
  或 `waitid(P_PID, pid, WNOHANG|WEXITED)` 的显式轮询加统一截止时间。
- 每个场景有**一个总期限**（默认 2s，CI 上 5s），超期即判失败并打印当时的事实快照，
  不许"再等等看"。
- `SIGCHLD` 处理器只做 `waitpid` 收尸并写自管道；判定逻辑在主循环，不在信号处理里。
- 子进程集合必须可枚举：测试侧自己维护 `{pid, gen, pgid}` 三元组表，用它核验 R3，
  不靠"猜哪个是我的"。

## 3. 场景清单（预期结果 / 失败条件）

编号稳定，R1-B 起逐条实现；每条都写"通过的样子"和"判失败的信号"。

### R1-B：单进程真实生命周期

**RT-01 `ok` 立即成功退出**
预期：`fork` 成功 → `READY` → 收尸得 `WIFEXITED`、exit 0 → `proc_exists=false` →
组空 → `is_settled()` 真。
失败：收尸前就判 settled；`exit_status` 编码不在 8..15 位；组判为空却仍有成员。

**RT-02 `exit-code 7`**
预期：`exit_status == 7 << 8`，`cause` 落 `EXIT_FAILURE` 一类。
失败：把退出码写进低 7 位（与信号号混淆）；或者根本不写退出证据。

**RT-03 `exec-fail`**
预期：子进程经握手回报 exec 失败；父进程不等退出码就把本轮判失败（`EXEC_FAILED`），
且**因为从未真正运行**，资源本来就是干净的 → `FAILED(SETTLED)`。
失败：等子进程退出码来推断 exec 失败；或落 `FAILED(TERMINATING)` 却没有任何资源可等。

**RT-04 `sleep` + `SIGTERM`**
预期：整组 `SIGTERM` → 子进程退出（信号 15）→ 收尸 → 组空 → settled。
失败：只对 PID 打信号导致后代漏掉（RT-07 才完全暴露，但此处已可核对信号调用是否打组）；
或 `EINTR` 被当成失败。

**RT-05 `ignore-term` + 期限后 `SIGKILL`**
预期：TERM 不退出 → 到期打 KILL（信号 9）→ 收尸 → 组空 → settled；
期间状态不得提前宣称"已停"。
失败：TERM 之后就判 settled；或 KILL 仍打单个 PID。

**RT-06 重复收尸 / 提前退出**
预期：子进程先于测试就绪退出时，`waitpid` 仍能取到状态；第二次 `waitpid` 得 `ECHILD`，
按"归属错误"记一次明确诊断，**不产生第二次退出证据**。
失败：把 `ECHILD` 当正常退出再写一次证据；或覆盖已写好的 `exit_status`。

### R1-C：进程组与旧 attempt 隔离

**RT-07 `spawn 2` + `sleep`**
预期：组内 3 个进程（主 + 2 后代）；`kill(-pgid, TERM)` 后三个都退；
组空判据在三个都收尸/消失后才为真。
失败：只收主进程就判组空；或后代被遗留（用 `kill(-pgid,0)` 事后核验仍活在）。

**RT-08 `parent-exit`（主退、后代留）**
预期：主进程收尸后 `proc_exists=false` 但 `group_empty=false`，`is_settled()` 为假，
状态留在 `FAILED(TERMINATING)` 或 `STOPPING`，等组排空。
失败：**这是本条的核心**——主进程一退就判 settled / 落 `STOPPED`。

**RT-09 旧 attempt 残留不被新 attempt 认领**
预期：旧 attempt 的组里还有进程存活时，新 attempt 开轮后 `proc_exists` 只反映自己的子进程，
组判据只看自己的组；旧组用自己的 pgid 独立核验（R2/R3/R11）。
失败：新 attempt 的 `group_empty` 被旧组"污染"成 false；或旧 PID 被写进新 attempt 证据。

**RT-10 旧代际异步结果不污染当前轮（R4）**
预期：把旧 attempt 的收尸/清理回调延迟到新 attempt 已经开轮之后再投递，
新 attempt 的状态、`refs`、`cause`、退出证据全部不变（只允许记一条审计）。
失败：旧回调改了任一字段；或旧回调把当前轮推进了状态。

**RT-11 组排空判据的三种返回（R9）**
预期：`ESRCH` → 空；`0` → 非空；`EPERM` → 非空。组首被收尸后不得再用 `kill(-pgid,0)`
单独判定，必须走"记录过的 PID 子集"核验。
失败：`EPERM` 被当成空；组首消失后仍凭 `kill(-pgid,0)` 断言空/非空。

### R1-D：接入状态机与失败路径

**RT-12 清理失败留 FAILED（R7）**
预期：KILL 后组在期限内仍不空（用 `hold-fd` + 忽略 TERM 的后代构造）→ `clear_result=FAILED`、
状态留 `FAILED(TERMINATING)`，`cause` 保持首次写入值。
失败：清不掉却落 `STOPPED`；或 `cause` 被"清理失败"覆盖。

**RT-13 未 settled 的 FAILED 拒 reset（R6/R8）**
预期：`reset` 被拒（`reset_rejected`），`refs` 不变、不灭任何进程；组排空后再 `reset` 才接受。
失败：reset 把残留进程"凭空消掉"（记账与事实不一致）；或未排空也接受 reset 并开新轮。

**RT-14 fd 契约（R13–R16）**
预期：`fd-count` 在 exec 后与 exec 前基线一致（管理端 fd 全 CLOEXEC）；
`hold-fd` 场景结束后管理端 open 数回到开轮前基线；新 attempt 的 fd 编号不复用旧 attempt 的。
失败：子进程看到管理端 fd；attempt 结束后 open 数高于基线；新旧 attempt fd 编号相同还被当作同一资源。

**RT-15 真实资源事实驱动五态（映射表逐行核对）**
预期：`docs/RESOURCE-MODEL.md` §6 每一行都能在真实场景里被观测到：
`STOPPED` 要四项全干净、`RUNNING` 要 proc 与组都在、`STOPPING` 要 `group_empty=false`、
`FAILED(SETTLED)` 要四项事实齐全。逐行给一条断言。
失败：某一行在真实场景里无法成立（说明映射表错了），或某状态被进入时事实不符。

## 4. CI 与本地约束（先把限制写清，避免后面当"通过"）

- 远端 CI 的 22 个 job 里，`fork`/`waitpid`/信号都可跑；`musl static` 在 Alpine 上同样可跑。
  **cgroup 可写性未验证**，R9 的判据不依赖 cgroup，正是为此。
- Sanitizer job（ASan/UBSan/LSan/TSan）会跑这些真实场景：`fork` 后子进程里 ASan 的行为、
  LSan 的 fd 记账都要重新确认；若某个 sanitizer 与 `fork` 组合出假阳性，**记录原始输出**，
  不许为了绿去关检查。
- 本地（gcc 11.4.0、uid 1234、无 root）：`setpgid`/`setsid`/`kill(-pgid)` 对自有子进程可用，
  不可用的只有 cgroup 与降低权限的操作；`/proc/self/fd` 可读。
- 受限环境（容器内 PID 命名空间）里 PID 复用更频繁，RT-09/RT-11 反而更容易暴露问题，
  这是好事，但要记录"在哪个环境跑"。

## 5. R1-A 的验收：只审文档，不审代码

审的对象是四件东西：`docs/RESOURCE-MODEL.md` 的归属与清理契约、
本文的场景与失败条件、`svcprobe` 的模式设计、以及 `RESOURCE-MODEL.md` §6 的映射表。
过审后才写 R1-B；R1-B 仍不接状态机，避免"实现反过来决定语义"。
