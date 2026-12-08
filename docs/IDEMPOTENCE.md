# 幂等性：逐事件定义

属性测试需要一条可判定的规则，而"重复投递同一事件 ≤ 一次有效"这句概括太宽、
会把已经冻结的语义当成缺陷（例如 `START_REQ` 在 `STARTING` 重复到达，
`STATE.md` 明确允许引用计数增加）。所以这里逐事件写清：**重复到达时哪些必须无副作用、
哪些允许改字段、哪些被状态路径挡掉，以及旧代际/迟到事件的单独规则。**

"重复到达"的判定前提：同一条事件、同一状态、同一 `attempt_gen`、同一 payload。
下面每条都给了实现落点，规则不是描述，而是可以在代码里指到行的约束。
`src/keel_lifecycle.c` 的入口按态分组：`do_stopped`(:235)、`do_starting`(:294)、
`do_running`(:369)、`do_stopping`(:453)、`do_failed`(:509)。

## 全局前置：代际校验（不是幂等的一部分，但先于它）

`keel_dispatch()` 开头就丢弃代际不符的事件（`in.gen != 0 && in.gen != attempt_gen`），
返回 `stale = true`，**整条丢弃、不部分吸收**。旧代际事件不参与幂等判断：
它根本不该进入任何分支，属性测试对它只检查"帧一个字段都没动"。

## 允许改变引用的事件（唯一一个）

**`START_REQ`**。`STARTING`(`:297`)与 `RUNNING`(`:372`)重复到达都 `refs++`，
这是设计：多一个请求方就是多一份引用。`STOPPED`(`:238`)重复到达会开新一轮——第一次就离开了
`STOPPED`，第二次落在 `STARTING` 上变成 `refs++`。`FAILED`(`:512`)已 settled 时立刻开门，
否则只 `pending_start = true`（布尔置位天然幂等）。
**因此随机测试不把 `START_REQ` 的重复投递当作"必须无副作用"，也不把它投两次**：
它的入账规则已经由确定性场景固定（`t_stopped_start_req_opens_round`、
`t_stopping_start_req_queue`、`t_failed_settled_multi_start`）。

## 重复必须一个字段都不动的事件

下面 11 个事件在同态重复到达时，**在"单来源引用契约成立"（`refs ≤ 1`）且满足该事件前置条件的范围内**，
帧必须逐字段相同（属性测试逐条断言）。这句话的范围限定是必要的：`STOP_REQ` 的递减同样依赖
"一份请求对应一份引用"，`refs > 1` 时第二次到达可能继续递减——状态仍相同、字段却不相同。
不能让一条局部测试约束变成超出现有设计能力的全局承诺。

- **`STOP_REQ`**。`STOPPED`(:244)：置 `stop_override` 并 `refs--`（有 `refs > 0` 保护，
  第二次已是 0 就不再减）；`STOPPING`(:462)、`FAILED`(:530)：同样只置位 + 减一份。
  重复到达时 `stop_override` 已为真、`refs` 已为 0，故幂等。
  **依赖同一假设**：`refs` 是聚合计数，一份停止请求只对应一份引用（见文末未决）。
- **`PROC_CREATED`**。只在 `STARTING`(:304)有分支：置三个资源事实并把 `phase` 改到
  `WAIT_READY`；第二次到达写的还是同一组值。注意一个**单槽**限制：状态机只有一个
  `proc_exists`，无法表达"又创建了一个进程"，重复到达在字段层看不出区别。
- **`EXEC_FAILED`**。`STARTING`(:311)直接进 `FAILED(SETTLED)`；第二次落在 `FAILED`，
  `do_failed` 没有这个 case → 无副作用。
- **`READY`**。`STARTING`(:315)进 `RUNNING` 并清 `action_inflight`；重复落在 `RUNNING` 无 case。
- **`PROC_EXIT_OK` / `PROC_EXIT_FAIL` / `PROC_EXIT_SIG`**。`STARTING`(:345)与
  `RUNNING`(:400)进 `FAILED(TERMINATING)` 并写退出证据；`STOPPING`(:469)只清 `proc_exists`
  并写证据，不改 cause、不进 `FAILED`；`FAILED`(:575)无分支。重复到达时证据位同一值，
  因此幂等。**payload 责任在调用方**：信号号必须是 1..64，越界由 `I10` 抓（不是本层修复）。
- **`START_TIMEOUT`**。`STARTING`(:323)进 `FAILED`；重复落在 `FAILED` 无 case。
- **`PROCS_GONE`**。`STOPPING`(:481)落点并兑现 `pending_start`；`FAILED`(:536)走
  `settle_and_decide`（已决算则不再动）；`STOPPED`(:255)仅在发现残留时进 `FAILED`，干净则无变化。
- **`CLEANUP_TIMEOUT`**。`STOPPING`(:488)只置 `stop_timed_out`，不做转换；重复置同一真值。
- **`CLEANUP_FAILED`**。`STOPPING`(:493)落 `FAILED`；`FAILED`(:548)只把 `clear` 置
  `FAILED`。重复到达都是同一个枚举值。
- **`SCAN`**。纯读式判决：`STOPPING`(:499)与 `PROCS_GONE` 同一出口、`FAILED`(:543)只在
  `is_settled()` 时决算、`STOPPED`(:256)只在发现残留时进 `FAILED`。
- **`RESET`**。`FAILED(SETTLED)` 接受一次（清账、`cause = CLEARED`、`refs = 0`）并落
  `STOPPED`；第二次落在 `STOPPED` 被拒（`:251`）。`STARTING`/`RUNNING`/`STOPPING` 一律
  `reset_rejected`，不动字段。

## 没有分支的事件

**`SHUTDOWN`**：枚举存在、`keel_dispatch` 里零 case，任何状态下重复都是无副作用——
这不是"幂等性达标"，而是**整个关机生命周期尚未落地**，台账把它记在"事件未实现"里。

## 跨帧性质（不属于幂等，但随机流里同时验证）

同一条事件重复问的是"帧内"，跨帧问的是"跨若干步"。五条写在 `tests/prop/prop_test.c`：

1. `attempt_gen` 单调不减，且只允许在真开轮的入口（`START_REQ` / `RESET` / `PROCS_GONE` / `SCAN`）增加。
2. 同一 `attempt_gen` 内 `cause` 不可被覆盖；唯一例外是 `RESET` 清账写 `CLEARED`。
3. `notified_gen` 同一轮内不回退；开新一轮时 `open_round`(:144) 复位为 0 是设计，允许。
4. 旧代际事件不污染当前轮（`stale` 且帧全等）。
5. `FAILED` 未 `is_settled()` 时 `RESET` 绝不落 `STOPPED`（看资源事实，不只看状态枚举）。

## 未决：`refs` 是聚合计数

`decrement` 一律写作"撤销一份"，但不带来源身份。因此上面 `STOP_REQ` 与 `DEPS_FAILED`
的幂等都建立在"一份事件对应一份引用"的假设上。`refs > 1` 时按来源撤哪一份无法表达，
这条**登记为未决**（`docs/PLAN-TESTS.md` §12.6），随机测试按约束不把 `refs` 升到 1 以上，
等引用来源模型（`INTERNAL_RELEASE` / `UNPIN`）正式设计后解决。
