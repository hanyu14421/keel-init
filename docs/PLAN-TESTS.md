# 测试拆分与矩阵扩充方案（待审）

状态：**S1 已执行**（S2–S4 未开始，逐阶段等批准）。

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
