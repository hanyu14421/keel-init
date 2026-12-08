/* keel_invariants.c — 不变量检查器的实现。纯函数，只读。
 * 每条约束后面注明设计依据，避免"为了凑数制造重复约束"。
 */
#include "keel_invariants.h"

/* 退出证据编码：正常退出 code 放在 8..15 位；信号号放在低 7 位。 */
#define KEEL_WSTATUS_CODE_BITS 0xff00
#define KEEL_WSTATUS_SIG_MASK  0x7f
#define KEEL_WSTATUS_SIG_MAX   64   /* Linux 最大信号号（SIGRTMAX） */

static bool inv_exit_status(const keel_unit *u)
{
    if (!u->has_exit_status)
        return u->exit_status == 0;
    if (u->exit_status < 0)
        return false;
    /* 自定义 wstatus，不是完整 wait status：bit7 不承载 core dump，恒为 0。
     * 信号路径：低 7 位是信号号，有效范围 1..KEEL_WSTATUS_SIG_MAX（0 表示"没有信号"，
     * 与 PROC_EXIT_SIG 事件语义矛盾）；正常路径：只剩 8..15 位的退出码。 */
    if ((u->exit_status & KEEL_WSTATUS_SIG_MASK) != 0) {
        return u->exit_status >= 1 && u->exit_status <= KEEL_WSTATUS_SIG_MAX;
    }
    return (u->exit_status & ~KEEL_WSTATUS_CODE_BITS) == 0;
}

unsigned keel_check_invariants(const keel_unit *u)
{
    unsigned m = 0;

    /* I1（STATE.md §2：五存储态，没有第六个） */
    if (u->st != KEEL_STOPPED && u->st != KEEL_STARTING &&
        u->st != KEEL_RUNNING && u->st != KEEL_STOPPING && u->st != KEEL_FAILED)
        m |= KEEL_INV_STATE;

    /* I2（FAILED.md 2.2：子阶段只有 TERMINATING / SETTLED） */
    if (u->sub != KEEL_TERMINATING && u->sub != KEEL_SETTLED)
        m |= KEEL_INV_SUB;

    /* I3（FAILED.md 2.2：子阶段只由 is_settled() 判，而且只在 FAILED 里判）
     * FAILED 的 SETTLED 必须真的干净；反过来说，干净了就不许还挂 TERMINATING。
     * 注意 STARTING 时资源常常也干净（exec 还没创建进程），所以"干净"不等于终态，
     * 这里只对 FAILED 做双向等价；STOPPED 的干净由 I4 单独负责。 */
    if (u->st == KEEL_FAILED) {
        bool settled_frame = is_settled(u);
        bool sub_settled = (u->sub == KEEL_SETTLED);
        if (settled_frame != sub_settled)
            m |= KEEL_INV_SETTLED_EQ;
    }

    /* I4（STATE.md §2 / 注 L：STOPPED 是唯一可以放心重开的态，账必须结清） */
    if (u->st == KEEL_STOPPED) {
        if (u->proc_exists || !u->group_empty || u->action_inflight ||
            u->delayed || u->pending_start || u->refs != 0)
            m |= KEEL_INV_STOPPED_CLEAN;
    }

    /* I5（is_settled 的定义域：等就绪、等收尸、等排空都算在途；这些只发生在这三个态） */
    if (u->action_inflight) {
        if (u->st != KEEL_STARTING && u->st != KEEL_STOPPING &&
            u->st != KEEL_FAILED)
            m |= KEEL_INV_INFLIGHT;
    }

    /* I6（延迟任务 = 重启退避 / socket 激活；只在开轮与收尾两处存在） */
    if (u->delayed && u->st != KEEL_STARTING && u->st != KEEL_FAILED)
        m |= KEEL_INV_DELAYED;

    /* I7（FAILED.md 4.6：一次性决算与 SETTLED 同一提交，且绑 attempt_gen） */
    if (u->attempt_gen != 0 && u->decided_at_gen > u->attempt_gen)
        m |= KEEL_INV_DECIDED;
    if (u->sub == KEEL_SETTLED && u->decided_at_gen != u->attempt_gen)
        m |= KEEL_INV_DECIDED;

    /* I8（FAILED.md 4.5：通知同轮一次；发过通知意味着 satisfied 已翻成 false） */
    if (u->notified_gen > u->attempt_gen)
        m |= KEEL_INV_NOTIFIED;
    if (u->notified_gen != 0 && u->satisfied)
        m |= KEEL_INV_NOTIFIED;

    /* I9（STATE.md：satisfied 只在 RUNNING 为真；离开可用态的那一刻就翻 false） */
    if (u->satisfied && u->st != KEEL_RUNNING)
        m |= KEEL_INV_SATISFIED;

    /* I10（FAILED.md 2.3：last_exit_status 是退出事实，编码必须能被解释） */
    if (!inv_exit_status(u))
        m |= KEEL_INV_EXITSTATUS;

    /* I11（注 L：排队意图只在这两个态；STARTING 里再收请求是加引用，不是排队） */
    if (u->pending_start && u->st != KEEL_STOPPING && u->st != KEEL_FAILED)
        m |= KEEL_INV_PENDING;

    /* I12（矩阵 STOPPED+STOP_REQ 一格：停着的单元也会记下已受理的停止请求事实） */
    if (u->stop_override && u->st != KEEL_STOPPED && u->st != KEEL_STOPPING &&
        u->st != KEEL_FAILED)
        m |= KEEL_INV_OVERRIDE;

    /* I13（注 M：attempt_gen == 0 表示一轮都没开过） */
    if (u->attempt_gen == 0) {
        if (u->cause != KEEL_CAUSE_NONE || u->phase != KEEL_PHASE_NONE ||
            u->decided_at_gen != 0 || u->notified_gen != 0 || u->ever_satisfied)
            m |= KEEL_INV_GENERATION;
    }

    /* I14（STATE.md 4.5：cause 是"离开可用态"的原因，开轮时要清空） */
    if ((u->st == KEEL_STARTING || u->st == KEEL_RUNNING) &&
        u->cause != KEEL_CAUSE_NONE)
        m |= KEEL_INV_CAUSE_CLEAR;

    return m;
}

const char *keel_inv_str(unsigned bit)
{
    switch (bit) {
    case KEEL_INV_STATE: return "I1 状态值必须是五态之一";
    case KEEL_INV_SUB: return "I2 子阶段只能是 TERMINATING/SETTLED";
    case KEEL_INV_SETTLED_EQ: return "I3 干净 ⇔ FAILED(SETTLED) 或 STOPPED";
    case KEEL_INV_STOPPED_CLEAN: return "I4 STOPPED 必须干净且账已结清";
    case KEEL_INV_INFLIGHT: return "I5 在途动作只能在 STARTING/STOPPING/FAILED";
    case KEEL_INV_DELAYED: return "I6 延迟任务只能在 STARTING/FAILED";
    case KEEL_INV_DECIDED: return "I7 决算必须恰好绑定本轮 attempt_gen";
    case KEEL_INV_NOTIFIED: return "I8 通知代际不超前且发过即不满足";
    case KEEL_INV_SATISFIED: return "I9 satisfied 只在 RUNNING 为真";
    case KEEL_INV_EXITSTATUS: return "I10 退出证据编码非法";
    case KEEL_INV_PENDING: return "I11 pending_start 只能排在 STOPPING/FAILED";
    case KEEL_INV_OVERRIDE: return "I12 stop_override 只能出现在 STOPPED/STOPPING/FAILED";
    case KEEL_INV_GENERATION: return "I13 attempt_gen == 0 必须意味着从未开轮";
    case KEEL_INV_CAUSE_CLEAR: return "I14 STARTING/RUNNING 的 cause 必须是 NONE";
    default: return "unknown";
    }
}

unsigned keel_inv_count(void)
{
    return 14u;
}
