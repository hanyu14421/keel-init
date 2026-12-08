/* test_failure.c */
#include "harness.h"
#include "scenarios.h"

/* 5. 自身失败：RUNNING 进程非 0 退出 -> FAILED(TERM, SELF_FAILURE) -> SETTLED */
void t_self_failure(void)
{
    keel_unit u; keel_unit_init(&u);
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
void t_dependency_lost_timeout(void)
{
    keel_unit u; keel_unit_init(&u);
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
void t_settle_twice(void)
{
    keel_unit u; keel_unit_init(&u);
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
void t_settled_predicate(void)
{
    keel_unit u; keel_unit_init(&u);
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
void t_decide_binds_generation(void)
{
    keel_unit u; keel_unit_init(&u);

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
