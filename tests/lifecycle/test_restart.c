/* test_restart.c */
#include "harness.h"
#include "scenarios.h"

/* 13. 启动失败后不自动重启，即便重启策略与预算都允许 */
/* covers: STARTING+START_TIMEOUT */
void t_no_auto_restart_after_start_failure(void)
{
    keel_unit u = fresh();
    u.restart_allowed = true;
    u.budget_ok = true;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_EXEC_FAILED));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_EXEC_FAILED);
}

/* 16. FAILED(SETTLED) + START_REQ：立刻开门（P0） */
/* covers: F(settled)+START_REQ */
void t_failed_settled_start(void)
{
    keel_unit u = fresh();
    keel_outcome o;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_PROC_EXIT_FAIL));
    step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.sub == KEEL_SETTLED);

    unsigned gen_before = u.attempt_gen;
    o = step(&u, ev(KEEL_EV_START_REQ));
    CHECK(o.start_now);
    CHECK(u.st == KEEL_STARTING);
    CHECK(u.attempt_gen == gen_before + 1);
    CHECK(!u.pending_start);
}

/* 44. FAILED + RESTART_REQ：只有 SETTLED 才开门；开门进 WAIT_RESTART，且引用不涨 */
/* covers: F(settled)+RESTART_REQ */
void t_failed_restart_req(void)
{
    keel_unit u = fresh();
    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_PROC_EXIT_FAIL));

    /* 进程还在、本轮没结算：重启请求不得开门，也不许改写成排队请求 */
    unsigned refs_before = u.refs;
    keel_outcome o = step(&u, ev(KEEL_EV_RESTART_REQ));
    CHECK(!o.start_now);
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_TERMINATING);
    CHECK(!u.pending_start);
    CHECK(u.refs == refs_before); /* 自动重启不是新的激活：引用不许涨 */

    step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.sub == KEEL_SETTLED);
    unsigned gen_before = u.attempt_gen;
    o = step(&u, ev(KEEL_EV_RESTART_REQ));
    CHECK(o.start_now);
    CHECK(u.st == KEEL_STARTING);
    CHECK(u.phase == KEEL_PHASE_WAIT_RESTART);
    CHECK(u.attempt_gen == gen_before + 1);
    CHECK(u.refs == refs_before);
}
