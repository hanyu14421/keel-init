/* keel_lifecycle.c — M1 五态核心。纯状态机：不 fork、不 kill、不 select。
 *
 * 契约来源：docs/STATE-MATRIX.md 的格子与注解（注 A/B/C/E/F/G/H/J/M）、
 *           docs/FAILED.md 的进入顺序与原子收敛（2.1/2.3/2.4/4.6/5）。
 */
#include "keel_lifecycle.h"

#include <stdio.h>
#include <string.h>

/* ---------- 小工具 ---------- */

static bool is_self_failure(keel_cause c)
{
    switch (c) {
    case KEEL_CAUSE_EXIT_FAILURE:
    case KEEL_CAUSE_SIGNAL:
    case KEEL_CAUSE_START_TIMEOUT:
    case KEEL_CAUSE_EXEC_FAILED:
    case KEEL_CAUSE_START_FAILED:
    case KEEL_CAUSE_RESTART_EXHAUSTED:
        return true;
    default:
        return false;
    }
}

static keel_notify notify_for(keel_cause c)
{
    switch (c) {
    case KEEL_CAUSE_DEPENDENCY_LOST:
        return KEEL_NOTIFY_DEPENDENCY_LOST;
    case KEEL_CAUSE_USER_STOP:
    case KEEL_CAUSE_PART_OF_STOP:
    case KEEL_CAUSE_MANAGER_SHUTDOWN:
        return KEEL_NOTIFY_PLANNED_STOP;
    default:
        return is_self_failure(c) ? KEEL_NOTIFY_SELF_FAILURE : KEEL_NOTIFY_NONE;
    }
}

const char *keel_state_name(keel_state s)
{
    switch (s) {
    case KEEL_STOPPED: return "STOPPED";
    case KEEL_STARTING: return "STARTING";
    case KEEL_RUNNING: return "RUNNING";
    case KEEL_STOPPING: return "STOPPING";
    case KEEL_FAILED: return "FAILED";
    }
    return "?";
}

const char *keel_sub_name(keel_sub s)
{
    return s == KEEL_SETTLED ? "SETTLED" : "TERMINATING";
}

const char *keel_cause_name(keel_cause c)
{
    switch (c) {
    case KEEL_CAUSE_NONE: return "NONE";
    case KEEL_CAUSE_EXIT_SUCCESS: return "EXIT_SUCCESS";
    case KEEL_CAUSE_USER_STOP: return "USER_STOP";
    case KEEL_CAUSE_PART_OF_STOP: return "PART_OF_STOP";
    case KEEL_CAUSE_MANAGER_SHUTDOWN: return "MANAGER_SHUTDOWN";
    case KEEL_CAUSE_DEPENDENCY_LOST: return "DEPENDENCY_LOST";
    case KEEL_CAUSE_EXIT_FAILURE: return "EXIT_FAILURE";
    case KEEL_CAUSE_SIGNAL: return "SIGNAL";
    case KEEL_CAUSE_START_TIMEOUT: return "START_TIMEOUT";
    case KEEL_CAUSE_EXEC_FAILED: return "EXEC_FAILED";
    case KEEL_CAUSE_START_FAILED: return "START_FAILED";
    case KEEL_CAUSE_RESTART_EXHAUSTED: return "RESTART_EXHAUSTED";
    case KEEL_CAUSE_CLEARED: return "CLEARED";
    }
    return "?";
}

const char *keel_clear_name(keel_clear c)
{
    switch (c) {
    case KEEL_CLEAR_NONE: return "-(none)";
    case KEEL_CLEAR_OK: return "OK";
    case KEEL_CLEAR_TIMEOUT: return "TIMEOUT";
    case KEEL_CLEAR_FAILED: return "FAILED";
    }
    return "?";
}

const char *keel_notify_name(keel_notify n)
{
    switch (n) {
    case KEEL_NOTIFY_NONE: return "NONE";
    case KEEL_NOTIFY_SELF_FAILURE: return "SELF_FAILURE";
    case KEEL_NOTIFY_DEPENDENCY_LOST: return "DEPENDENCY_LOST";
    case KEEL_NOTIFY_PLANNED_STOP: return "PLANNED_STOP";
    }
    return "?";
}

/* ---------- 谓词 ---------- */

bool is_settled(const keel_unit *u)
{
    return !u->proc_exists && u->group_empty && !u->action_inflight &&
           !u->delayed;
}

/* ---------- 内部动作 ---------- */

void keel_unit_init(keel_unit *u)
{
    *u = (keel_unit){ 0 }; /* 复合字面量清零：不碰 memset，类型一变也不会漏字段 */
    u->st = KEEL_STOPPED;
    u->sub = KEEL_TERMINATING; /* 只在 FAILED 有意义 */
    u->clear = KEEL_CLEAR_NONE;
    u->group_empty = true;
    u->refs = 0; /* 引用计数：谁要它跑，就记一份 */
}

/* cause 只在离开可用状态写一次；此后只有 reset 能覆盖（原则 25） */
static void write_cause(keel_unit *u, keel_cause c)
{
    if (u->cause_locked || c == KEEL_CAUSE_NONE)
        return;
    u->cause = c;
    u->cause_locked = true;
}

/* satisfied true→false 的那一刻发一次通知；从未 true 就不发 */
static void close_satisfied(keel_unit *u, keel_outcome *out)
{
    if (!u->satisfied)
        return;
    u->satisfied = false;
    if (u->notified_gen == u->attempt_gen && u->notified_gen != 0)
        return;
    u->notified_gen = u->attempt_gen;
    u->notify_code = notify_for(u->cause);
    out->notify = u->notify_code;
}

/* 开新一轮：round_seq++，清本轮的一次性状态；attempt_gen 由调用点决定是否 +1 */
static void open_round(keel_unit *u)
{
    /* 轮次身份 = attempt_gen：进 WAIT_DEPS / WAIT_RESTART 时递增过，
     * 所以这里只清"本轮已发通知"的记录，不复位任何轮次编号。 */
    u->notified_gen = 0;
    u->notify_code = KEEL_NOTIFY_NONE;
    u->clear = KEEL_CLEAR_NONE;
    u->stop_timed_out = false;
    u->stop_override = false; /* 上一轮的"已受理停止事实"不跨轮 */
    u->cause = KEEL_CAUSE_NONE;
    u->cause_locked = false;
}

/* 决算：本轮只做一次，且与子阶段跃迁在同一提交点。返回是否这次做的 */
static bool commit_decision(keel_unit *u)
{
    if (u->decided_at_gen == u->attempt_gen && u->decided_at_gen != 0)
        return false; /* 本轮已决算，后到者直接返回 */
    u->decided_at_gen = u->attempt_gen;
    return true;
}

/* 收敛到 SETTLED —— 子阶段 + 决算标志一起改，再执行一次决算动作 */
static void settle_and_decide(keel_unit *u, keel_outcome *out)
{
    if (u->st != KEEL_FAILED)
        return;
    if (u->sub == KEEL_SETTLED)
        return; /* 已收敛：幂等 */
    if (!is_settled(u))
        return;
    u->sub = KEEL_SETTLED;
    if (!commit_decision(u))
        return;
    out->decided_now = true;
    out->changed = true;

    /* 出口一：兑现排队请求（必须显式再过一次门槛，与"reset 后启动"同路） */
    if (u->pending_start) {
        u->pending_start = false;
        open_round(u);
        u->attempt_gen++;
        u->st = KEEL_STARTING;
        u->sub = KEEL_TERMINATING; /* 兑现排队请求也是开轮，子阶段同样必须复位 */
        u->phase = KEEL_PHASE_WAIT_DEPS;
        out->start_now = true;
        return;
    }
    /* 注意：这里**不自动重启**。`FAILED` 是终态，出去只有"兑现排队请求"（已过门槛）
     * 与"reset"。`restart_allowed` / `budget_ok` 在 M1 只作为事实保留，
     * 何时允许自动重启留待 M2 与 docs/STATE-MATRIX.md 注 A/注 B 对齐后再接线
     * （注 A/B 写的是"有重启余量→STARTING(WAIT_RESTART)"，与 FAILED.md 2.4
     * 的"启动失败后不许自动重启"存在冲突，尚未裁定）。
     */
    /* oneshot 成功退出，且无重启余量：这就是正常终局 */
    if (u->oneshot && u->cause == KEEL_CAUSE_EXIT_SUCCESS) {
        u->st = KEEL_STOPPED;
        u->sub = KEEL_TERMINATING;
    }
}

/* 进 FAILED：state → satisfied/notify → 清理判定，顺序不许倒 */
static void enter_failed(keel_unit *u, keel_outcome *out, keel_cause cause,
                         keel_clear clear_if_known)
{
    write_cause(u, cause);
    u->st = KEEL_FAILED;
    u->sub = KEEL_TERMINATING;
    u->phase = KEEL_PHASE_NONE;
    if (clear_if_known != KEEL_CLEAR_NONE)
        u->clear = clear_if_known;
    close_satisfied(u, out);
    out->changed = true;
    /* 资源本来就干净（例如 exec 从未成功）→ 进入即 SETTLED */
    settle_and_decide(u, out);
}

static void enter_starting(keel_unit *u, keel_phase ph)
{
    u->st = KEEL_STARTING;
    u->sub = KEEL_TERMINATING; /* 子阶段只属于 FAILED，开轮必须复位 */
    u->phase = ph;
    u->proc_exists = false;
    u->action_inflight = false;
    u->delayed = false;
    u->attempt_gen++; /* 注 M：进 WAIT_DEPS / WAIT_RESTART 时递增 */
    open_round(u);
}

/* ---------- STOPPED ---------- */

static void do_stopped(keel_unit *u, keel_input in, keel_outcome *out)
{
    switch (in.ev) {
    case KEEL_EV_START_REQ:
        enter_starting(u, KEEL_PHASE_WAIT_DEPS);
        u->refs++; /* 请求入账（停止时照减） */
        out->start_now = true; /* 开新一轮：标记必须与其它开轮路径一致 */
        out->changed = true;
        break;
    case KEEL_EV_STOP_REQ:
        /* 已经停着：撤销这份 manual 引用，记 stop_override，不做转换 */
        u->stop_override = true;
        if (u->refs > 0)
            u->refs--;
        out->changed = true;
        break;
    case KEEL_EV_RESET:
        /* 矩阵 STOPPED + RESET = R：停着就没什么账可清，不接受 */
        out->reset_rejected = true;
        break;
    case KEEL_EV_PROCS_GONE:
    case KEEL_EV_SCAN:
        /* 停着的单元本来就应该干净；若发现残留，说明上一轮没干净，
           但状态仍按资源事实走：不干净的 STOPPED 是非法的，落 FAILED */
        if (u->proc_exists || !u->group_empty) {
            enter_failed(u, out, KEEL_CAUSE_START_FAILED, KEEL_CLEAR_NONE);
        }
        break;
    default:
        break;
    }
}

/* ---------- STARTING ---------- */

static void starting_stop_request(keel_unit *u, keel_outcome *out)
{
    /* 注 H / 注 G：还有别的引用 → 拒绝；否则按有没有进程分两条 */
    if (u->refs > 1) {
        out->stop_rejected = true;
        return;
    }
    u->stop_override = true;
    if (u->refs > 0)
        u->refs--;
    if (!u->proc_exists) {
        /* exec 未成功：取消启动，直通 STOPPED(USER_STOP) */
        write_cause(u, KEEL_CAUSE_USER_STOP);
        u->st = KEEL_STOPPED;
        u->phase = KEEL_PHASE_NONE;
        u->clear = KEEL_CLEAR_OK;
        close_satisfied(u, out); /* 从未 RUNNING → 不发 */
        out->changed = true;
        return;
    }
    /* 注 G：exec 已成功 → FAILED(USER_STOP, TERMINATING)，不进 STOPPING */
    enter_failed(u, out, KEEL_CAUSE_USER_STOP, KEEL_CLEAR_NONE);
}

static void do_starting(keel_unit *u, keel_input in, keel_outcome *out)
{
    switch (in.ev) {
    case KEEL_EV_START_REQ:
        u->refs++;
        out->changed = true;
        break;
    case KEEL_EV_STOP_REQ:
        starting_stop_request(u, out);
        break;
    case KEEL_EV_PROC_CREATED:
        u->proc_exists = true;
        u->action_inflight = true;
        u->group_empty = false;
        u->phase = KEEL_PHASE_WAIT_READY;
        out->changed = true;
        break;
    case KEEL_EV_EXEC_FAILED:
        /* 本轮从未创建进程：跳过 STOPPING，直接 FAILED(*, SETTLED) */
        enter_failed(u, out, KEEL_CAUSE_EXEC_FAILED, KEEL_CLEAR_OK);
        break;
    case KEEL_EV_READY:
        u->st = KEEL_RUNNING;
        u->action_inflight = false; /* 等就绪结束：在途动作 = 发信号未收尸 / 等组排空 */
        u->phase = KEEL_PHASE_NONE;
        u->satisfied = true;
        u->ever_satisfied = true;
        out->changed = true;
        break;
    case KEEL_EV_START_TIMEOUT:
        enter_failed(u, out, KEEL_CAUSE_START_TIMEOUT, KEEL_CLEAR_NONE);
        break;
    case KEEL_EV_RESET:
        /* 矩阵：STARTING / RUNNING / STOPPING 的 RESET 都是 R，只记审计 */
        out->reset_rejected = true;
        break;
    case KEEL_EV_DEPS_FAILED:
        write_cause(u, KEEL_CAUSE_DEPENDENCY_LOST);
        if (u->refs > 0)
            u->refs--; /* 注 N：失效的是依赖这一来源，它自己的引用随事件撤销 */
        if (!u->proc_exists) {
            u->st = KEEL_STOPPED;
            u->phase = KEEL_PHASE_NONE;
            u->clear = KEEL_CLEAR_OK;
            close_satisfied(u, out);
        } else {
            u->st = KEEL_STOPPING;
            close_satisfied(u, out);
        }
        out->changed = true;
        break;
    case KEEL_EV_PROC_EXIT_OK:
    case KEEL_EV_PROC_EXIT_FAIL:
    case KEEL_EV_PROC_EXIT_SIG: {
        /* 注 A：启动阶段进程退出 → 一律 FAILED(TERMINATING) 收尾 */
        keel_cause c = KEEL_CAUSE_START_FAILED;
        if (in.ev == KEEL_EV_PROC_EXIT_FAIL)
            c = KEEL_CAUSE_EXIT_FAILURE;
        else if (in.ev == KEEL_EV_PROC_EXIT_SIG)
            c = KEEL_CAUSE_SIGNAL;
        u->has_exit_status = true;
        u->exit_status = (in.ev == KEEL_EV_PROC_EXIT_SIG)
                             ? (in.payload & 0x7f)
                             : (in.payload & 0xff) << 8;
        u->phase = KEEL_PHASE_NONE;
        enter_failed(u, out, c, KEEL_CLEAR_NONE);
        break;
    }
    default:
        break;
    }
}

/* ---------- RUNNING ---------- */

static void do_running(keel_unit *u, keel_input in, keel_outcome *out)
{
    switch (in.ev) {
    case KEEL_EV_START_REQ:
        u->refs++;
        out->changed = true;
        break;
    case KEEL_EV_STOP_REQ:
        if (u->refs > 1) {
            out->stop_rejected = true;
            break;
        }
        u->stop_override = true;
        if (u->refs > 0)
            u->refs--;
        write_cause(u, KEEL_CAUSE_USER_STOP);
        u->st = KEEL_STOPPING;
        close_satisfied(u, out);
        out->changed = true;
        break;
    case KEEL_EV_DEPS_FAILED:
        write_cause(u, KEEL_CAUSE_DEPENDENCY_LOST);
        if (u->refs > 0)
            u->refs--; /* 同上：依赖来源撤销引用，落 STOPPED 才可能带 refs==0 */
        u->st = KEEL_STOPPING;
        close_satisfied(u, out);
        out->changed = true;
        break;
    case KEEL_EV_RESET:
        out->reset_rejected = true; /* 矩阵：RUNNING + RESET = R */
        break;
    case KEEL_EV_PROC_EXIT_OK:
    case KEEL_EV_PROC_EXIT_FAIL:
    case KEEL_EV_PROC_EXIT_SIG: {
        /* 注 B：所有真实退出都先落 FAILED(TERMINATING)，不退回 STOPPING */
        keel_cause c = KEEL_CAUSE_EXIT_SUCCESS;
        if (in.ev == KEEL_EV_PROC_EXIT_FAIL)
            c = KEEL_CAUSE_EXIT_FAILURE;
        else if (in.ev == KEEL_EV_PROC_EXIT_SIG)
            c = KEEL_CAUSE_SIGNAL;
        u->has_exit_status = true;
        u->exit_status = (in.ev == KEEL_EV_PROC_EXIT_SIG)
                             ? (in.payload & 0x7f)
                             : (in.payload & 0xff) << 8;
        u->proc_exists = false;
        u->action_inflight = true; /* 还在等组内成员与收尸 */
        enter_failed(u, out, c, KEEL_CLEAR_NONE);
        break;
    }
    default:
        break;
    }
}

/* ---------- STOPPING ---------- */

/* STOPPING 的落点判决：PROCS_GONE 与资源扫描必须走同一个函数。
 * 发现来源不同，不许导致不同落点（回调/扫描都是"看到资源事实"的入口）。 */
static void landing_stopping(keel_unit *u, keel_outcome *out)
{
    if (!is_settled(u))
        return; /* 还没干净，等下一次 */
    if (u->stop_timed_out) {
        /* 注 E 第 1 步：超时定案。cause 不改写，只推 clear_result */
        enter_failed(u, out, u->cause, KEEL_CLEAR_TIMEOUT);
        return;
    }
    u->clear = KEEL_CLEAR_OK;
    u->st = KEEL_STOPPED;
    u->phase = KEEL_PHASE_NONE;
    out->changed = true;
    /* 停干净了才轮到排队的那一轮：否则 pending_start 会挂在 STOPPED 上变成非法帧
     * （I4：STOPPED 不许带 pending_start / refs）。引用已入账，这里不再加。 */
    if (u->pending_start) {
        u->pending_start = false;
        open_round(u);
        u->attempt_gen++;
        u->st = KEEL_STARTING;
        u->sub = KEEL_TERMINATING;
        u->phase = KEEL_PHASE_WAIT_DEPS;
        out->start_now = true;
    }
}

static void do_stopping(keel_unit *u, keel_input in, keel_outcome *out)
{
    switch (in.ev) {
    case KEEL_EV_START_REQ:
        /* 注 L：只入账 + 置 pending_start，不改本轮任何目标 */
        u->pending_start = true;
        u->refs++;
        out->changed = true;
        break;
    case KEEL_EV_STOP_REQ:
        u->stop_override = true;
        out->changed = true;
        break;
    case KEEL_EV_RESET:
        out->reset_rejected = true; /* 矩阵：STOPPING + RESET = R */
        break;
    case KEEL_EV_PROC_EXIT_OK:
    case KEEL_EV_PROC_EXIT_FAIL:
    case KEEL_EV_PROC_EXIT_SIG:
        /* 注 C：清理阶段的退出只是中间事实，不进 FAILED、不改 cause。
         * 但退出证据必须落全：正常/非零/信号三种都要写 wait 状态。 */
        u->proc_exists = false;
        u->has_exit_status = true;
        u->exit_status = (in.ev == KEEL_EV_PROC_EXIT_SIG)
                             ? (in.payload & 0x7f)        /* 信号号在低 7 位 */
                             : (in.payload & 0xff) << 8;  /* 退出码在 8..15 位 */
        out->changed = true;
        break;
    case KEEL_EV_PROCS_GONE:
        u->proc_exists = false;
        u->group_empty = true;
        u->action_inflight = false;
        out->changed = true;
        landing_stopping(u, out);
        break;
    case KEEL_EV_CLEANUP_TIMEOUT:
        /* 只记事实，不做状态转换（原文：继续等 PROCS_GONE） */
        u->stop_timed_out = true;
        out->changed = true;
        break;
    case KEEL_EV_CLEANUP_FAILED:
        u->clear = KEEL_CLEAR_FAILED;
        u->action_inflight = false;
        u->group_empty = false;
        enter_failed(u, out, u->cause, KEEL_CLEAR_FAILED);
        break;
    case KEEL_EV_SCAN:
        landing_stopping(u, out); /* 与 PROCS_GONE 同一判决，不看发现来源 */
        break;
    default:
        break;
    }
}

/* ---------- FAILED ---------- */

static void do_failed(keel_unit *u, keel_input in, keel_outcome *out)
{
    switch (in.ev) {
    case KEEL_EV_RESTART_REQ:
        /* 自动重启：不增加引用（策略方不是新的所有者），不写 pending_start，
         * 门槛与 START_REQ 一致：必须先 SETTLED 且资源真的干净。
         * 不满足就什么都不做——由策略方下一轮再投，绝不"先排队后放行"。 */
        if (u->sub == KEEL_SETTLED && is_settled(u)) {
            open_round(u);
            u->attempt_gen++;
            u->st = KEEL_STARTING;
            u->sub = KEEL_TERMINATING;
            u->phase = KEEL_PHASE_WAIT_RESTART;
            u->proc_exists = false;
            u->action_inflight = false;
            u->delayed = false;
            out->start_now = true;
            out->changed = true;
        }
        break;
    case KEEL_EV_START_REQ:
        u->refs++;
        if (u->sub == KEEL_SETTLED && is_settled(u)) {
            /* 已收干净：立刻开门。门槛已经满足，兑现不需要再等扫描。 */
            u->pending_start = false;
            open_round(u);
            u->attempt_gen++;
            u->st = KEEL_STARTING;
            u->sub = KEEL_TERMINATING; /* 同上：开轮复位子阶段 */
            u->phase = KEEL_PHASE_WAIT_DEPS;
            out->start_now = true;
            out->changed = true;
            break;
        }
        /* 还在收尾：只排队，不改本轮清理目标 */
        u->pending_start = true;
        out->changed = true;
        break;
    case KEEL_EV_STOP_REQ:
        u->stop_override = true;
        if (u->refs > 0)
            u->refs--;
        out->changed = true;
        break;
    case KEEL_EV_PROCS_GONE:
        u->proc_exists = false;
        u->group_empty = true;
        u->action_inflight = false;
        out->changed = true;
        settle_and_decide(u, out);
        break;
    case KEEL_EV_SCAN:
        /* 清理回调与资源扫描都可能发现 settled；settle_and_decide 幂等 */
        if (is_settled(u))
            settle_and_decide(u, out);
        break;
    case KEEL_EV_CLEANUP_FAILED:
        /* 已经 FAILED，清理失败只落 clear_result，不改子阶段、不改 cause */
        u->clear = KEEL_CLEAR_FAILED;
        out->changed = true;
        break;
    case KEEL_EV_RESET:
        if (u->sub != KEEL_SETTLED || !is_settled(u)) {
            out->reset_rejected = true;
            break;
        }
        u->st = KEEL_STOPPED;
        u->sub = KEEL_TERMINATING;
        u->cause = KEEL_CAUSE_CLEARED;
        u->cause_locked = true;
        u->clear = KEEL_CLEAR_OK;
        u->phase = KEEL_PHASE_NONE;
        u->notified_gen = 0;
        u->refs = 0; /* 清账：reset 之后不许留下"有人要它跑"的引用 */
        out->changed = true;
        /* reset 之后在同一提交内兑现排队请求，仍走门槛 */
        if (u->pending_start) {
            u->pending_start = false;
            enter_starting(u, KEEL_PHASE_WAIT_DEPS);
            out->start_now = true;
        }
        break;
    case KEEL_EV_DEPS_FAILED:
    case KEEL_EV_PROC_EXIT_OK:
    case KEEL_EV_PROC_EXIT_FAIL:
    case KEEL_EV_PROC_EXIT_SIG:
    default:
        break;
    }
}

/* ---------- 对外入口 ---------- */

keel_outcome keel_dispatch(keel_unit *u, keel_input in)
{
    keel_outcome out = { 0 };

    /* 代际校验：旧一轮的迟到事件整条丢弃（不是部分吸收） */
    if (in.gen != 0 && in.gen != u->attempt_gen) {
        out.stale = true;
        return out;
    }

    switch (u->st) {
    case KEEL_STOPPED: do_stopped(u, in, &out); break;
    case KEEL_STARTING: do_starting(u, in, &out); break;
    case KEEL_RUNNING: do_running(u, in, &out); break;
    case KEEL_STOPPING: do_stopping(u, in, &out); break;
    case KEEL_FAILED: do_failed(u, in, &out); break;
    }
    return out;
}

int keel_check_code(const keel_unit *u)
{
    switch (u->st) {
    case KEEL_RUNNING: return 0;
    case KEEL_STARTING:
    case KEEL_STOPPING: return 1;
    case KEEL_STOPPED: return 2;
    case KEEL_FAILED: return is_settled(u) ? 3 : 5;
    }
    return 4;
}
