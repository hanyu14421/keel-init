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

/* covers: STOPPED+START_REQ, STOPPING+START_REQ */
void t_new_round_clears_stop_override(void)
{
    /* 停着的单元记下"已受理的停止事实"，再启动必须清掉它 */
    keel_unit a = fresh();
    step(&a, ev(KEEL_EV_STOP_REQ));
    CHECK(a.stop_override);
    step(&a, ev(KEEL_EV_START_REQ));
    CHECK(a.st == KEEL_STARTING);
    CHECK(!a.stop_override);       /* open_round 复位：上一轮的停止意图不约束新一轮 */
    CHECK(keel_check_invariants(&a) == 0);

    /* STOPPING 里排队，落点兑现时同样要清 */
    keel_unit b = fresh();
    step(&b, ev(KEEL_EV_START_REQ));
    step(&b, ev(KEEL_EV_PROC_CREATED));
    step(&b, ev(KEEL_EV_READY));
    step(&b, ev(KEEL_EV_STOP_REQ));
    CHECK(b.stop_override);
    step(&b, ev(KEEL_EV_START_REQ));    /* 只排队 */
    step(&b, ev(KEEL_EV_PROCS_GONE));   /* 清理完毕 → 兑现，开新一轮 */
    CHECK(b.st == KEEL_STARTING);
    CHECK(!b.stop_override);
    CHECK(keel_check_invariants(&b) == 0);
}

/* covers: STARTING+DEPS_FAILED, STOPPED+DEPS_FAILED */
void t_deps_failed_reference_contract(void)
{
    /* 契约：每次有效 DEPS_FAILED 恰好撤销一份依赖引用（M1 只在 refs==1 时成立） */
    keel_unit a = fresh();
    step(&a, ev(KEEL_EV_START_REQ));    /* 唯一来源是依赖 → refs=1 */
    step(&a, ev(KEEL_EV_DEPS_FAILED));
    CHECK(a.st == KEEL_STOPPED);
    CHECK(a.refs == 0);                 /* 恰好减一，不许减成负数 */

    /* 重复的失效事件落在 STOPPED：R，不再动引用 */
    keel_outcome o = step(&a, ev(KEEL_EV_DEPS_FAILED));
    CHECK(!o.changed);
    CHECK(a.refs == 0);
    CHECK(keel_check_invariants(&a) == 0);

    /* 有进程的一条：撤销引用后进 STOPPING，落点仍是 OK，不是失败 */
    keel_unit b = fresh();
    step(&b, ev(KEEL_EV_START_REQ));
    step(&b, ev(KEEL_EV_PROC_CREATED));
    step(&b, ev(KEEL_EV_DEPS_FAILED));
    CHECK(b.st == KEEL_STOPPING);
    CHECK(b.refs == 0);
    step(&b, ev(KEEL_EV_PROCS_GONE));
    CHECK(b.st == KEEL_STOPPED);
    CHECK(b.clear == KEEL_CLEAR_OK);
    CHECK(keel_check_invariants(&b) == 0);
}
