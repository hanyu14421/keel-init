/* test_failure.c */
#include "harness.h"
#include "scenarios.h"

/* 5. 自身失败：RUNNING 进程非 0 退出 -> FAILED(TERM, SELF_FAILURE) -> SETTLED */
/* covers: RUNNING+PROC_EXIT_FAIL, F(term)+SCAN, F(term)+PROCS_GONE */
void t_self_failure(void)
{
    keel_unit u = fresh();
    keel_outcome o;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));

    o = step(&u, ev(KEEL_EV_PROC_EXIT_FAIL));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_TERMINATING); /* 不清 STOPPING，直接进 FAILED */
    CHECK(u.cause == KEEL_CAUSE_EXIT_FAILURE);
    CHECK(o.notify == KEEL_NOTIFY_SELF_FAILURE);
    CHECK(keel_check_code(&u) == 5);

    o = step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(o.decided_now);
    CHECK(keel_check_code(&u) == 3);
}

/* 6. 依赖失效：先 STOPPING，清理超时落 FAILED(cause 不变、clear=TIMEOUT) */
/* covers: RUNNING+DEPS_FAILED, STOPPING+CLEANUP_TIMEOUT, STOPPING+SCAN */
void t_dependency_lost_timeout(void)
{
    keel_unit u = fresh();
    keel_outcome o;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));

    o = step(&u, ev(KEEL_EV_DEPS_FAILED));
    CHECK(u.st == KEEL_STOPPING);
    CHECK(u.cause == KEEL_CAUSE_DEPENDENCY_LOST);
    CHECK(o.notify == KEEL_NOTIFY_DEPENDENCY_LOST);

    (void)step(&u, ev(KEEL_EV_CLEANUP_TIMEOUT)); /* 只记事实，返回值无意义 */
    CHECK(u.stop_timed_out);
    CHECK(u.st == KEEL_STOPPING);

    o = step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_DEPENDENCY_LOST);
    CHECK(u.clear == KEEL_CLEAR_TIMEOUT);
    CHECK(o.notify == KEEL_NOTIFY_NONE); /* 超时不构成第二次通知 */
}

/* 9. 收敛只一次：回调与扫描都发现 settled */
/* covers: F(term)+SCAN, F(term)+PROCS_GONE */
void t_settle_twice(void)
{
    keel_unit u = fresh();
    keel_outcome o1, o2, o3;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_PROC_EXIT_FAIL));
    CHECK(u.sub == KEEL_TERMINATING);

    u.proc_exists = false;
    u.group_empty = true;
    u.action_inflight = false;

    o1 = step(&u, ev(KEEL_EV_PROCS_GONE)); /* 回调先到 */
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(o1.decided_now);

    o2 = step(&u, ev(KEEL_EV_SCAN)); /* 扫描后到 */
    CHECK(!o2.decided_now);
    CHECK(!o2.changed);
    CHECK(o2.notify == KEEL_NOTIFY_NONE);

    o3 = step(&u, ev(KEEL_EV_SCAN));
    CHECK(!o3.decided_now);
}

/* 15. is_settled() 的反例：进程 0、cgroup 0、但异步动作还在跑 */
/* covers: none */
void t_settled_predicate(void)
{
    keel_unit u = fresh();
    u.proc_exists = false;
    u.group_empty = true;
    u.action_inflight = false;
    u.delayed = false;
    CHECK(is_settled(&u));

    u.action_inflight = true;
    CHECK(!is_settled(&u));
    u.action_inflight = false;
    u.delayed = true;
    CHECK(!is_settled(&u));
    u.delayed = false;
    u.group_empty = false;
    CHECK(!is_settled(&u));
    u.group_empty = true;
    u.proc_exists = true;
    CHECK(!is_settled(&u));
}

/* 19. 决算标志必须绑定 attempt_gen（P1） */
/* covers: F(term)+PROCS_GONE */
void t_decide_binds_generation(void)
{
    keel_unit u = fresh();

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_PROC_EXIT_FAIL));
    step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.decided_at_gen == u.attempt_gen);
    unsigned settled_gen = u.attempt_gen;

    step(&u, ev(KEEL_EV_START_REQ)); /* 开门，新一轮 */
    CHECK(u.attempt_gen == settled_gen + 1);
    CHECK(u.decided_at_gen != u.attempt_gen); /* 旧代际的决算不能覆盖新一轮 */
}

/* covers: RUNNING+EXEC_FAILED */
void t_running_exec_failed_ignored(void)
{
    keel_unit u = fresh();

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    CHECK(u.satisfied);

    /* 矩阵：RUNNING + EXEC_FAILED = R，非法时机不得改写任何字段 */
    keel_outcome o = step(&u, ev(KEEL_EV_EXEC_FAILED));
    CHECK(!o.changed);
    CHECK(u.st == KEEL_RUNNING);
    CHECK(u.satisfied);
    CHECK(u.cause == KEEL_CAUSE_NONE);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: RUNNING+SCAN */
void t_running_scan_noop(void)
{
    keel_unit u = fresh();

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    unsigned g = u.attempt_gen;

    keel_outcome o = step(&u, ev(KEEL_EV_SCAN));
    CHECK(!o.changed);
    CHECK(u.st == KEEL_RUNNING);
    CHECK(u.attempt_gen == g);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: F(settled)+SCAN, F(settled)+PROCS_GONE */
void t_failed_settled_scan_idempotent(void)
{
    keel_unit u = fresh();

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_EXEC_FAILED));     /* 无进程 → 直接 F(SETTLED) */
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.decided_at_gen == u.attempt_gen);

    keel_outcome o1 = step(&u, ev(KEEL_EV_SCAN));
    keel_outcome o2 = step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(!o1.decided_now);                /* 决算只做一次 */
    CHECK(!o2.decided_now);
    CHECK(!o1.changed);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: F(settled)+START_REQ, STARTING+START_REQ */
void t_failed_settled_multi_start(void)
{
    keel_unit u = fresh();
    unsigned g;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_EXEC_FAILED));
    g = u.attempt_gen;

    /* 第一条兑现，开新一轮；第二条只加引用（注 D） */
    keel_outcome a = step(&u, ev(KEEL_EV_START_REQ));
    CHECK(a.start_now);
    CHECK(u.st == KEEL_STARTING);
    CHECK(u.attempt_gen == g + 1);

    keel_outcome b = step(&u, ev(KEEL_EV_START_REQ));
    CHECK(!b.start_now);
    CHECK(u.refs == 3); /* 第一轮的引用没人释放，三条都还记着账 */
    CHECK(u.attempt_gen == g + 1);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: RUNNING+START_REQ, RUNNING+START_TIMEOUT, RUNNING+RESET, RUNNING+PROCS_GONE */
void t_running_illegal_events_noop(void)
{
    keel_unit u = fresh();

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    unsigned g = u.attempt_gen;

    /* 幂等：只加引用，不转换、不开新轮 */
    keel_outcome a = step(&u, ev(KEEL_EV_START_REQ));
    CHECK(!a.start_now);
    CHECK(u.st == KEEL_RUNNING);
    CHECK(u.refs == 2);
    CHECK(u.attempt_gen == g);

    keel_outcome b = step(&u, ev(KEEL_EV_START_TIMEOUT));
    CHECK(!b.changed);                        /* 矩阵：RUNNING + START_TIMEOUT = R */
    CHECK(u.st == KEEL_RUNNING);

    keel_outcome p = step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(!p.changed);                        /* 矩阵：RUNNING + PROCS_GONE = R */

    keel_outcome c = step(&u, ev(KEEL_EV_RESET));
    CHECK(c.reset_rejected);
    CHECK(!c.changed);
    CHECK(u.st == KEEL_RUNNING);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: F(term)+STOP_REQ, F(term)+PROC_EXIT_OK, F(term)+PROC_EXIT_FAIL, F(term)+READY, F(term)+EXEC_FAILED, F(term)+DEPS_FAILED, F(term)+START_TIMEOUT, F(settled)+STOP_REQ, F(settled)+PROC_EXIT_OK, F(settled)+PROC_EXIT_FAIL, F(settled)+READY, F(settled)+EXEC_FAILED, F(settled)+DEPS_FAILED, F(settled)+START_TIMEOUT */
void t_failed_illegal_events_noop(void)
{
    keel_unit u = fresh();
    keel_event evs[] = { KEEL_EV_PROC_EXIT_OK, KEEL_EV_PROC_EXIT_FAIL, KEEL_EV_READY,
                         KEEL_EV_EXEC_FAILED, KEEL_EV_DEPS_FAILED,
                         KEEL_EV_START_TIMEOUT };
    unsigned i;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_PROC_EXIT_FAIL));     /* → F(term) */
    CHECK(u.sub == KEEL_TERMINATING);

    for (i = 0; i < sizeof(evs) / sizeof(evs[0]); i++) {
        keel_outcome o = step(&u, ev(evs[i]));
        CHECK(!o.changed);
        CHECK(u.st == KEEL_FAILED);
        CHECK(u.cause == KEEL_CAUSE_EXIT_FAILURE); /* 已有的失败定案不被改写 */
        CHECK(keel_check_invariants(&u) == 0);
    }

    /* STOP_REQ 不是 R：引用照减、置 stop_override，但不动本轮清理目标 */
    keel_outcome s = step(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(s.changed);
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_TERMINATING);
    CHECK(!u.pending_start);

    step(&u, ev(KEEL_EV_PROCS_GONE));         /* → F(settled) */
    CHECK(u.sub == KEEL_SETTLED);

    for (i = 0; i < sizeof(evs) / sizeof(evs[0]); i++) {
        keel_outcome o = step(&u, ev(evs[i]));
        CHECK(!o.changed);
        CHECK(u.sub == KEEL_SETTLED);
        CHECK(keel_check_invariants(&u) == 0);
    }

    keel_outcome s2 = step(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(s2.changed);                        /* 引用照减，审计 */
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STARTING+DEPS_FAILED */
void t_starting_deps_failed_two_paths(void)
{
    /* 无进程：取消启动，落 STOPPED(DEPENDENCY_LOST) */
    keel_unit a = fresh();
    step(&a, ev(KEEL_EV_START_REQ));
    step(&a, ev(KEEL_EV_DEPS_FAILED));
    CHECK(a.st == KEEL_STOPPED);
    CHECK(a.cause == KEEL_CAUSE_DEPENDENCY_LOST);
    CHECK(a.clear == KEEL_CLEAR_OK);
    CHECK(keel_check_invariants(&a) == 0);

    /* 有进程：进 STOPPING，落点由 PROCS_GONE 决定 */
    keel_unit b = fresh();
    step(&b, ev(KEEL_EV_START_REQ));
    step(&b, ev(KEEL_EV_PROC_CREATED));
    step(&b, ev(KEEL_EV_DEPS_FAILED));
    CHECK(b.st == KEEL_STOPPING);
    CHECK(b.cause == KEEL_CAUSE_DEPENDENCY_LOST);
    step(&b, ev(KEEL_EV_PROCS_GONE));
    CHECK(b.st == KEEL_STOPPED);           /* 注 N：DEPENDENCY_LOST + 清理 OK 不等于失败 */
    CHECK(b.clear == KEEL_CLEAR_OK);
    CHECK(keel_check_invariants(&b) == 0);
}

/* covers: STARTING+PROC_EXIT_OK, RUNNING+PROC_EXIT_OK */
void t_proc_exit_ok_both_stages(void)
{
    /* STARTING 期正常退出：一律先进 FAILED(TERMINATING)，由它收尾（注 A） */
    keel_unit a = fresh();
    step(&a, ev(KEEL_EV_START_REQ));
    step(&a, ev(KEEL_EV_PROC_CREATED));
    step(&a, evp(KEEL_EV_PROC_EXIT_OK, 0));
    CHECK(a.st == KEEL_FAILED);
    CHECK(a.sub == KEEL_TERMINATING);
    CHECK(a.has_exit_status);
    CHECK(a.exit_status == 0);
    step(&a, ev(KEEL_EV_PROCS_GONE));
    CHECK(a.sub == KEEL_SETTLED);
    CHECK(keel_check_invariants(&a) == 0);

    /* RUNNING 期正常退出：同样先进 FAILED(TERMINATING)，再定案。
     * 注 B 的"非长驻 → STOPPED(EXIT_SUCCESS)"与自动重启接线尚未开始，
     * 这里只断言到已实现的边界：cause 如实是 EXIT_SUCCESS，不改成 RESTART_EXHAUSTED。 */
    keel_unit b = fresh();
    b.restart_allowed = true;
    b.budget_ok = true;
    step(&b, ev(KEEL_EV_START_REQ));
    step(&b, ev(KEEL_EV_PROC_CREATED));
    step(&b, ev(KEEL_EV_READY));
    step(&b, evp(KEEL_EV_PROC_EXIT_OK, 0));
    CHECK(b.st == KEEL_FAILED);
    CHECK(b.cause == KEEL_CAUSE_EXIT_SUCCESS);
    step(&b, ev(KEEL_EV_PROCS_GONE));
    CHECK(b.sub == KEEL_SETTLED);
    CHECK(b.phase == KEEL_PHASE_NONE);     /* 未进 WAIT_RESTART：自动重启尚未接线 */
    CHECK(keel_check_invariants(&b) == 0);
}
