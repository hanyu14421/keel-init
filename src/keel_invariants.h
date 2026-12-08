/* keel_invariants.h — 生命周期不变量检查器（内部接口，不进生产运行时行为）。
 *
 * 它回答的问题是"当前这组字段符不符合设计约束"，与 is_settled() 回答的
 * "资源清完了没有"是两件事：is_settled() 是状态机的输入，本检查器是外部观察者的判据。
 * 两者不互相替代，keel_dispatch() 也不调用本检查器。
 *
 * 纯检查：只读，不修改任何字段、不修复、不转状态。
 * 可诊断：返回违反项的位掩码，每一项对应一条有设计依据的约束。
 */
#ifndef KEEL_INVARIANTS_H
#define KEEL_INVARIANTS_H

#include "keel_lifecycle.h"

/* 位掩码。一个帧可以同时违反多条，调用方按位取。 */
#define KEEL_INV_STATE        (1u << 0)  /* I1  状态值必须是五态之一 */
#define KEEL_INV_SUB          (1u << 1)  /* I2  子阶段只能是 TERMINATING / SETTLED */
#define KEEL_INV_SETTLED_EQ   (1u << 2)  /* I3  is_settled() ⇔ FAILED(SETTLED) ∨ STOPPED */
#define KEEL_INV_STOPPED_CLEAN (1u << 3) /* I4  STOPPED 必须全干净且账已结清 */
#define KEEL_INV_INFLIGHT     (1u << 4)  /* I5  在途动作只允许出现在三个态 */
#define KEEL_INV_DELAYED      (1u << 5)  /* I6  延迟任务只允许出现在 STARTING / FAILED */
#define KEEL_INV_DECIDED      (1u << 6)  /* I7  决算标志绑轮次：SETTLED 必须恰好决算本轮 */
#define KEEL_INV_NOTIFIED     (1u << 7)  /* I8  通知代际：不超前、且发过就必须已不满足 */
#define KEEL_INV_SATISFIED    (1u << 8)  /* I9  satisfied 只在 RUNNING 为真 */
#define KEEL_INV_EXITSTATUS   (1u << 9)  /* I10 退出证据编码合法（信号低 7 位 / 退出码 8..15 位） */
#define KEEL_INV_PENDING      (1u << 10) /* I11 pending_start 只能排在这两个态 */
#define KEEL_INV_OVERRIDE     (1u << 11) /* I12 stop_override 只能出现在这三个态 */
#define KEEL_INV_GENERATION   (1u << 12) /* I13 attempt_gen == 0 ⇒ 从未开过轮 */
#define KEEL_INV_CAUSE_CLEAR  (1u << 13) /* I14 STARTING / RUNNING 的 cause 必须是 NONE */

/* 返回违反项掩码，0 表示这一帧符合全部已定义约束。 */
unsigned keel_check_invariants(const keel_unit *u);

/* 给单个位，返回稳定的编号与一句话说明，例如 "I4 ..."。未知位返回 "unknown"。 */
const char *keel_inv_str(unsigned bit);

/* 已定义的位数（用于遍历 / 自检）。 */
unsigned keel_inv_count(void);

#endif
