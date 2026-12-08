# 测试拆分与矩阵扩充方案

状态：**S1 / S2 / S3 / S4 已执行**（逐阶段等批准）。执行记录在 §11（S2）、§12（S3）、§13（S4）。

S1 执行结果与方案的两处偏差，已按实际情况落定：

1. 场景函数不再是 `static`，改为外部链接并在 `tests/lifecycle/scenarios.h` 里统一声明——`-Wmissing-prototypes` 要求原型，`static` 又会触发 `-Wunused-function`，两者只能选"非 static + 有原型"。
2. 没有采用"每组一个 `keel_run_<group>()`"，改为 `test_main.c` 里一张按原执行顺序排列的扁平表。原因是分组会把执行顺序打乱（原顺序是 start/stop/failure 交错的），而"不改执行顺序"是硬约束。

目标是先把测试结构做对，让以后每加一个状态边界都有清晰、独立、可重复的落点。这一版不含任何状态机语义改动。

## 1. 目录与文件职责

```
tests/lifecycle/
  harness.h       断言接口、事件构造、step()、场景注册宏
  harness.c        单元初始化、trace 输出、公共清理
  test_main.c      汇总九个场景集合，统一执行与退出码
  test_start.c     STOPPED / STARTING 的启动侧
  test_stop.c      STOPPING、停止、清理、退出证据
  test_failure.c   FAILED 进入/收尾/决算，启动类失败
  test_restart.c   WAIT_RESTART 与开门门槛（含启动失败禁重启的裁定）
  test_events.c    迟到/重复/乱序/无效事件，pending_start 门槛
  test_takeover.c  已裁定的人工接管约束（reset 只清账等）
  test_invariants.c 不含场景，只做不变量自身的正例/负例
```

一个场景文件控制在 200–300 行；harness 控制在 200 行以内，不发展成框架。

`tests/lifecycle_test.c` 原地删除（内容全部迁走），不保留"兼容层"。

## 2. 现有 19 个场景的迁移去向

全部原样迁，不改断言、不改顺序。

- `test_start.c`：t_starting_stop_declined_then_exec_fail、t_starting_stop_accepted_with_proc、t_starting_stop_accepted_no_proc、t_start_timeout_both（4 个）
- `test_stop.c`：t_normal_stop、t_stopping_exception_keeps_cause、t_stop_failed、t_stopping_timeout_scan、t_stopping_exit_evidence（5 个）
- `test_failure.c`：t_self_failure、t_dependency_lost_timeout、t_settle_twice、t_settled_predicate、t_decide_binds_generation（5 个）
- `test_restart.c`：t_no_auto_restart_after_start_failure、t_failed_settled_start（2 个）
- `test_events.c`：t_stale_generation、t_pending_start_gate（2 个）
- `test_takeover.c`：t_reset_gate（1 个）

合计 4+5+5+2+2+1 = 19，与现在一致。`t_failed_settled_start` 放在 restart 而不是 failure，理由是它验的是"再起一轮的门槛"，不是失败定案。

## 3. harness 的公共接口

只提供六类东西，不做断言库：

1. 事件构造：`ev(e)`、`evp(e, payload)`、`evg(e, gen)`，与现在同名同签名，迁移零成本。
2. 单元准备：`keel_unit fresh(void)`，等价于 `keel_unit_init`，但返回值语义，避免每个场景两行样板。
3. 唯一推进入口：`keel_outcome step(keel_unit *u, keel_input in)`。内部做三件事——记录 step 序号、调 `keel_dispatch`、**自动调 `keel_check_invariants(u)`** 并在返回值非 0 时输出"第几条 + 名称 + 场景名 + 步号 + 当时的完整字段"。所有场景一律走 `step()`，不走裸 `keel_dispatch`。这条保证不变量不是"某个测试记得查"，而是每次事件后都查。
4. 断言：`CHECK(cond)` 保留现在的 `file:line + 表达式` 输出形态，实现换成 `harness.c` 里的 `keel_fail(file, line, expr)`，计数共享。
5. 语义断言（少量、贴着字段）：`expect_state(u, st, sub)`、`expect_cause(u, cause)`、`expect_clear(u, clear)`、`expect_code(u, code)`。存在只为避免同一组字段在十几个场景里手抄出笔误。
6. 场景登记：`RUN(name, fn)` 宏 + 每个文件导出一个 `void keel_run_<group>(void)`，内部遍历自己的静态数组。`test_main.c` 依次调九个，失败数汇总后决定退出码。

不做：不做 fixture 链、不做 mock 调度器、不做参数化矩阵生成器。

## 4. `keel_check_invariants()` 的设计

满足四条：

1. **纯检查**：签名 `int keel_check_invariants(const keel_unit *u)`，只读，不写任何字段，不改状态，不触发转换。
2. **完整**：覆盖状态 / 进程存在性 / 所有权（`refs`、`pending_start`、`stop_override`）/ 在途动作与延迟动作 / `attempt_gen` 代际之间的约束。
3. **可诊断**：返回码 + `const char *keel_inv_str(int code)`；harness 打印"编号 + 一句话 + 违反时的字段快照"，不是一个模糊 false。
4. **不干预**：检测到非法状态只报告，不自动修复、不转状态、不报错退出。

**与 `is_settled()` 的区别写死在函数注释里**：`is_settled()` 回答"资源清完了没有"，是状态机的输入；`keel_check_invariants()` 回答"当前这组字段符不符合设计约束"，是外部观察者的判据。二者不互相替代，也不互相调用。

放哪：`src/keel_invariants.c` + `src/keel_invariants.h`，编进 `core` 静态库，但**`keel_dispatch()` 一次都不许调它**——M1 阶段不进生产运行时行为；只有测试和将来的 `--check` 用它。

初版不变量清单（编号固定，后续只增不改号）：

- I1 状态值必须是五态之一。
- I2 `FAILED` 的子阶段只能是 `TERMINATING` / `SETTLED`；其它状态不参与判定。
- I3 `is_settled()` 为真 ⇒ 状态只能是 `FAILED` 或 `STOPPED`。
- I4 `is_settled()` 为真且状态是 `FAILED` ⇒ 子阶段必须是 `SETTLED`（收敛与决算同一提交，不许"干净了还挂着 TERMINATING"）。
- I5 `STOPPED` ⇒ 全干净：`!proc_exists ∧ group_empty ∧ !action_inflight ∧ !delayed ∧ !pending_start ∧ !stop_override ∧ refs == 0`。
- I6 `action_inflight` ⇒ 状态只能是 `STOPPING` 或 `FAILED(TERMINATING)`。
- I7 `decided_at_gen == 0 ∨ decided_at_gen <= attempt_gen`；且子阶段 `SETTLED` ⇒ `decided_at_gen == attempt_gen`。
- I8 `notified_gen <= attempt_gen`；`notified_gen != 0` ⇒ `satisfied == false`。
- I9 `satisfied` 为真 ⇒ 状态必须是 `RUNNING`（设备单元与 `oneshot` 的例外单列一条 I10，不混进来）。
- I10 设备单元允许"无进程 `RUNNING`"，此时 `proc_exists == false` 且 `group_empty == true`；非设备单元不适用。
- I11 `pending_start` ⇒ 状态只能是 `STOPPING` 或 `FAILED`。
- I12 `stop_override` ⇒ 状态只能是 `STOPPING` 或 `FAILED`。
- I13 `has_exit_status == false` ⇒ `exit_status == 0`。
- I14 `attempt_gen == 0` ⇒ 从未进过 `STARTING`（`phase == NONE` 且 `cause == NONE`）。

`attempt_gen` 的单调性无法从单帧判断，交给属性测试记历史。

## 5. `meson.build` 的组织方式

- 保持**一个可执行** `lifecycle_test`，源文件列九个 `.c` 加 `harness.c`，`link_with: core`。拆分是为可读性，不是为拆成十个二进制；`meson test` 仍是一条用例，CI 输出形态不变。
- `core` 增加 `src/keel_invariants.c`。
- 新增独立可执行 `prop_test`（属性测试），`test('property', prop_test, timeout: 60)`。
- 覆盖率用**独立构建目录**，不污染日常构建：`meson setup build-cov -Dc_std=... -Db_coverage=true`，脚本 `scripts/coverage.sh` 负责建、跑、导。

## 6. 拆分前后怎么证明行为完全一致

不靠"我看了一遍"，靠两条机械证据。

1. **trace 快照对比（决定性）**：先在**未拆分的旧文件**上加一个输出钩子（这一步单独一个提交，断言一行不改），`step()` 每步打印一行制表符分隔的稳定文本：场景名、步号、`st`、`sub`、`phase`、`cause`、`clear`、`notify`、`refs`、`pending_start`、`stop_override`、`attempt_gen`、`decided_at_gen`、`notified_gen`、`has_exit_status`、`exit_status`、`keel_check_code`、`out` 六个标志。跑一遍存成 `tests/golden/lifecycle-19.trace` 入库。
2. **拆分后重跑，与 golden 逐字节 `diff`**，要求为空；同时比对场景清单（名字与顺序）和每个场景的断言执行条数（`CHECK` 宏在 trace 里计数），不一致即失败。

CI 增加一步：测试进程设 `KEEL_TRACE=<tmp>` 时导出 trace 并与 golden diff。规则写进 `docs/FREEZE.md`：**任何有意的语义变更，必须在同一个提交里更新 golden 并在提交说明里写明为什么变**——不允许为了"让 diff 变空"去改 trace 字段。

## 7. 矩阵扩充：四层覆盖，不做笛卡尔积

- 第一层（状态转换）：五态合法转换、拒绝转换、终态约束。
- 第二层（事件）：正常、重复、迟到、乱序、无效。
- 第三层（资源边界）：有/无进程、组空/非空、在途/无在途、延迟/无延迟。
- 第四层（故障组合）：启动失败、停止期异常、超时、预算耗尽、旧 `attempt` 污染。

新增场景（对应矩阵的空格，逐条落地）：

- `STOPPED` 列：`STOP_REQ`（引用照减 + 置 `stop_override`，无状态变化）、`RESET`（R，幂等）、`PROCS_GONE`（R，幂等）、`CLEANUP_TIMEOUT`（R，只记事实）。
- `STARTING` 列：重复 `START_REQ`（幂等、`refs++`）、重复 `READY`（幂等，`milestone` 只置一次）、`PROC_EXIT_FAIL` / `PROC_EXIT_SIG`（注 A：进 `F(term)`，收干净后落 `FAILED(EXIT_FAILURE/SIGNAL, SETTLED)`，**不进 `WAIT_RESTART`** 即便预算充足）、`START_TIMEOUT` 有进程与无进程两种（已有，扩一条"有进程但已经退出"）、`SHUTDOWN` 有进程与无进程两种。
- `RUNNING` 列：重复 `READY`（R，幂等）、`EXEC_FAILED`（R，非法时机不得改写）、`SCAN`（无副作用）、`CLEANUP_FAILED`（R）。
- `STOPPING` 列：`SHUTDOWN`（无转换）、`PROC_EXIT_OK`（注 C：只是中间事实，不落点）、`CLEANUP_FAILED → F(term)` 之后再 `PROCS_GONE → SETTLED`、`START_REQ` 连发两次的引用计数。
- `FAILED` 列：`F(term)` 连发两个不同来源 `START_REQ`（第一条兑现、其余只加引用）、`F(term)×RESET`（拒绝）、`F(term)×PROCS_GONE` 兑现 `pending_start`、`F(settled)×RESET`（`STOPPED(CLEARED)`、`attempt_gen` 不增）、`F(settled)×SCAN`（幂等）。
- 故障组合层：`CLEANUP_TIMEOUT` 与 `PROCS_GONE` 的两种到达顺序（结果必须相同）、旧 `attempt_gen` 事件在 `WAIT_RESTART` 期注入（若该格仍属未实现事件，见下）、`RUNNING` 期非零退出且预算为 0（`RESTART_EXHAUSTED`）、`reset` 与 `pending_start` 交替。

**矩阵里 M1 尚未实现的事件，一律标"尚未覆盖"，不标"不适用"**：`PART_OF_STOP`、`INTERNAL_RELEASE`、`UNPIN`、`DEPS_READY`、`EXEC_STARTED`（与 `PROC_CREATED` 尚未合并口径）、`RESTART_DELAY_ELAPSED`、`CONFIG_RELOAD`、`CLOSING`、`DEVICE_UP`、`DEVICE_DOWN`、`START_REQ(timer)`。这些格子的状态记在台账里，等 M2–M4 实现事件时转成"已覆盖"。

台账：新增 `docs/TEST-MATRIX.md`，一行一格，三种状态之一，加说明。由 `scripts/matrix_ledger.py` 读 `STATE-MATRIX.md` 的表头与行名 + 各场景文件里的 `/* covers: ... */` 注释，输出"已覆盖 / 未覆盖 / 无标注"三类清单；CI 只要求**没有无标注的格子**，不强制全覆盖。

## 8. 覆盖率与属性测试

覆盖率（不为数字而测）：

- 独立 `build-cov`，`-Db_coverage=true`，统计行与分支两项。
- 报告落到 `coverage/`，CI 作为 artifact 上传，与 commit / run id 绑定；本地用同一个 `scripts/coverage.sh`。
- 门槛先设一个**观察值**而不是强制百分比（先看真实数字再定），避免为了 95% 写空心测试。

属性测试（`prop_test`，独立可执行）：

- 固定种子表（`0x5EED`, `0xC0FFEE`, `0xDEADBEEF` 起步，CI 各跑 200 步 × 若干轮），失败时把完整事件序列打成可直接粘贴的 C 初始化数组。
- 每步之后：`keel_check_invariants` + 自己记的谱系约束（`attempt_gen` 单调不减；`cause` 一旦非 `NONE` 在同一轮内不变；`notified_gen` 不回退）。
- 生成器偏置：40% 常规事件（`START_REQ`/`PROC_CREATED`/`READY`/`STOP_REQ`/`PROCS_GONE`），60% 边界与异常事件（超时、清理失败、信号退出、旧代际、重复投递、非法时机事件）。真正有价值的是在**边界状态**（`F(term)`、`STOPPING` 带超时）持续注入异常，而不是随机走正常路径。
- 三条硬性质：重复投递同一事件 ≤ 一次有效（幂等）；旧 `attempt_gen` 事件不改变任何字段（除审计）；`is_settled()` 为假时 `FAILED` 绝不允许出现 `STOPPED`。

## 9. 四个阶段（S1 必须先单独完成）

- **S1 拆分**：加 trace（单独提交）→ 拆文件 → golden diff 为空 → 19 场景结果与断言条数一致。不碰状态机。
- **S2 `keel_check_invariants()`**：实现 I1–I14 + `test_invariants.c` 的正例/负例（每条不变量至少一个手工构造的违反态，验证能指出正确编号）。`keel_dispatch` 不调用它。
- **S3 扩矩阵**：按第 7 节逐条加场景，同步写 `docs/TEST-MATRIX.md` 台账与 `matrix_ledger.py`。
- **S4 覆盖率与属性测试**：`scripts/coverage.sh`、`prop_test`、CI 挂接。

每阶段只允许修"新测试暴露出来的真实缺陷"，不允许顺手重构状态机、不允许扩新功能。每阶段结束我给的只是"执行了什么、原始输出、未覆盖清单"，不下"通过 / 已验证"的结论。

## 10. 行数与风险

- `tests/lifecycle/*.c` 每个 200–300 行，harness ≤200 行；总量会比现在 500 行多，但单文件都在门槛内。
- `scripts/check_lines.sh` 的 700 行上限要覆盖 `tests/lifecycle/` 子目录（现在是 Glob 全扫，确认一下再改）。
- 风险一：golden trace 让"任何语义变更都要连带改 golden"，好处是变更可见，代价是提交会多一点；这条按第 6 节规则办。
- 风险二：属性测试容易写成"随机走一遍、什么都没断言"。对策是第 8 节的生成器偏置与三条硬性质，先小规模验证生成器能造出 `F(term)` 与"超时后干净"两种边界态，再加轮数。

## 11. S2 执行记录（不变量检查器）

范围按批准的口径：只做检查器本体、harness 接线、检查器自测，以及"新测试直接暴露的真实缺陷"。没有重构状态机、没有改事件语义、没有动 S3/S4。

### 11.1 I1–I14 的精确条件与设计依据

- **I1** 状态值必须是五态之一。依据 `STATE.md §2`（没有第六个存储态）。
- **I2** 子阶段只能是 `TERMINATING` / `SETTLED`。依据 `FAILED.md 2.2`。
- **I3** 只在 `FAILED` 里做双向等价：`sub == SETTLED` ⇔ `is_settled()`。依据 `FAILED.md 2.2`（子阶段只由 `is_settled()` 判）。**收窄理由**：`STARTING` 时资源通常也是干净的（exec 还没创建进程），"干净"本身不代表终态，所以不能把等价关系扩展到全部状态；`STOPPED` 的干净另由 I4 负责。
- **I4** `STOPPED` ⇒ 无进程 ∧ 组空 ∧ 无在途 ∧ 无延迟 ∧ 无 `pending_start` ∧ `refs == 0`。依据 `STATE.md §2`（STOPPED 是唯一可以放心重开的态）与注 L。
- **I5** `action_inflight` ⇒ 状态 ∈ {`STARTING`, `STOPPING`, `FAILED`}。依据 `is_settled()` 的定义域：等就绪、等收尸、等排空都算在途。**允许 `STARTING`**：`PROC_CREATED` 之后到 `READY` 之前确实有动作在途。
- **I6** `delayed` ⇒ 状态 ∈ {`STARTING`, `FAILED`}。依据：延迟任务只来自重启退避与 socket 激活。**当前 `delayed` 在 `src/` 里没有任何置真点**，这条在 M1 上是空真，登记在未覆盖清单。
- **I7** `decided_at_gen <= attempt_gen`，且 `sub == SETTLED` ⇒ `decided_at_gen == attempt_gen`。依据 `FAILED.md 4.6`。
- **I8** `notified_gen <= attempt_gen`，且 `notified_gen != 0` ⇒ `satisfied == false`。依据 `FAILED.md 4.5`。
- **I9** `satisfied` ⇒ 状态必须是 `RUNNING`。依据 `STATE.md`：`satisfied` 只在 `RUNNING` 为真；离开可用态那一刻就翻 `false`。oneshot 成功退出落 `STOPPED` 时 `satisfied` 也是 `false`，所以不加 oneshot 例外。
- **I10** 退出证据编码合法。三个细节写清：①信号证据与退出码证据不允许被混合解释（低 7 位与 8..15 位不许同时有值）；②信号号必须落在有效范围 `1..64`（Linux `SIGRTMAX`）；③8..15 位的退出码必须符合三条实际写入路径的约定，即 `(payload & 0xff) << 8`，不引入其它位。**第 7 位（`0x80`）的裁定**：`keel_input.payload` **不是**完整 wait status，代码三处写入都写 `payload & 0x7f`（信号）或 `(payload & 0xff) << 8`（退出码），bit7 一律被丢弃，因此它不承载 core dump 语义，**自定义编码里恒为 0**；检查器据此把 bit7 置位判为非法，不机械套用传统 wait status 规则，也不留下未定义位。依据 `FAILED.md 2.3` 与 `keel_lifecycle.c` 三处写入点（`:342`、`:392`、`:444`）。
- **I11** `pending_start` ⇒ 状态 ∈ {`STOPPING`, `FAILED`}。依据注 L。
- **I12** `stop_override` ⇒ 状态 ∈ {`STOPPED`, `STOPPING`, `FAILED`}。依据 `STATE-MATRIX.md` 的 `STOPPED + STOP_REQ` 一格：停着的单元也会记下"已受理的停止请求"这一事实，所以 `STOPPED` 是合法取值。
- **I13** `attempt_gen == 0` ⇒ `cause == NONE` ∧ `phase == NONE` ∧ `decided_at_gen == 0` ∧ `notified_gen == 0` ∧ `!ever_satisfied`。依据注 M。
- **I14** 状态为 `STARTING` / `RUNNING` ⇒ `cause == NONE`。依据 `STATE.md 4.5`：`cause` 是"离开可用态"的原因，开轮时清空。

### 11.2 接口

- `unsigned keel_check_invariants(const keel_unit *)` 返回违反项位掩码（`KEEL_INV_*`，一位一条），0 表示全部符合。用掩码而不是"第一个错误返回"，是为了满足"能报告多个问题"。
- `const char *keel_inv_str(unsigned bit)` 返回稳定编号与一句话说明；未知位返回 `"unknown"`。
- `unsigned keel_inv_count(void)` 返回 14，供自检遍历。
- 纯读：不写任何字段，不修复，不转状态，不调用 `keel_dispatch()`。

### 11.2b `fresh()` 的实际接线

- 六个场景文件里 22 个 `keel_unit u; keel_unit_init(&u);` 全部改为 `keel_unit u = fresh();`（含 `a`/`b`/`v` 三个多单元场景），入口唯一化。
- `fresh()` 初始化后立刻检查初始帧，违反即报「场景名 + step 0 + 编号」。
- 执行顺序与 golden 格式未动：`fresh()` 不写 trace，接线前后 `tests/golden/lifecycle-19.trace` md5 不变（S3 起该文件改名 `lifecycle-44.trace`，见 §12）（`5fd87efbaa51bcdf132035f3ef6f6bc2`）。
- **唯一无法走 `fresh()` 的地方**及其原因：`tests/lifecycle/test_invariants.c` 里的 `init_unit()`。它是检查器自测，要构造状态机永远走不到的非法帧，且该可执行不链接 `harness.c`（`fresh()` 依赖 harness 的全局场景名与失败计数）。它的初始帧单独检查：`t_legal_frames()` 第一项就是 `keel_check_invariants(&u) == 0`。

### 11.3 harness 接线

- 新增 `keel_unit fresh(void)`：初始化后立刻检查一次初始帧。
- `step()` 分发事件后立刻检查，违反就打印 `INVARIANT <场景名> step <序号> -> | I<n> ...` 并计入失败。
- 闸门只打印，不修改状态：trace 里没有新增字段，正常路径下 golden 不受影响。
- "不许绕过 `step()`" 目前是约定 + 代码评审项，没有机械强制手段（`keel_dispatch` 仍是外部可见符号）；检查器自测是唯一例外，它测的是检查器本身，且必须构造状态机走不到的帧。

### 11.4 新测试暴露的三处真实缺陷（已修）

三处都是**字段簿记**问题，不是语义问题：状态转换的判定没变，只是某些字段在新状态下被留成了旧值。

1. **开轮不复位子阶段**：三处开轮路径（`enter_starting()`、`FAILED(SETTLED)` 收到 `START_REQ` 直接开门、`settle_and_decide()` 兑现 `pending_start`）都没有把 `sub` 归回 `TERMINATING`。结果 `STARTING` 带着上一轮的 `SETTLED`，`decided_at_gen` 也停在旧代际——I7 直接报出来。
2. **`READY` 之后仍在途**：`PROC_CREATED` 把 `action_inflight` 置真，`READY` 没有清。于是整个 `RUNNING` 期间都宣称"有生命周期动作在途"，I5 报出来。`is_settled()` 恰好因为 `proc_exists` 也参与判定而没有出现错误结果，所以这个错误一直被掩盖。修法是在 `READY` 清掉它（在途动作 = 发信号未收尸 / 等组排空）。
3. **`reset` 不清引用**：`reset` 把 `FAILED(SETTLED)` 洗成 `STOPPED` 时保留了 `refs`，于是出现"停着但还有别人要它跑"的 `STOPPED`，I4 报出来。修法是在 `reset` 里 `refs = 0`（"清账"包含引用归零）。

连带影响：`test_events.c` 里 `t_pending_start_gate` 有一条断言原本在"兑现排队请求之后"检查 `sub == SETTLED` — 它检查的正是第 1 条缺陷的残留值。改为检查 `o.decided_now` 与 `sub == TERMINATING`（同一提交内已经是新一轮）。断言总数 135 → 136。

### 11.5 golden 更新

`tests/golden/lifecycle-19.trace` 已随这三处修复重新生成（md5 `5fd87efbaa51bcdf132035f3ef6f6bc2`），差异只出现在 `af`（`action_inflight`）与 `sub` 两列的若干行，以及场景 11 的断言计数。按第 6 节规则，这是"有意改语义必须同提交更新 golden"，原因即 11.4 的三条。

### 11.6 检查器自测（`tests/lifecycle/test_invariants.c`，独立可执行）

- 合法帧：初始态 + 通过 `keel_dispatch` 走到的每个已定义状态（含 `F(term)` / `F(SETTLED)` / 从未建进程的 `EXEC_FAILED`），掩码全 0。
- 单条违反：I1–I14 各有至少一个手工构造的帧，断言掩码**恰好等于那一位**（不是"含有那一位"），这样多报或少报都会失败。
- 多条违反：两组，断言掩码精确等于预期几位之并。
- 纯检查：`tool` 快照逐字段比较（26 个字段显式列出），**不用 `memcmp`**；非法帧与合法帧各测一次，检查前后逐字段一致。
- 诊断接口：14 条名字都以 `I` 开头，`keel_inv_count() == 14`。

## 12. S3 执行记录（矩阵扩格 + 台账）

### 12.1 台账与门

- 新增 `scripts/matrix_ledger.py`（196 行）：读 `STATE-MATRIX.md` §4 的表头与行名、扫 `tests/lifecycle/*.c` 里的 `/* covers: 状态+事件 */` 标注，生成 `docs/TEST-MATRIX.md`（一行一格，共 138 格）。
- 三种结论加一种附注：`覆盖：<场景名>` / `未覆盖：待补` / `尚未覆盖：事件未实现` / `尚未覆盖：来源不可区分`（`START_REQ(timer)` 这一行代码里分不出来源）。
- `--check` 让台账成为"矩阵 + 标注"的纯函数：磁盘文件与重新生成的结果不一致就 exit 1。CI 的 `strict` job 在 `check_lines.sh` 之后加了一步 `python3 scripts/matrix_ledger.py --check`，所以改了矩阵或加了场景却没更新台账，构建直接红。
- `scripts/check_lines.sh` 覆盖范围加上 `scripts/*.py`。
- 台账附两节"矩阵未登记、但代码里有 case 的事件"与"枚举存在、但没有任何 case 的事件"，用来把文档与代码的偏差摆在明面上，而不是塞进格子里装作覆盖。

### 12.2 场景：19 → 41

新增 22 个场景，全部按"矩阵空格"落点，并带 `covers` 标注。原 19 个场景同步补标注（纯注释，不改断言）。

### 12.3 新场景暴露的真实缺陷（四处，均已修）

1. `STOPPED + RESET` 被静默接受。矩阵这一格是 `R`，`do_stopped` 没有 `RESET` 分支，走了 `default`——既不拒绝也不审计。补 `reset_rejected`。
2. `STARTING / RUNNING / STOPPING + RESET` 同样被静默接受。矩阵四格都是 `R`，代码只有 `FAILED` 会拒绝。三处补 `reset_rejected`。
3. `STOPPING` 落 `STOPPED` 时不兑现 `pending_start`。排队请求已经入账（`refs`、`pending_start`），落点却不看它，于是造出"`STOPPED` 带着 `pending_start` 和 `refs`"的非法帧——不变量 I4 当场报出。修法：`landing_stopping()` 落 `STOPPED` 后立刻按排队请求开新一轮（`attempt_gen++`、`phase=WAIT_DEPS`、`start_now`），引用不重复增加。
4. 依赖失效不结引用。`STARTING` / `RUNNING` 收到 `DEPS_FAILED` 只写 `cause` 与状态，不撤销依赖来源自己那份引用，于是取消启动或用 `clear_result=OK` 落 `STOPPED` 时会带 `refs>0`——又是 I4 报出来的。修法：两处都按"失效的是依赖这一来源"撤销一份引用。

同时补一处语义不一致：`STOPPED + START_REQ` 开新一轮时没有置 `start_now`，与另外三条开轮路径（`F(settled)` 开门、`settle_and_decide()` 兑现排队、`landing_stopping()` 兑现排队）不一致，已补。

### 12.4 台账现状

138 格：覆盖 60、待补 0、事件未实现 72、来源不可区分 6。

- 72 格"事件未实现"= 12 个矩阵行 × 6 状态：`PART_OF_STOP`、`INTERNAL_RELEASE`、`UNPIN`、`DEPS_READY`、`EXEC_STARTED`、`RESTART_DELAY_ELAPSED`、`CONFIG_RELOAD`、`CLOSING`、`DEVICE_UP`、`DEVICE_DOWN`，加上 `MANAGER_SHUTDOWN`（枚举存在、无 case）与 `STOP_TIMEOUT`（代码里对应的是 `CLEANUP_TIMEOUT`，事件名不一致，需裁定后再转覆盖）。
- 6 格"来源不可区分"= `START_REQ(timer)` × 6：`keel_event` 不带来源字段，`FAILED` 期 timer 应默认 `R`（注 D）这条规则在 M1 无法表达。

### 12.5 与矩阵的已知偏差（不改代码，登记在案）

- `PROC_CREATED`、`PROC_EXIT_SIG`、`SCAN`、`CLEANUP_TIMEOUT`、`CLEANUP_FAILED` 在 `src/` 里有分支，但 `STATE-MATRIX.md` §4 没有对应行。其中 `PROC_CREATED` / `EXEC_STARTED` 的合并口径已被裁定为**不合并**，`PROC_EXIT_SIG` 应视作 `PROC_EXIT_FAIL` 的同类但 `cause=SIGNAL`；三者都需要补矩阵行才能进台账格子。
- `MANAGER_SHUTDOWN` 在矩阵五列都有明确转换，代码里 `KEEL_EV_SHUTDOWN` 枚举存在但没有任何 `case`——关机语义整体尚未实现（对应 `STATE.md` 4.7 的部分也还没有代码落点）。

### 12.6 两处补充（评审后追加）

**`stop_override` 的新轮复位已有测试证据**。`open_round()` 里 `stop_override = false` 是 S3 期间第六处行为变化，原先只藏在开轮辅助函数里。现由 `t_new_round_clears_stop_override` 明确断言两条路径：`STOPPED + STOP_REQ` 置真后 `START_REQ` 开轮必须清；`STOPPING` 里排队、落点兑现开新轮时同样必须清。

**`DEPS_FAILED` 的引用契约（M1 的假设，必须写明）**。`refs` 是聚合计数、不带来源身份，`if (refs > 0) refs--` 实际上依赖一条事件契约：**每次有效的 `DEPS_FAILED` 恰好对应一份依赖引用**。三个问题目前的答案：

1. **事件是否保证只对有效依赖失效发送一次？** 不保证。M1 只有两道间接保护：状态一旦离开 `STARTING` / `RUNNING`，重复事件就落到 `STOPPED`（`R`，不动引用）或 `FAILED`（`R`）；以及旧的 `attempt_gen` 被丢弃。`t_deps_failed_reference_contract` 断言了这条重复路径。
2. **重复事件是否可能误减其他来源的引用？** 会。`refs > 1` 且仍在 `STARTING` / `RUNNING` 时，代码无法区分"哪一份"被撤销。M1 只在 `refs == 1` 的单来源情形下验证，多来源情形记为**未决**，等引入按来源拆分的引用结构（随 `INTERNAL_RELEASE` / `UNPIN` 一起）时处理——不能长期把 `refs` 当成"可以随便减一的数字"。
3. **`refs == 0` 时收到 `DEPS_FAILED` 如何审计？** 当前 `if (refs > 0)` 保证不减成负数，但 M1 没有审计设施，既不记事件也不报错。这是缺口，登记在此，实现审计后补。

**台账的能力边界（别把它当行为证明）**。`matrix_ledger.py` 读的是 `covers` 注释，它能保证"矩阵行与台账同步、场景标注与台账同步、有标注才记账、CI 挡住脱节"，但**不能独立证明场景真的进入了那个状态再发那个事件**——它不执行测试，也不是分支覆盖率。台账里的"覆盖 60 格"准确说法是"60 格有场景声明覆盖，且该场景在现有测试里被执行"。

## 13. S4 执行记录

### 13.1 覆盖率（`scripts/coverage.sh`）

独立构建目录 `build-cov`，`-Dc_args=--coverage -Dc_link_args=--coverage`，跑
`lifecycle_test` + `invariants_test` + `prop_test` 三个可执行，再用 `gcov -b -c` 读汇总。
**只记录实际结果，不设阈值**。本地一台机器（gcc 11.4.0 / gcov 11.4.0）的实际输出：

- `src/keel_lifecycle.c`：`Lines executed:86.21% of 428`、`Branches executed:79.46% of 185`、
  `Taken at least once:66.49% of 185`、`Calls executed:95.56% of 45`
- `src/keel_invariants.c`：`Lines executed:98.65% of 74`、`Branches executed:100.00% of 123`、
  `Taken at least once:91.06% of 123`、`Calls executed:100.00% of 2`

这些数字只说明"现有 43 个场景 + 随机流走到过哪些行/分支"，不构成行为证明；
没走到的分支清单没有单独导出，属于未覆盖部分。

### 13.2 属性测试（`tests/prop/prop_test.c`）

独立可执行，三颗固定种子 `0x5EED / 0xC0FFEE / 0xDEADBEEF`，每颗 200 步。每步：
随机投递一个已实现事件（13 个，`SHUTDOWN` 零分支不参与）、每 7 步插一次旧代际投递、
每步跑 I1–I14（走 `harness` 的 `step()`），并检查五条跨帧性质 + 逐事件幂等性。
失败输出种子、步号与**从第 1 步开始的完整事件序列**（可照抄重放），不只留种子号。

随机流的三条约束（都是"把已知边界与真 Bug 分开记账"，不是掩盖）：

1. `refs >= 1` 时不再投 `START_REQ`——`refs > 1` 属已登记未决（§12.6），随机测试不碰。
2. 信号事件 payload 限定 1..64——越界值由 `I10` 负责抓，属输入合法性而非状态机职责。
3. `START_REQ` 不做重复投递——重复请求合法增加引用，它的规则由确定性场景固定。

### 13.3 执行中发现的三处"测试自身"问题（已修，非状态机缺陷）

- 起初对 `START_REQ` 也做重复投递，把 `refs` 升到 2，随即由 `DEPS_FAILED` 造出
  `STOPPED` 带 `refs=1` 的非法帧——正是 §12.6 登记的未决，不是新 Bug。改为随机流不碰。
- 信号 payload 用 0..255，`& 0x7f` 后出现 119 这类不可能的信号号，被 `I10` 抓住。
  改为 1..64。
- 跨帧性质 P3 起初写成"`notified_gen` 绝不回退"，与 `open_round()`(:144) 开轮清零冲突。
  收窄为"同一 `attempt_gen` 内不回退"，开轮清零允许。

### 13.4 幂等性逐事件定义（`docs/IDEMPOTENCE.md`）

按评审要求把"重复投递 ≤ 一次有效"拆开写：唯一允许重复改引用的是 `START_REQ`；
其余 11 个已实现事件在同态重复必须逐字段不动，并逐个给了 `src/keel_lifecycle.c` 的落点行号；
`SHUTDOWN` 单独标注"无分支 ≠ 幂等"。

### 13.5 CI 挂接

`strict` 矩阵每个 job 都跑 `build_strict.sh`（其中 `meson test` 已含 `prop` 用例）；
覆盖率只在 `gcc-13 / x86_64` 一个 job 上跑（`gcov` 只随 gcc），步骤名
`Coverage report (gcc only, gcov)`。

### 13.6 口径：测试通过 ≠ 状态机已充分验证

S4 的产出要被如实读成两句话，不能混成一句：

- **已做的**：43 个确定性场景逐字节比对、每步 I1–I14、三颗固定种子的 200 步随机流、五条跨帧性质、一次性覆盖率采集。
- **没做的**：86.21% 行覆盖 / 79.46% 分支覆盖 明确说明还有未覆盖空间（未导出清单）；随机流只覆盖进程内状态机（不 fork/kill/碰 fd），事件空间里的 `SHUTDOWN`、`refs>1` 多来源、`START_REQ(timer)` 来源表达都没有被它触达；覆盖率与属性测试都不能替代对资源生命周期（真实进程组、信号、cgroup 排空）的验证。

`scripts/coverage.sh` 的两个前提也在此记录：独立构建目录 `build-cov`（不污染 `build/`，不进 git），`lifecycle_test` / `invariants_test` / `prop_test` 三个可执行都参与采集；
`build-cov` 下若 gcov 无汇总行，脚本 exit 1，不留空报告。

### 13.7 未覆盖清单（S4 后续补强，不重开 S4）

`scripts/coverage.sh` 现在除了汇总行，还导出 `build-cov/uncovered.txt`：逐源文件的
`#####` 行号、`never executed` 分支、`executed-but-taken-0%` 分支（清单是构建产物，不入库）。
本机一次实际采集：`keel_lifecycle.c` 未覆盖行 59 条、未执行分支 40 条、
"执行到但从未走通的分支" 0 条；`keel_invariants.c` 未覆盖行 1 条（`:16`）、未执行分支 0 条。

按语义重要性分三类（分类是判断，不是覆盖率结论）：

- **展示函数（语义无风险，但确实没测）**：`:42-:98` 一整段 `keel_state_name` /
  `keel_sub_name` / `cause` / `notify` 的 `switch`，加 `keel_check_code` 的 `STARTING` 分支
  （`:609-:614`，`--check` 路径当前无人调用）。
- **幂等早退（语义重要）**：`commit_decision` 返回 false（`:159-:161`）、
  `settle_and_decide` 的两处早退（`:170` 已 SETTLED、`:177` 未 settled）、
  `landing_stopping` 的"还没干净，等下一次"（`:430`）。这些正好是"重复调用不出错"的支撑点，
  值得单独补确定性场景，而不是靠随机流撞。
- **真正的行为缺口（语义重要）**：`oneshot` 成功退出落 `STOPPED`（`:198-:201`，测试里
  `oneshot` 从未置真）；`RUNNING` 下信号退出写证据（`:408-:411`）；
  `RESET` 后立刻兑现 `pending_start`（`:569-:571`）；脏 `STOPPED` 发现残留进 `FAILED`（`:260`）；
  `RUNNING` 下 `STOP_REQ` 因 `refs > 1` 被拒（`:378-:379`，属已登记未决区域）。
- 其余（`:137`、`:248` 等）是防御分支，正常路径下不可达，测它要先造非法帧。

**不设 90%/95% 硬门槛**。补哪些先按上面第二、三类排，补完再谈阈值。

### 13.8 P1 前置条件收紧与判别力验证

`tests/prop/prop_test.c` 的 `legal_open_round(const keel_unit *pre, keel_event e)` 现在吃整帧，
按开轮入口逐条查必要前置：

- `STOPPED + START_REQ`：无条件合法（停着就是可以重开）。
- `FAILED + START_REQ`：必须 `sub == SETTLED` 且 `is_settled(pre)` 为真（"立刻开门"的门槛）。
- `STOPPING + PROCS_GONE/SCAN`：必须 `pending_start` 为真（否则落 `STOPPED`，不该开轮）。
- `FAILED + PROCS_GONE/SCAN`：必须 `pending_start` 为真（`settle_and_decide` 里兑现排队的分支）。
- `FAILED + RESET`：必须 `sub == SETTLED` 且 `is_settled(pre)` 为真（reset 的门槛）。
- 其余组合一律非法。

判别力验证（临时变异，未提交）：把 `landing_stopping()` 里的 `if (u->pending_start)` 反转成
`if (!u->pending_start)` 后跑 `0x5EED`，P1 立刻报
`P1 前置条件不成立却开轮: st=1 sub=0 pend=0 settled=1 + PROC_EXIT_FAIL`；改回源码后三个种子恢复 0 失败。
另外确认这条检查本身在跑：同一变异流程里打印开轮命中，`0x5EED` 的 200 步里命中 33 次。

**提交卫生**：`13828f8` 误把仓库根目录的 `keel_lifecycle.c.gcov` 入库（手动跑 gcov 留下的产物），
已 `git rm --cached` 删除，并在 `.gitignore` 增加 `*.gcov`。覆盖率脚本本身也只在 `build-cov` 里写 `.gcov` 且跑完即删。

## 14. R1-B 执行记录（真实单进程生命周期）

**范围**：只做单进程。`fork` / `exec` 握手 / `waitpid` / `EINTR` / `ECHILD` / `TERM` / `KILL` /
单进程收尸。**不测进程组整树排空、不接状态机、不改 `is_settled()` 语义**（`docs/RESOURCE-MODEL.md` §7.1）。
`src/` 一行未改，`keel_unit` 没加字段。

**两个新可执行**

- `tests/helpers/svcprobe.c`（`build/svcprobe`）：测试替身，只做进程与管道。
  模式 `ok` / `exit-code <n>` / `sleep` / `ignore-term` / `exec-fail`。
  通道 fd 3 通知（`READY <pid>`）、fd 4 命令、fd 5 exec 报告。
- `tests/real/real_test.c`（`build/real_test`）：`meson test` 里叫 `real`，
  参数是 `svcprobe` 的路径，截止时间由 `KEEL_DEADLINE_MS` 给（默认 5000ms）。

**exec 成败怎么判**（R1-B 唯一的新握手）

- 普通模式：`svcprobe` 一启动就 `close(fd 5)` → 测试侧读到 EOF，含义是"到这里没有发生 exec 失败"。
- `exec-fail`：`svcprobe` 先把 fd 5 设 `FD_CLOEXEC`，再 `execv` 一个不存在的路径。
  exec 成功时内核会关掉 fd 5（读 EOF）；exec 失败时 fd 5 还在，写 `EXECFAIL <errno>` 后 `_exit(127)`。
  所以**成败只看 fd 5 上是 EOF 还是数据，不看退出码**（RT-03 里专门断言"收尸之前就已判定失败"）。

**已执行**（71 项断言）：RT-01 `ok`（含"收尸前 `kill(pid,0)` 仍在、`has_status` 为假"）、RT-02 `exit-code 7`
（退出码落 8..15 位、低 7 位为 0）、RT-03 `exec-fail`（`EXECFAIL` 且 `errno == ENOENT`、退出 127）、
RT-04 `sleep` + 单 PID `SIGTERM`、RT-05 `ignore-term`（TERM 后仍有进程、再 `SIGKILL` 收尸 9）、
RT-06 收尸三分（① 自己收过 → `EXPECTED_NO_CHILD`；② 被 `SIGCHLD` 处理里的另一个收尸人抢走 →
`ACCOUNTING_ERROR`；③ **真实子进程、故意不登记**，内核照样把尸体交给我们 → `OWNERSHIP_ERROR`）。
③ 原来拿 `999999` 测，只能证明 `waitpid` 对非子进程返回 `ECHILD`，已改成真子进程；
分类顺序也随之改成「没登记先判归属错误」——能收不等于该收。

**没执行（也故意不做）**

- RT-04 / RT-05 的**整组**形式（`kill(-pgid, …)`）留 R1-C：R1-B 的许可边界不含进程组方案。
- `spawn` / `parent-exit` / `escape-group` / `hold-fd` / `fd-count` 五种模式尚未实现：
  它们分别属 R1-C（组与残留）和 R1-D（fd 契约、R19 缺口），提前实现等于提前扩范围。
- RT-16 / RT-17 只写了判据，没落地（要等 R1-D 的字段裁定）。

**口径**：这 71 项断言只说明"单进程的创建、退出证据、信号终止、重复收尸分类在跑过的路径上没出问题"。
它**不证明**进程组已排空、不证明资源所有权判断正确、不证明 `is_settled()` 的语义成立；
`is_settled()` 至今仍不是"进程树已清空"的充分证明。
