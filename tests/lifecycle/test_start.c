/* test_start.c */
#include "harness.h"
#include "scenarios.h"

/* 1. STARTING + stop 被拒 + 启动失败：cause 是失败事件、不发通知、无 pending_start */
/* covers: STARTING+STOP_REQ, STARTING+EXEC_FAILED */
void t_starting_stop_declined_then_exec_fail(void)
{
    keel_unit u = fresh();
    keel_outcome o;

    (void)step(&u, ev(KEEL_EV_START_REQ)); /* refs 0 -> 1：这里不关心返回值 */
    CHECK(u.st == KEEL_STARTING);
    CHECK(u.attempt_gen == 1);
    (void)step(&u, ev(KEEL_EV_START_REQ)); /* refs -> 2，别的引用还在 */
    CHECK(u.refs == 2);

    o = step(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(o.stop_rejected);
    CHECK(u.st == KEEL_STARTING);
    CHECK(!u.stop_override);          /* 被拒的请求不算"已受理" */
    CHECK(u.refs == 2);

    o = step(&u, ev(KEEL_EV_EXEC_FAILED));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_EXEC_FAILED); /* 不是 USER_STOP */
    CHECK(o.notify == KEEL_NOTIFY_NONE);      /* 从未 RUNNING，不通知 */
    CHECK(!u.pending_start);
    CHECK(u.clear == KEEL_CLEAR_OK);
    CHECK(keel_check_code(&u) == 3);
}

/* 2. STARTING + stop 被受理、进程已创建 -> FAILED(USER_STOP, TERMINATING) */
/* covers: STARTING+STOP_REQ */
void t_starting_stop_accepted_with_proc(void)
{
    keel_unit u = fresh();
    keel_outcome o;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    CHECK(u.proc_exists);
    CHECK(u.attempt_gen == 1); /* 建进程不再递增 */

    o = step(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(!o.stop_rejected);
    CHECK(u.stop_override);
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.sub == KEEL_TERMINATING);
    CHECK(o.notify == KEEL_NOTIFY_NONE);
    CHECK(keel_check_code(&u) == 5);

    /* 收尸完成才算 settled；注意 stop_override 不改落点 */
    step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.st == KEEL_FAILED);
}

/* 3. STARTING + stop 被受理、进程尚未创建 -> STOPPED(USER_STOP) */
/* covers: STARTING+STOP_REQ */
void t_starting_stop_accepted_no_proc(void)
{
    keel_unit u = fresh();
    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.clear == KEEL_CLEAR_OK);
    CHECK(keel_check_code(&u) == 2);
}

/* 14. 启动超时：无进程 -> SETTLED；有进程 -> TERMINATING */
/* covers: STARTING+START_TIMEOUT */
void t_start_timeout_both(void)
{
    keel_unit a = fresh();
    step(&a, ev(KEEL_EV_START_REQ));
    step(&a, ev(KEEL_EV_START_TIMEOUT));
    CHECK(a.st == KEEL_FAILED);
    CHECK(a.sub == KEEL_SETTLED);
    CHECK(a.cause == KEEL_CAUSE_START_TIMEOUT);

    keel_unit b = fresh();
    step(&b, ev(KEEL_EV_START_REQ));
    step(&b, ev(KEEL_EV_PROC_CREATED));
    step(&b, ev(KEEL_EV_START_TIMEOUT));
    CHECK(b.st == KEEL_FAILED);
    CHECK(b.sub == KEEL_TERMINATING);
    CHECK(keel_check_code(&b) == 5);
}

/* covers: STARTING+START_REQ */
void t_starting_duplicate_start_req(void)
{
    keel_unit u = fresh();
    unsigned g;

    step(&u, ev(KEEL_EV_START_REQ));
    g = u.attempt_gen;
    keel_outcome o = step(&u, ev(KEEL_EV_START_REQ));

    CHECK(u.st == KEEL_STARTING);          /* 幂等：不开新轮 */
    CHECK(u.phase == KEEL_PHASE_WAIT_DEPS);
    CHECK(u.refs == 2);                    /* 只加引用 */
    CHECK(u.attempt_gen == g);
    CHECK(!o.start_now);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STARTING+READY, RUNNING+READY */
void t_running_duplicate_ready(void)
{
    keel_unit u = fresh();
    unsigned g;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    (void)step(&u, ev(KEEL_EV_READY));     /* STARTING + READY → RUNNING */
    g = u.attempt_gen;

    keel_outcome o = step(&u, ev(KEEL_EV_READY)); /* RUNNING + READY → 无转换 */
    CHECK(u.st == KEEL_RUNNING);
    CHECK(u.satisfied);
    CHECK(!o.changed);
    CHECK(o.notify == KEEL_NOTIFY_NONE);
    CHECK(u.notified_gen == 0);            /* 幂等：不发第二次 */
    CHECK(u.attempt_gen == g);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STARTING+PROC_EXIT_FAIL */
void t_starting_exit_fail_no_restart(void)
{
    keel_unit u = fresh();
    u.restart_allowed = true;
    u.budget_ok = true;                    /* 预算充足也不许重试（裁定：禁止启动失败自动重启） */

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    (void)step(&u, evp(KEEL_EV_PROC_EXIT_FAIL, 3));

    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_TERMINATING);      /* 注 A：先进 FAILED 收尾 */
    CHECK(u.cause == KEEL_CAUSE_EXIT_FAILURE);
    CHECK(u.exit_status == (3 << 8));

    step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_EXIT_FAILURE); /* 不改写成 RESTART_EXHAUSTED */
    CHECK(u.phase == KEEL_PHASE_NONE);          /* 不进 WAIT_RESTART */
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STARTING+PROC_EXIT_SIG */
void t_starting_exit_sig_no_restart(void)
{
    keel_unit u = fresh();
    u.restart_allowed = true;
    u.budget_ok = true;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, evp(KEEL_EV_PROC_EXIT_SIG, 9));

    CHECK(u.st == KEEL_FAILED);
    CHECK(u.cause == KEEL_CAUSE_SIGNAL);
    CHECK(u.exit_status == 9);             /* 信号号在低 7 位 */

    step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_SIGNAL);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STARTING+START_TIMEOUT */
void t_starting_start_timeout_with_proc(void)
{
    keel_unit u = fresh();

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_START_TIMEOUT));

    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_TERMINATING);      /* 有进程 → 不能直接 SETTLED */
    CHECK(u.cause == KEEL_CAUSE_START_TIMEOUT);

    step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_START_TIMEOUT);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STARTING+PROCS_GONE, STARTING+RESET */
void t_starting_illegal_events_noop(void)
{
    keel_unit u = fresh();

    step(&u, ev(KEEL_EV_START_REQ));
    unsigned g = u.attempt_gen;

    keel_outcome a = step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(!a.changed);
    CHECK(u.st == KEEL_STARTING);
    CHECK(u.attempt_gen == g);

    keel_outcome b = step(&u, ev(KEEL_EV_RESET));
    CHECK(b.reset_rejected);                  /* 矩阵：STARTING + RESET = R */
    CHECK(!b.changed);
    CHECK(u.st == KEEL_STARTING);
    CHECK(keel_check_invariants(&u) == 0);
}
