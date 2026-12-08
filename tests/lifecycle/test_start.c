/* test_start.c */
#include "harness.h"
#include "scenarios.h"

/* 1. STARTING + stop 被拒 + 启动失败：cause 是失败事件、不发通知、无 pending_start */
void t_starting_stop_declined_then_exec_fail(void)
{
    keel_unit u; keel_unit_init(&u);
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
void t_starting_stop_accepted_with_proc(void)
{
    keel_unit u; keel_unit_init(&u);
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
void t_starting_stop_accepted_no_proc(void)
{
    keel_unit u; keel_unit_init(&u);
    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.clear == KEEL_CLEAR_OK);
    CHECK(keel_check_code(&u) == 2);
}

/* 14. 启动超时：无进程 -> SETTLED；有进程 -> TERMINATING */
void t_start_timeout_both(void)
{
    keel_unit a; keel_unit_init(&a);
    step(&a, ev(KEEL_EV_START_REQ));
    step(&a, ev(KEEL_EV_START_TIMEOUT));
    CHECK(a.st == KEEL_FAILED);
    CHECK(a.sub == KEEL_SETTLED);
    CHECK(a.cause == KEEL_CAUSE_START_TIMEOUT);

    keel_unit b; keel_unit_init(&b);
    step(&b, ev(KEEL_EV_START_REQ));
    step(&b, ev(KEEL_EV_PROC_CREATED));
    step(&b, ev(KEEL_EV_START_TIMEOUT));
    CHECK(b.st == KEEL_FAILED);
    CHECK(b.sub == KEEL_TERMINATING);
    CHECK(keel_check_code(&b) == 5);
}
