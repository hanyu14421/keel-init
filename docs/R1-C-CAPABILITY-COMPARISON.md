# R1-C 能力比较：进程域、逃逸后代、资源归属

本文只做研究、比较和“能不能证明”的分析，**不含任何实现决定**。
评审通过之前，不许据此改代码。

## §0 本轮严格限制

以下六条写在本轮全程有效，任何一条被打破，本文即作废重写：

1. 不修改 `src/`（含 `keel_lifecycle.*`、`keel_invariants.*`）。
2. 不增加状态、不增加 `keel_unit` 字段。
3. 不改变 `is_settled()` 的判据，包括不为了“看起来更完整”而往里塞新事实。
4. 不实现 cgroup v2、pidfd、subreaper 三者中的任何一个，连探测代码都不写。
5. 不提前决定最终后端，也不在本文里用“我们选 X”这种句式。
6. 不把任何降级方案描述成与完整资源树管理等价。

本文出现的所有“能证明 / 不能证明”，指的都是**机制本身给出的证据强度**，
不是 keel-init 当前代码已经做到的事。

---

## §1 三个机制不在同一层，不能写成三选一

### §1.1 各自真正解决的问题

| 机制 | 真正解决的问题 | 明确不能解决的问题 |
| --- | --- | --- |
| cgroup v2 | 进程**属于哪个域**（资源域 / 归属域）、整域**存活检测**、整域**批量终止** | 单个进程的身份稳定、尸体的回收责任 |
| pidfd | **单个进程的身份稳定**（PID 数值复用不再影响判断）、对单个进程**无竞态地发信号**、单个进程的**退出/被收尸时刻** | 进程树的资源域；它只指一个 task，不指一棵子树 |
| subreaper | **孤儿后代的接管**（谁变成我的孩子、谁该被我 `waitpid`） | 不给资源域、不给身份稳定、不保证覆盖所有后代 |
| PGID（`setsid`/`setpgid` + `kill(-pgid)`） | 以“进程组”为粒度的**粗粒度批量终止** | 组不是资源域；成员可主动迁出组；组首死亡不使组消失（R1-A 已冻结） |

因此本文的比较对象不是“三选一”，而是**若干组合**，以及组合之后
“六个问题各自能被回答到什么程度”。

### §1.2 两个最容易混淆的点（评审特别要求单独写）

**（a）`cgroup.events` 的 `populated` = 0，不等于所有子进程都已 `waitpid` 收尸。**

内核文档对 `populated` 的定义是“该 cgroup 及其后代中**是否还有活着的进程**”
（`Documentation/admin-guide/cgroup-v2.rst`，`cgroup.events` 一节：
“1 if the cgroup or its descendants contains any live processes; otherwise, 0”）。
“活着”与“尸体已被回收”是两件事：

- 进程退出后先成为僵尸，尸体要等到父进程（或 subreaper、或 PID 1）`waitpid` 才消失；
- 僵尸**不是活进程**，所以 `populated` 可以在尸体尚未回收时就已经是 0；
- 反过来，只要还有一个活着后代，`populated` 就是 1，与“是否登记进账本”无关。

结论：`populated` 只能回答“域内还有没有活人”，**不能**代替收尸完成的证据。
这正是 R1-A 里 R9b/R9c 的分工（存在性检测 ≠ 所有权已清），换到 cgroup 上仍然成立。

**（b）pidfd 解决的是“身份和操作对象”，不等于“资源域”。**

`pidfd_open(2)` 得到的是“指向某个 task 的 fd”（Linux 5.3 起）；
它让三件事变得确定：PID 数值没被复用、发信号的对象不会错位、进程退出成为可 `poll` 的事件。
但它**只指一个 task**（`PIDFD_THREAD` 之后才可以指单个线程，Linux 6.9）。
一棵子树里有多少后代、各自属于哪个 attempt、域是否已空，pidfd 一个都答不了。

反过来，`pidfd` 在“收尸”这件事上有一个 cgroup 给不了的能力：
它把**僵尸态**与**被收尸**分成两个可观察事件——
man 页写明“任务终止成为僵尸时 fd 变为可读（EPOLLIN），被回收时产生挂断（EPOLLHUP）”。
这恰好补上 §1.2(a) 里 cgroup 的短板，但代价是**每个进程一个 fd**。

---

## §2 五个候选组合：各自能覆盖什么、缺什么

组合编号 R1C-A…R1C-E，仅作讨论标签，不代表优先级。

### R1C-A：cgroup v2 + pidfd

- 归属：靠 cgroup 成员身份（进程被放进哪个 subtree，就属于哪个域），逃逸需要写
  `cgroup.procs` 把进程迁出，普通进程无权限，也不需要知道路径。
- 存活：`cgroup.events` 的 `populated`（文档声明 `poll` 与 `[id]notify` 可触发）。
- 终止：`cgroup.kill`（写 `1`，内核对该 cgroup 及其后代统一 `SIGKILL`，文档明确
  “deal with concurrent forks appropriately and is protected against migrations”）。
  这一条同时解决了“发信号与 fork 竞争”的经典窗口：不用自己扫进程表。
- 收尸：cgroup 不给，靠 pidfd 的 `EPOLLIN/EPOLLHUP` 双事件 + `waitid(P_PIDFD)`。
- 缺口：① 每个被管理进程要占一个 pidfd，域内进程数上限受 `RLIMIT_NOFILE` 约束；
  ② pidfd 只能对**已知**进程开，中途发现的后代（由 `cgroup.procs` 枚举出来的）需要逐个开，
  存在“枚举到开 fd 之间该进程已退出并被别人收走”的窗口；
  ③ 僵尸仍在 `cgroup.procs` 里吗——这点必须实测确认，本文不预设结论（列为待测项 T-1）。

### R1C-B：cgroup v2 + subreaper

- 归属：同 R1C-A 的 cgroup 部分。
- 收尸：靠“孤儿被重定向到我”这一机制（`PR_SET_CHILD_SUBREAPER`，Linux 3.4：
  孤儿被 reparent 到**最近的仍活着的**祖先 subreaper，subreaper 收到 `SIGCHLD` 并可 `wait`）。
  好处是不用为每个进程准备 fd，代价是**只能拿到变成孤儿的那些**：
  如果某后代的父进程仍在域外活着，它不会变成孤儿，也就不会被我接管。
- 存活：`populated` 给“还有没有活人”，`SIGCHLD` 给“有哪些尸体到了我手里”，两者互补。
- 缺口：① subreaper 属性**不被 fork 继承**（man 页明确），意味着每一个中间层都不自动获得该能力；
  ② 收尸能力依赖“我确实是最近 subreaper”，多实例或嵌套管理器会互相抢；
  ③ 需要在 `SIGCHLD` 里做非阻塞 `waitpid(-1, WNOHANG)` 循环，与 R1-B 已有形态一致，
  但此时收到的尸体**可能不属于任何已登记 attempt**（正好对应 RT-06 的三分）。

### R1C-C：cgroup v2 + pidfd + subreaper

三者能力上并不重叠，拼起来恰好覆盖“归属 / 存活 / 终止 / 收尸”四件事，
也是 systemd 一类管理器实际使用的形状（本文只借用其**资源域 + 收尸**分工，
不引入 systemd 的沙箱族特性，见 §6 边界声明）。
代价：三个机制的**版本门槛**叠加（`cgroup.kill` 需 5.14 量级、pidfd 5.3 起、
subreaper 3.4 起），并且要同时处理“枚举 → 开 fd → 收尸”三段之间的空窗。

### R1C-D：subreaper + PGID（无 cgroup 环境的降级）

- 归属：**只能靠“我自己 fork 出来”这一事实**，没有域概念；后代主动 `setsid()`/`setpgid()`
  迁出后，归属就只有“血缘”这一条软证据（而且血缘会被 `CLONE_PARENT`、被他人收养打断）。
- 存活：`kill(-pgid, 0)` 只说明“该 pgid 现在还有成员”，组首死亡不使组消失（R1-A 冻结口径），
  且组消失后数值可复用 → 仍是我们已经写过的 TOCTOU 问题。
- 终止：`kill(-pgid, SIGTERM/SIGKILL)`，覆盖“仍在组内”的成员；逃出组的成员漏掉。
- 收尸：subreaper 能收到孤儿尸体，但**不能**收到仍在别人名下的后代的尸体。
- 定位：这是 cgroup 不可用时的**最低可信降级**，必须明确写成“保证强度下降”，
  不能包装成“等价于资源域管理”。

### R1C-E：仅直接子进程管理（最低能力，等价于当前 R1-B）

- 归属：只有“我 fork 的直接子进程”。
- 存活：`waitpid` 结果 + 已登记 PID 子集。
- 终止：直接对子 PID 发信号。
- 收尸：直接子进程。
- 覆盖：R1-B 已实测的形态（创建 / exec 成败 / TERM / KILL / 重复收尸分类）。
- 明确缺口：对孙代、daemon 化后代、逃逸组**没有任何证据**，也不能宣称“服务已停干净”。

---

## §3 六个必答问题，逐条对照

每问先写“问题本身的准确表述”，再写各组合能给到的证据强度，最后写**当前 keel-init 缺口**。

### §3.1 问题一：资源归属——怎样证明一个进程属于哪个 attempt？`setsid()` 逃逸怎么办？

准确表述：需要一条**不依赖血缘**的证据链，把“进程 P 现在活着”映射到“attempt N 的资源域”。
血缘（`getppid`）不可靠：父进程可死、可被 `CLONE_PARENT` 改写、可被他人收养。

- R1C-A/B/C：cgroup 成员身份是内核维护的、非血缘的归属证据，且**迁出需要写权限**，
  于是“P 属于域 X”在无权限方看来是单调的；`setsid()` 只改 session/pgid，**不改 cgroup 成员身份**，
  因此 cgroup 方案对 `setsid()` 逃逸是**免疫**的（这是它相对 PGID 的核心优势）。
  但“域 X 属于 attempt N”这一层仍是用户态约定，需要我们自己把“attempt → cgroup 路径”的
  映射写进账本，并在 attempt 结束时**销毁该 cgroup**（删除后同名新建不会误认旧成员，
  因为旧 cgroup 里不可能再有进程，见 §3.2）。
- R1C-D：只有血缘 + pgid，`setsid()`/`setpgid()` 是**直接逃逸手段**，归属证据链断。
- R1C-E：同上，且断得更彻底。
- 当前缺口：账本里没有“域标识”这一概念，`attempt_gen` 只绑决算、不绑资源域；
  若将来引入 cgroup，**必须**同时引入“域存在性”与“名/代绑定”的规则，否则会出现
  “旧 cgroup 未删、新 attempt 复用同名路径”的错认。

### §3.2 问题二：存活检测——怎样证明整个资源域已经没有存活进程？

准确表述：“没有存活进程”是可观察的；“所有尸体都已回收”是另一件可观察的事，必须分开取证。

- cgroup：`populated == 0` ⇒ 域内（含后代）无活进程（文档口径）。这是**唯一**能覆盖
  任意深度后代的存活判据。要判断“没有活人也再不会有新人进来”，还需配合
  “域内不存在可写 `cgroup.procs` 的进程”或“域已被删除”这两个更强的状态。
- pidfd：每个进程一个退出事件，覆盖**已知**进程，不覆盖未发现的进程。
- subreaper：只在尸体落到我手里之后给信号，**滞后**于真实退出，且不覆盖未被接管的进程。
- PGID：`kill(-pgid,0)` 的三种返回只解释为存在性（R1-A 冻结口径），不构成域判据。
- 当前缺口：R1-A 的 `group_empty` 语义已收窄为“存在性检测为空”，本阶段不改；
  若接 cgroup，需新增“域空”事实口径，且明确它与 `is_settled()` 的关系
  ——**本阶段不做这个决定**，只登记为待裁定项（见 §5）。

**待测项 T-1**：僵尸是否仍计入 `cgroup.procs` / 是否影响 `populated`。必须实测，不采信推理。

### §3.3 问题三：终止能力——怎样保证 TERM、KILL 覆盖目标资源域？

准确表述：终止要覆盖“此刻域内的全部进程”，并且不被并发 `fork` 拉开窗口。

- cgroup：`SIGTERM` 仍需自己枚举并逐个发（内核只提供 `cgroup.kill` 的 `SIGKILL`）；
  `cgroup.kill` 写 `1` 是原子式整域 `SIGKILL`，文档写明“deals with concurrent forks appropriately
  and is protected against migrations”，这一点是扫表方案给不了的。
  代价：`cgroup.kill` 是**一次性的**，`SIGTERM → 宽限 → SIGKILL` 的优雅路径仍需枚举；
  且 threaded cgroup 下写该文件会 `EOPNOTSUPP`。
- pidfd：`pidfd_send_signal` 消除“PID 复用导致打错人”，但仍是逐进程、仍要枚举。
- subreaper：不提供终止能力。
- PGID：`kill(-pgid)` 一次覆盖组内成员，成员可逃；组消失后数值复用会造成误伤（R1-A 已记）。
- 当前缺口：R1-B 只对直接子进程 `kill(pid)`；没有任何“整域”终止路径，也没有
  “发信号 → 等宽限 → 整域 KILL”的编排。

### §3.4 问题四：收尸责任——谁 `waitpid`？未登记 / 已被收 / 等待收 怎么区分？

准确表述：收尸责任要有唯一归属，且“能收”不等于“该收”（R1-B 已用真子进程把这条测出来）。

- 谁收：只有“最近的权利人”能收——直接父进程、最近活着的 subreaper、或 PID 命名空间的
  init。容器里 keel-init 是 PID 1，于是命名空间 init 天然接管孤儿
  （pid_namespaces(7)：孤儿被 reparent 到该命名空间的 init，除非更近的祖先设了 subreaper）。
  这条**不依赖**我们主动调 `PR_SET_CHILD_SUBREAPER`，但它只在“我们确实是命名空间 init”时成立。
- 三态区分：R1-B 的 `classify_echild` 已经给出三分（自己收过 / 被他人收 / 未登记）。
  引入 pidfd 后可以更早拿到“僵尸已到 / 已被收”的二分事件（EPOLLIN / EPOLLHUP），
  减少对 `ECHILD` 的事后推断；但**不能**用 pidfd 的可读性替代“我是否登记过它”的判断。
- 当前缺口：`reaped_by_us`、`registered` 只在测试替身里存在，`keel_unit` 里没有对应字段；
  真实实现要不要这些字段，属 R1-D 之后的裁定，本文不决定。

### §3.5 问题五：旧 attempt 隔离——旧资源没清完，如何禁止新 attempt 启动？迟到事件怎么办？

准确表述：需要一条“旧账未平则新账不得开”的**结构性**约束，而不是靠时序运气。

- R1-A 已冻结 S1–S4：旧资源归旧 attempt、未清完不许同单元启动、新 attempt 不认领旧资源、
  旧清理只推进旧账目。这四条是**与机制无关**的规则，cgroup/pidfd/subreaper 都只是取证手段。
- 若引入 cgroup，“旧未清完”可以获得一个更强的形式：**旧 cgroup 仍存在且 `populated != 0`**。
  反过来说，“旧 cgroup 已删除”是比“账本里写着已清”更强的证据——但删除本身要求
  `populated == 0`，且不能与“尸体已收”混同（§1.2(a)）。
- 迟到事件：`SIGCHLD` 迟于账本更新、`populated` 由 1→0 的通知迟于实际退出，
  都可能让“旧账看起来平了”。规则只能定成：**事件必须带代际**（现有 `attempt_gen` 已在做），
  且“域空”必须由**当轮**观测得到，不能复用上一轮观测。
- 当前缺口：没有域标识，`attempt_gen` 与资源域之间没有绑定关系，所以“旧域是否还在”
  目前无法回答。

### §3.6 问题六：环境降级——内核不支持 / 权限不足 / cgroup 不可写，分别还能保证什么？

三档降级要写清“保证到什么程度”，且每一档都不得与被降级的能力混称。

- **内核不支持**（如 `cgroup.kill`、`pidfd_open` 缺失）：退回 R1C-D（subreaper + PGID）
  或 R1C-E（仅直接子进程）。此时“域空”不可观察，只能给“直接子进程已退出 + 组检测为空”，
  且必须显式标注为“存在性证据，不是所有权证据”。
- **权限不足**（普通用户、容器内只读 `/sys/fs/cgroup`）：cgroup 方案整体不可用，
  降级同上。注意这不是“部分可用”：只读挂载下连 `cgroup.kill` 都写不了，
  不要设计“能读 `populated` 但写不了 kill”的混合态，那会让保证强度失真。
- **cgroup 可读可写但委派受限**（能建自己的子树、不能碰别处）：这是最理想的可降级形态，
  但必须确认“子进程不能把自己的进程迁到我们的子树之外”，否则归属证据不再是单向的。
  这一条需要按具体部署核验（Docker 默认、rootless podman、Kubernetes 各自的 cgroup 视图不同），
  本文不预设结论，列为**待测项 T-2**。

---

## §4 逃逸向量的完整清单（判断“归属”时不能漏）

1. `setsid()`：新 session、新 pgid，脱出原进程组；**不影响 cgroup 成员身份**。
2. `setpgid()`：把自己挪到别的组（受权限与会话约束），脱出 `kill(-pgid)` 的覆盖。
3. 双 fork / daemon 化：中间父退出，孙代变孤儿 → 被 subreaper 或命名空间 init 接管；
   cgroup 方案下它仍在原域内。
4. `CLONE_PARENT`：新进程的父不是调用者而是调用者的父，血缘证据直接失效。
5. 被域外进程收养：需要域外有 subreaper 或它是命名空间 init；此时尸体不再到我手里。
6. 主动迁出 cgroup：需要写 `cgroup.procs` 的权限；委派场景下必须核验（T-2）。
7. 跨越 PID 命名空间边界：域内进程若在子命名空间，其“init”会接管本命名空间孤儿，
   我们只能看到它在自己命名空间里的 PID。

对这七条，“能证明归属”的下界是 **cgroup 成员身份 + 不可迁出**；低于此的只能叫“尽力而为”。

---

## §5 本文不定、留给评审裁定的问题

以下都是为了不越过 §0 的限制而刻意保留的空白，请评审逐条给口径：

- Q1：`cgroup.events` 的 `poll` 在本项目目标内核上是否可用、是否需要在 `populated` 之外
  另做“域已删除”的判据。
- Q2：僵尸与 `cgroup.procs` / `populated` 的关系（T-1 实测结论落地后才有定论）。
- Q3：pidfd 与 `RLIMIT_NOFILE` 的冲突如何处理（每进程一 fd 的代价是否可接受）。
- Q4：“域空”要不要成为 `is_settled()` 的新事实？——本轮明确不动 `is_settled()`，
  此问仅登记，不得据此改代码。
- Q5：R19b 的字段缺口（已无可执行动作但 fd 仍开）在三套机制下分别表现成什么形态。
- Q6：`cgroup.kill` 一次性 `SIGKILL` 与“TERM→宽限→KILL”的编排如何共存。
- Q7：降级档位要不要作为**运行时探测结果**写进单元状态，还是只在启动时一次性决定。
- Q8：dinit 只有“可选 `run_in_cgroup`（`proc-service.cc:1015`）”而不做域空核验；
  我们若接 cgroup，是补在 dinit 骨架之上还是替换其停止判据——这是骨架级问题，需单独立项。

---

## §6 边界声明（防止被读成“要抄 systemd”）

- 本文比较的是**资源域与收尸机制**，不涉及 systemd 的任何沙箱族特性
  （`NoNewPrivileges`、`ProtectSystem`、`PrivateTmp`、seccomp、能力剥夺等），
  这些已由用户明确拒绝，不在本项目范围。
- 也不引入 systemd 的单元模型、依赖图、`KillMode` 语义、日志系统。
- 引用 systemd 只为说明“这套分工在真实管理器里成立过”，不构成设计依据。

---

## §7 附则：静态分析屏蔽的复审规则（独立规则，本轮不改代码）

R1-B 在 `child_run()` 的 `dup2` 循环里对 `-Wanalyzer-fd-leak` 做了**局部、有条件**的屏蔽，
评审当时给出“有条件接受”，条件之一是“移交逻辑一改必须复审”。这条现在写成本文档的独立规则：

- 规则 S-1：任何 `#pragma GCC diagnostic ignored` 必须写在**最小作用域**内
  （不放在文件头、不放在函数外），且只允许命中单一告警类别。
- 规则 S-2：每条屏蔽旁边必须有注释写明：命中的是哪一类告警、为什么该路径是**假阳性**、
  以及“什么条件下重新评估”。没有这三项，不许合入。
- 规则 S-3：屏蔽只在**特定编译器版本**生效（当前写法是 `#if __GNUC__ >= 12 && !clang`），
  不允许无条件生效；Clang 侧的分析必须照跑。
- 规则 S-4：**凡改动 `child_run()` / `spawn()` / `close_proc()` / `reap()` 中任一处的
  fd 移交或所有权逻辑，必须重新复核该屏蔽是否仍然成立，并在提交说明里写明复核结论。**
- 规则 S-5：屏蔽不得成为“遇到 fd 告警就加一条”的通用手段；若第二次出现同类需求，
  必须先证明是分析器的结构性局限，而不是继续叠加屏蔽。

本附则只登记规则，**不修改 `tests/real/real_test.c` 中的任何代码**。

---

## §8 引用与出处

- cgroup v2 语义（`populated`、`cgroup.kill`、`cgroup.events`）：
  `Documentation/admin-guide/cgroup-v2.rst`，对应 https://docs.kernel.org/admin-guide/cgroup-v2.html
  的 "cgroup.events" / "cgroup.kill" / "[Un]populated Notification" 三节。
- pidfd：`pidfd_open(2)`（Linux 5.3；`PIDFD_NONBLOCK` 5.10；`PIDFD_THREAD` 6.9；
  僵尸时 `EPOLLIN`、被回收时 `EPOLLHUP`；可被 `waitid(P_PIDFD)` 等待）。
- subreaper：`PR_SET_CHILD_SUBREAPER(2const)`（Linux 3.4；最近活着的祖先 subreaper 接管孤儿；
  该属性不被 fork 继承、跨 execve 保留）。
- PID 命名空间：`pid_namespaces(7)`（命名空间 init 接管孤儿；init 终止则命名空间内全部进程被 `SIGKILL`）。
- dinit 对照：`proc-service.cc:1015`（可选 `run_in_cgroup`）、`proc-service.cc:923`（`kill(-pgid, SIGKILL)`）、
  `baseproc-service.cc:402-409`（`getpgid` 后 `kill(-pgid, signo)`）、`run-child-proc.cc:281`（`setsid`）、
  `run-child-proc.cc:297`（`setpgid(0,0)`）；dinit **不判组空**，停止以直接子进程退出为准。
- R1-A 已冻结口径：`docs/RESOURCE-MODEL.md` §3（R9a/b/c、组首死亡 ≠ 组消失）、
  §5.4（`is_settled()` 与 R19b 例外）、§6 注意二（`is_settled()` 不是“进程树已清空”的充分证明）。
