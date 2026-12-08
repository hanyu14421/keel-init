/* test_stop.c */
#include "harness.h"
#include "scenarios.h"

/* 4. 正常生命周期：RUNNING -> STOPPING 发 PLANNED_STOP -> STOPPED */
void t_normal_stop(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    (void)step(&u, ev(KEEL_EV_READY));
    CHECK(u.st == KEEL_RUNNING);
    CHECK(u.satisfied);
    CHECK(keel_check_code(&u) == 0);

    o = step(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(u.st == KEEL_STOPPING);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(o.notify == KEEL_NOTIFY_PLANNED_STOP); /* 翻转那一刻就发 */

    /* 清理期间的重复事件不得重发通知 */
    o = step(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(o.notify == KEEL_NOTIFY_NONE);
    o = step(&u, ev(KEEL_EV_DEPS_FAILED));
    CHECK(o.notify == KEEL_NOTIFY_NONE);

    o = step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.clear == KEEL_CLEAR_OK);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP); /* cause 仍是离开时的那个 */
    CHECK(o.notify == KEEL_NOTIFY_NONE);
}

/* 7. STOPPING 期间自身异常：cause 不变，只写退出证据 */
void t_stopping_exception_keeps_cause(void)
{
    keel_unit u; keel_unit_init(&u);

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);

    step(&u, ev(KEEL_EV_PROC_EXIT_SIG));
    CHECK(u.cause == KEEL_CAUSE_USER_STOP); /* 不改写 */
    CHECK(u.st == KEEL_STOPPING);           /* 也不转 FAILED */
    CHECK(u.has_exit_status);

    step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
}

/* 8. 清理明确失败：STOPPING -> FAILED(clear=FAILED, TERMINATING)，cause 不变 */
void t_stop_failed(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    (void)step(&u, ev(KEEL_EV_STOP_REQ));

    o = step(&u, ev(KEEL_EV_CLEANUP_FAILED));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_TERMINATING);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.clear == KEEL_CLEAR_FAILED);
    CHECK(o.notify == KEEL_NOTIFY_NONE);
    CHECK(keel_check_code(&u) == 5);
}

/* 17. STOPPING + 超时 + 扫描发现干净：必须与 PROCS_GONE 同落点（P1） */
void t_stopping_timeout_scan(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_STOP_REQ));
    step(&u, ev(KEEL_EV_CLEANUP_TIMEOUT));
    CHECK(u.stop_timed_out);

    /* 资源事实由扫描看到：进程没了、组空了、无在途动作 */
    u.proc_exists = false;
    u.group_empty = true;
    u.action_inflight = false;
    o = step(&u, ev(KEEL_EV_SCAN));
    CHECK(o.changed);
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.clear == KEEL_CLEAR_TIMEOUT);
}

/* 18. STOPPING 期间非零/信号退出：退出证据必须落全（P1） */
void t_stopping_exit_evidence(void)
{
    keel_unit a; keel_unit_init(&a);
    step(&a, ev(KEEL_EV_START_REQ));
    step(&a, ev(KEEL_EV_PROC_CREATED));
    step(&a, ev(KEEL_EV_READY));
    step(&a, ev(KEEL_EV_STOP_REQ));
    step(&a, evp(KEEL_EV_PROC_EXIT_FAIL, 3));
    CHECK(a.has_exit_status);
    CHECK(a.exit_status == (3 << 8));

    keel_unit b; keel_unit_init(&b);
    step(&b, ev(KEEL_EV_START_REQ));
    step(&b, ev(KEEL_EV_PROC_CREATED));
    step(&b, ev(KEEL_EV_READY));
    step(&b, ev(KEEL_EV_STOP_REQ));
    step(&b, evp(KEEL_EV_PROC_EXIT_SIG, 9));
    CHECK(b.has_exit_status);
    CHECK(b.exit_status == 9);
    CHECK(b.cause == KEEL_CAUSE_USER_STOP); /* 证据改了，cause 没改 */
}
