/* test_events.c */
#include "harness.h"
#include "scenarios.h"

/* 10. 旧代际迟到事件：整条丢弃 */
/* covers: none */
void t_stale_generation(void)
{
    keel_unit u = fresh();
    keel_outcome o;

    step(&u, ev(KEEL_EV_START_REQ));
    CHECK(u.attempt_gen == 1);
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));

    o = step(&u, evg(KEEL_EV_PROC_EXIT_FAIL, 0)); /* 无代际的内部事件仍受理 */
    CHECK(!o.stale);

    /* 造一个新代际，再送旧代际事件 */
    keel_unit v = fresh();
    step(&v, ev(KEEL_EV_START_REQ));
    step(&v, ev(KEEL_EV_START_REQ));
    step(&v, ev(KEEL_EV_STOP_REQ));
    o = step(&v, evg(KEEL_EV_PROCS_GONE, v.attempt_gen + 1));
    CHECK(o.stale);
    CHECK(!o.changed);
}

/* 11. pending_start 只排队，不授权；兑现与 reset 过同一道门 */
/* covers: F(term)+START_REQ, F(term)+SCAN, F(term)+PROCS_GONE */
void t_pending_start_gate(void)
{
    keel_unit u = fresh();
    keel_outcome o;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_PROC_EXIT_FAIL));
    CHECK(u.sub == KEEL_TERMINATING);

    o = step(&u, ev(KEEL_EV_START_REQ)); /* 清理期间排队 */
    CHECK(u.pending_start);
    CHECK(u.st == KEEL_FAILED);      /* 不改本轮目标 */
    CHECK(u.sub == KEEL_TERMINATING);/* 也不提前推进子阶段 */
    CHECK(!o.start_now);
    unsigned gen_before = u.attempt_gen;

    o = step(&u, ev(KEEL_EV_SCAN)); /* 未 settled：不兑现 */
    CHECK(!o.start_now);
    CHECK(u.pending_start);

    o = step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(o.decided_now);            /* 门槛过了：本轮 SETTLED 且完成决算 */
    CHECK(o.start_now);              /* 同一提交内直接兑现 */
    CHECK(u.st == KEEL_STARTING);
    CHECK(u.sub == KEEL_TERMINATING);/* 兑现瞬间已经是新一轮，子阶段必须复位 */
    CHECK(u.attempt_gen == gen_before + 1);
    CHECK(!u.pending_start);
}
