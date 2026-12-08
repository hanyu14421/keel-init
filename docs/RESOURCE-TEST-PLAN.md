# 真实资源生命周期验证计划（R1-A 第二轮）

状态：**第二轮修订稿，等待复审**。只写"要验证什么、什么算失败"，不写生产资源管理代码；
`src/` 一行未改，M1 的五态语义是稳定基线。配套约束见 `docs/RESOURCE-MODEL.md`
（归属与清理契约，规则 R1–R19、启动规则 S1–S4，本文引用其编号）。

本轮按评审意见改了四处：RT-06 的 `ECHILD` 三分、RT-09 拆成两个目标、RT-12 换成真实有效的
清理失败构造、补 `svcprobe` 的收尸责任与 exec 握手约定。

## 1. 分四个小阶段，不一次做完

- **R1-A（本次）**：资源模型 + 测试辅助程序设计 + 五态映射表 + 本计划。纯文档。
- **R1-B**：单进程真实生命周期。`fork` / `exec` / 退出 / `waitpid` / `TERM` / `KILL`，
  验证单进程的创建与清理闭环。仍**不接状态机**。
- **R1-C**：进程组与旧 attempt 隔离。后代进程、残留、异步清理、代际隔离。
- **R1-D**：把真实资源事实接进五态状态机，验证 `FAILED` / `SETTLED` / `RESET` / 新 attempt。

每阶段结束都要能回答"这一步抓到了什么"，抓不到就说明场景设计不够狠，而不是"通过了"。

**R1-B 的许可边界**（过审后开工时按这张单子自我约束）：允许 `fork`、exec 成败握手、
`waitpid`／`EINTR`／`ECHILD`、`SIGTERM`／`SIGKILL`、单进程退出与收尸；
不允许做进程组整树排空方案、不允许接五态状态机、不允许改 `is_settled()` 语义。
"单进程测试过了"不许说成"进程树排空已解决"。

## 2. 测试辅助程序（R1-A 交付的设计）

名字：`tests/helpers/svcprobe`（一个可执行，模式由参数选）。**独立于被测状态机**，
不 import `keel_lifecycle.c` 的任何东西；它只做进程与 fd 的事，判定由测试侧做。

### 2.1 通道约定

- fd 3：通知管道（子进程 → 测试）。文本行：`READY <pid>\n`、`CHILD <pid>\n`
  （每创建一个后代报一次）、`DONE <kind> <value>\n`。
- fd 4：命令管道（测试 → 子进程）。行命令：`spawn <n>`、`close-fd <n>`、`quit`。
- fd 5：exec 状态管道（`exec-fail` 与正常 exec 共用）。**写端在子进程侧设 CLOEXEC**：
  父进程读到 EOF（写端已关/已 exec 成功）= exec **成功**；读到 `EXECFAIL <errno>\n` = exec **失败**，
  子进程随即 `_exit(127)`。这是区分 exec 成败的唯一依据，**不许用退出码猜**。
- 退出码：`0` 正常、`3` 收到并处理了 `SIGTERM`、`127` exec 失败、其他非零按该模式约定。
- `svcprobe` 自己不 sleep 轮询、不主动退出（除模式规定），所有等待都是阻塞读 fd 4。

### 2.2 模式

- `ok`：写 `READY` 后立即 `_exit(0)`。验证基本收尸与退出码 0。
- `exit-code <n>`：写 `READY` 后 `_exit(n)`。验证非零退出码写入 8..15 位。
- `sleep`：写 `READY` 后阻塞在 fd 4。验证长存与 TERM/KILL。
- `ignore-term`：`signal(SIGTERM, SIG_IGN)` 后写 `READY` 并长存。验证"TERM 打不动 → 期限后 KILL"。
- `spawn <n>`：创建 n 个后代（后代继承同一进程组，写 `CHILD <pid>` 回报），主进程长存。
  验证组内多进程与整组信号。
- `parent-exit`：创建 1 个长存后代后，主进程立即 `_exit(0)`。验证"主进程退出但组未空"。
- `exec-fail`：`execv("/nonexistent/keel-probe", …)`，走 fd 5 报 `EXECFAIL`。验证启动失败路径。
- `hold-fd <path>`：打开 `path` 持有并写 `READY`；`close-fd` 命令后关闭并回报。
  验证 fd 记账与泄漏判据。**注意：它只能验证 fd 记账，不能用来制造"无法杀死进程"。**
- `fd-count`：写 `READY` 前把 `/proc/self/fd` 条目数写进通知行（排除遍历自身占用的那个 fd）。
  用于继承核对。
- `escape-group`：**本轮新增**。后代报 `CHILD` 后 `setsid()` 脱离原组并长存，
  用来构造"组检测为空但进程仍在"的场景（见 RT-12b）。

### 2.3 收尸责任（本轮补上）

- 测试主进程必须 `prctl(PR_SET_CHILD_SUBREAPER, 1)`：`parent-exit` 与 `escape-group` 的后代
  会孤儿化，若测试侧不是 subreaper，它们会被 PID 1 收走，测试既观察不到也收不了尸。
- **谁是收尸者**：`svcprobe` 只负责"汇报自己创建的后代 PID"，**收尸一律在测试主进程**；
  `svcprobe` 自己只在 `spawn` 模式下按需回收自己的直接子进程以免僵尸堆积，具体到哪个模式
  由实现写清，**不许两个进程都去收**。重复收尸的 `ECHILD` 按 RT-06 三分处理。
- 子进程集合必须可枚举：测试侧维护 `{pid, gen, pgid}` 三元组表，用它核验 R3。

### 2.4 确定性纪律

- **不许用固定 sleep 碰运气**。等待一律用"fd 3 / fd 5 上出现约定行"、
  `waitid(P_PID, pid, WNOHANG|WEXITED)`（或裁定后采纳的 pidfd）显式轮询，加统一截止时间。
- 每个场景有**一个总期限**（默认 2s，CI 上 5s），超期即判失败并打印当时的事实快照，
  不许"再等等看"。
- `SIGCHLD` 处理器只做 `waitpid` 收尸并写自管道；判定逻辑在主循环，不在信号处理里。

## 3. 场景清单（预期结果 / 失败条件）

编号稳定，R1-B 起逐条实现；每条都写"通过的样子"和"判失败的信号"。

### R1-B：单进程真实生命周期

**RT-01 `ok` 立即成功退出**
预期：`fork` → `READY` → 收尸 `WIFEXITED` exit 0 → `proc_exists=false` → 组检测空 → `is_settled()` 真。
失败的样子：收尸前就判 settled；`exit_status` 不在 8..15 位；组判空但仍有成员。

**RT-02 `exit-code 7`**
预期：`exit_status == 7 << 8`，`cause` 落"退出失败"一类。
失败的样子：把退出码写进低 7 位；或根本不写退出证据。

**RT-03 `exec-fail`**
预期：fd 5 读到 `EXECFAIL` → 按 `EXEC_FAILED` 直接判失败（不等退出码）；
因从未真正运行、资源本就干净 → `FAILED(SETTLED)`。
失败的样子：靠退出码 127 推断 exec 失败；落 `FAILED(TERMINATING)` 却没有可等的资源；
fd 5 读到 EOF 却判 exec 成功（说明 CLOEXEC 没生效）。

**RT-04 `sleep` + `SIGTERM`**（R1-B 只做单 PID；整组形式留 R1-C 重做）
预期：`kill(-pgid, TERM)` → 信号 15 收尸 → 组检测空 → settled。
失败的样子：打单个 PID（后代漏掉）；`EINTR` 当失败；`kill()` 一返回就置"在途动作"（违反 §5.2）。

**RT-05 `ignore-term` + 期限后 `SIGKILL`**（同上，R1-B 单 PID）
预期：TERM 不退出 → 到期 `kill(-pgid, KILL)` → 信号 9 收尸 → settled；期间不得提前宣称已停。
失败的样子：TERM 后就判 settled；KILL 打单个 PID。

**RT-06 重复收尸与 `ECHILD`（三分，本轮修正）**
预期：三种情况各自判定，不归成同一种：
①已由本管理器成功收尸、再次查询 → `ECHILD` 是**正常结果**，记"预期无子进程"；
②子进程被其他代码提前收尸 → 属**所有权账目错误**（管理器的账错了）；
③一个真实存在、确属本进程的子进程，却**从未登记进资源账本**，内核仍把尸体交给我们 →
属**归属错误**（能收尸不等于该收）。不用「不存在的 PID」测这一条：那只能证明 `waitpid`
对非子进程返回 `ECHILD`，说明不了归属。
失败的样子：把 ② 当 ① 吞掉；或把 ③ 当"反正已经收过了"放过；或用同一条日志掩盖三种。

### R1-C：进程组、残留与代际隔离

**RT-07 `spawn 2` + `sleep`**
预期：组内 3 个进程；整组 TERM 后全退；组检测在全部消失后才为空。
失败的样子：只收主进程就判组空；事后 `kill(-pgid,0)` 仍返回 `0`（有遗留）。

**RT-08 `parent-exit`（主退、后代留）**
预期：收尸后 `proc_exists=false` 但组检测非空，`is_settled()` 假，留 `FAILED(TERMINATING)` / `STOPPING`。
失败的样子：主进程一退就判 settled。

**RT-09a 旧 attempt 的资源记录不被新 attempt 的账目覆盖（拆自 RT-09）**
预期：旧 attempt 的 PID 记录、退出证据、fd 记录只写进旧账目；新 attempt 的
`proc_exists` / `refs` / `cause` / 退出证据不受影响（R2 / S3 / S4）。
写法：用"旧记录表"与"当前帧"两个对象分别核对。**不要求旧残留存在的同时新 attempt 在跑**
——按 S2 那本来就不允许，制造这种帧等于制造非法帧。

**RT-09b 旧资源未清完时，启动请求必须排队、不得创建进程（拆自 RT-09）**
预期：旧 attempt 未 settled 时投递 `START_REQ` → `pending_start = true`、`refs` 入账、
**不 fork 任何进程**（用 `fork` 计数或 fd 事件核对）、状态不进入 `STARTING`。
失败的样子：创建了进程；或把请求直接丢掉（既不排队也不记账）。

**RT-10 旧代际异步结果不污染当前轮（R4）**
预期：把旧 attempt 的收尸 / 清理回调延迟到新 attempt 开轮后再投递，新 attempt 的状态、
`refs`、`cause`、退出证据全不变，只记一条审计。
失败的样子：改了任一字段；或推进了状态。

**RT-11 组存在性检测 vs 资源所有权证明（本轮改写）**
预期：`kill(-pgid, 0)` 三种返回分别可得 `ESRCH`（此刻无成员）/ `0`（有成员且有权）/
`EPERM`（有成员但无权限），且**只把存在性结论当结论**；组首被收尸后 pgid 数值仍可能有效，
不得据此停用检测；不得用"记录过的 PID 子集"下"已排空"结论（R9c）。
失败的样子：`EPERM` 当空；组首回收后就断言"组已消失 / 不可再用"；
把 PID 子集核验写成排空证明。

### R1-D：接入状态机与失败路径

**RT-12a 清理动作失败的错误处理（受控注入，本轮改写）**
背景：普通环境里 `SIGKILL` 几乎不可能失败，"持有 fd"也不能让进程免于 KILL
（进程一死持有者的 fd 自然关闭），所以原来 `hold-fd` + 忽略 TERM 的构造不成立。
改为**故障注入替身**：让 `kill` 返回 `EPERM`、让 `close` 返回 `EBADF`
（可替换薄封装或 `LD_PRELOAD`），验证错误路径：`clear_result = FAILED`、
`cause` 不被覆盖，且**必须区分两种后续**（R19a / R19b）：
还有可执行动作（重试/等确认）→ `action_inflight` 为真、留 `FAILED(TERMINATING)`；
已无可执行动作 → 必须承认此时 `is_settled()` 会算成真（R19c 的缺口），
测试只能判"暴露并记录缺口"，不能判"已阻止 settled"。
失败的样子：注入后判完成；`cause` 被"清理失败"覆盖；注入没命中却当通过
（必须打印注入命中计数）；把 `clear_result = FAILED` 当成"已阻止 settled"。
**替身只证明错误处理路径成立，不证明内核行为。**

**RT-12b 组检测为空但进程仍在（真实的危险场景，本轮新增）**
背景：`escape-group` 的后代 `setsid()` 脱离原组后，旧组检测为空但进程活着，
这就是"账面已清完、实际泄漏"。
预期：测试必须**能发现这种不一致**（靠 subreaper 收尸链或 pidfd 集合看到该后代仍存在），
结论必须是"存在性检测不足以判 settled"，状态侧不得因此落 `STOPPED`、不得放行 `reset`。
失败的样子：组检测一空就判 settled；或测试根本观察不到逃逸后代（说明 subreaper 没设）。

**RT-13 未 settled 的 `FAILED` 拒 `reset`（R6 / S2）**
预期：`reset` 被拒（`reset_rejected`），`refs` 与进程都不动；旧 attempt 账目结清后才接受。
失败的样子：未结清也接受 reset 并开新轮；或 reset 把残留"凭空消掉"。

**RT-14 fd 契约（R13–R17）**
预期：`fd-count` 在 exec 前后一致（管理端 fd 全 CLOEXEC）；`hold-fd` 场景后管理端 open 数
回基线——用"记账 + 基线复核两次一致"判，排除 `/proc/self/fd` 遍历自身占用的 fd；
新 attempt 不继承旧 attempt 的打开文件描述、不使用旧记录；旧 attempt 的异步关闭
不会关掉新 attempt 复用同一编号的 fd；`close()` 的 `EINTR` 不做盲重试。
失败的样子：子进程看到管理端 fd；单次读数不一致就断言泄漏；关错编号（关掉新 attempt 的 fd）；
在 `EINTR` 上反复重试关闭。

**RT-15 真实事实驱动五态（映射表逐行核对）**
预期：`RESOURCE-MODEL.md` §6 每一行都能在真实场景里被观测，逐行一条断言。
失败的样子：某行在真实场景无法成立（说明映射表错）；或进入某态时事实不符。

**RT-16 `clear_result` 阻止不了 settled（反例，钉住模型缺口）**
目的：钉死"清理结果 ≠ 资源是否清完"，防止后人以为设了 `clear_result = FAILED` 就安全。
帧：`STOPPED`/`FAILED` 状态下 `proc_exists = false`、`group_empty = true`、
`action_inflight = false`、`delayed = false`、`clear_result = FAILED`
→ 断言 **`is_settled() == true`**，并在输出里写明"这是缺口，不是通过"。
实现形态：只需要喂事实，不需要 `fork`，所以可在现有纯状态机测试里做（本轮只给判据，不写代码）。
失败的样子：这条断言写成"期望为假"（那是在改预期迁就模型）；或测完就当"FD 失败路径已闭合"。

**RT-17 `is_settled()` 不是进程树清空的充分证明（结论性检查）**
目的：把"判据齐了 ≠ 树空了"写成可执行的事实链，而不是一句注释。
预期：用 `parent-exit` + `escape-group` 造出"主进程已收尸、原组 `ESRCH`、逃逸后代仍活"的帧，
断言此时四字段全齐、`is_settled()` 为真，同时断言**观测到后代仍存活**，
并在报告里写明"该判据不能读作进程树已清理"。
失败的样子：只造帧不观测后代（等于没测）；或据此宣称"组排空已解决"。

## 4. CI 与本地约束

- CI 22 个 job 都能 `fork` / `waitpid` / 发信号；`musl static` 在 Alpine 上同样可以。
  **cgroup v2 可写性未验证**，因此任何判据都**不依赖 cgroup**（§3.3 只列候选，未选定）。
- Sanitizer job（ASan / UBSan / LSan / TSan）会跑这些真实场景：`fork` 后子进程里 ASan 的行为、
  LSan 对 fd 与内存的记账都要重新确认。出现假阳性要**记录原始输出**，不许为绿关检查。
- 本地（gcc 11.4.0、uid 1234、无 root）：`setsid` / `setpgid` / `kill(-pgid)` 对自有子进程可用；
  `prctl(PR_SET_CHILD_SUBREAPER)` 普通用户可调；cgroup 与降权操作不可用；`/proc/self/fd` 可读。
- 容器内 PID 命名空间使 PID 复用更频繁，RT-09a / RT-11 / RT-12b 更容易暴露问题，需记录运行环境。

## 5. R1-A 的验收：只审文档

审四件东西：`docs/RESOURCE-MODEL.md`（归属 / 清理 / fd / 在途动作契约、R9 的能力边界、
S1–S4 启动规则）、本文件的场景与失败条件、`svcprobe` 的模式与收尸责任设计、
以及 `RESOURCE-MODEL.md` §6 的映射表。过审后才写 R1-B，且 R1-B 仍不接状态机。
