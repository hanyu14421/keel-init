/* test_stop.c */
#include "harness.h"
#include "scenarios.h"

/* 4. 正常生命周期：RUNNING -> STOPPING 发 PLANNED_STOP -> STOPPED */
/* covers: RUNNING+STOP_REQ, STOPPING+STOP_REQ, STOPPING+DEPS_FAILED, STOPPING+PROCS_GONE */
void t_normal_stop(void)
{
    keel_unit u = fresh();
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
/* covers: STOPPING+PROC_EXIT_SIG, STOPPING+PROCS_GONE */
void t_stopping_exception_keeps_cause(void)
{
    keel_unit u = fresh();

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
/* covers: STOPPING+CLEANUP_FAILED */
void t_stop_failed(void)
{
    keel_unit u = fresh();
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
/* covers: STOPPING+CLEANUP_TIMEOUT, STOPPING+SCAN */
void t_stopping_timeout_scan(void)
{
    keel_unit u = fresh();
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
/* covers: STOPPING+PROC_EXIT_FAIL, STOPPING+PROC_EXIT_SIG */
void t_stopping_exit_evidence(void)
{
    keel_unit a = fresh();
    step(&a, ev(KEEL_EV_START_REQ));
    step(&a, ev(KEEL_EV_PROC_CREATED));
    step(&a, ev(KEEL_EV_READY));
    step(&a, ev(KEEL_EV_STOP_REQ));
    step(&a, evp(KEEL_EV_PROC_EXIT_FAIL, 3));
    CHECK(a.has_exit_status);
    CHECK(a.exit_status == (3 << 8));

    keel_unit b = fresh();
    step(&b, ev(KEEL_EV_START_REQ));
    step(&b, ev(KEEL_EV_PROC_CREATED));
    step(&b, ev(KEEL_EV_READY));
    step(&b, ev(KEEL_EV_STOP_REQ));
    step(&b, evp(KEEL_EV_PROC_EXIT_SIG, 9));
    CHECK(b.has_exit_status);
    CHECK(b.exit_status == 9);
    CHECK(b.cause == KEEL_CAUSE_USER_STOP); /* 证据改了，cause 没改 */
}

/* covers: STOPPED+STOP_REQ */
void t_stopped_stop_req_no_transition(void)
{
    keel_unit u = fresh();
    keel_outcome o = step(&u, ev(KEEL_EV_STOP_REQ));

    CHECK(u.st == KEEL_STOPPED);      /* 已经停着，没有转换 */
    CHECK(u.refs == 0);               /* 没有引用可减，不许减成负数 */
    CHECK(u.stop_override);           /* 只记"已受理的停止事实" */
    CHECK(o.changed);
    CHECK(!o.stop_rejected);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STOPPED+RESET */
void t_stopped_reset_rejected(void)
{
    keel_unit u = fresh();
    keel_outcome o = step(&u, ev(KEEL_EV_RESET));

    CHECK(o.reset_rejected);          /* 矩阵：STOPPED + RESET = R */
    CHECK(!o.changed);
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.cause == KEEL_CAUSE_NONE);/* 拒绝不改账 */
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STOPPED+PROCS_GONE, STOPPED+SCAN */
void t_stopped_resource_events_idempotent(void)
{
    keel_unit u = fresh();
    unsigned g = u.attempt_gen;

    keel_outcome o1 = step(&u, ev(KEEL_EV_PROCS_GONE));
    keel_outcome o2 = step(&u, ev(KEEL_EV_SCAN));

    CHECK(!o1.changed);
    CHECK(!o2.changed);
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.attempt_gen == g);        /* 收资源事实不开新轮 */
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STOPPING+PROC_EXIT_OK */
void t_stopping_exit_ok_intermediate(void)
{
    keel_unit u = fresh();

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_STOP_REQ));
    step(&u, evp(KEEL_EV_PROC_EXIT_OK, 0));

    /* 注 C：清理阶段的退出只是中间事实，落点仍等 PROCS_GONE */
    CHECK(u.st == KEEL_STOPPING);
    CHECK(u.has_exit_status);
    CHECK(u.exit_status == 0);
    CHECK(!u.proc_exists);
    CHECK(keel_check_invariants(&u) == 0);

    step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.clear == KEEL_CLEAR_OK);
}

/* covers: STOPPING+START_REQ */
void t_stopping_start_req_queue(void)
{
    keel_unit u = fresh();
    unsigned g;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_STOP_REQ));
    g = u.attempt_gen;

    /* 注 L：只入账 + 置 pending_start，不改本轮清理目标 */
    keel_outcome o = step(&u, ev(KEEL_EV_START_REQ));
    CHECK(u.pending_start);
    CHECK(u.refs == 1);
    CHECK(u.st == KEEL_STOPPING);
    CHECK(!o.start_now);
    CHECK(u.attempt_gen == g);

    /* 停干净之后才兑现排队请求，且只开一轮 */
    keel_outcome p = step(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(p.start_now);
    CHECK(u.st == KEEL_STARTING);
    CHECK(u.sub == KEEL_TERMINATING);
    CHECK(!u.pending_start);
    CHECK(u.refs == 1);               /* 引用已在到达时入账，不重复增加 */
    CHECK(u.attempt_gen == g + 1);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STOPPED+START_REQ */
void t_stopped_start_req_opens_round(void)
{
    keel_unit u = fresh();
    keel_outcome o = step(&u, ev(KEEL_EV_START_REQ));

    CHECK(u.st == KEEL_STARTING);
    CHECK(u.phase == KEEL_PHASE_WAIT_DEPS);
    CHECK(u.attempt_gen == 1);        /* 开轮：attempt_gen++ */
    CHECK(u.refs == 1);
    CHECK(o.start_now);
    CHECK(keel_check_invariants(&u) == 0);
}

/* covers: STOPPED+DEPS_FAILED, STOPPED+EXEC_FAILED, STOPPED+READY, STOPPED+PROC_EXIT_OK, STOPPED+PROC_EXIT_FAIL, STOPPED+START_TIMEOUT */
void t_stopped_illegal_events_noop(void)
{
    keel_unit u = fresh();
    unsigned g = u.attempt_gen;
    keel_event evs[] = { KEEL_EV_DEPS_FAILED, KEEL_EV_EXEC_FAILED, KEEL_EV_READY,
                         KEEL_EV_PROC_EXIT_OK, KEEL_EV_PROC_EXIT_FAIL,
                         KEEL_EV_START_TIMEOUT };
    unsigned i;

    /* 矩阵：停着的单元收到这些事件一律 R，不改状态、不改账、不记 cause */
    for (i = 0; i < sizeof(evs) / sizeof(evs[0]); i++) {
        keel_outcome o = step(&u, ev(evs[i]));
        CHECK(!o.changed);
        CHECK(u.st == KEEL_STOPPED);
        CHECK(u.cause == KEEL_CAUSE_NONE);
        CHECK(u.attempt_gen == g);
        CHECK(!u.proc_exists);
        CHECK(keel_check_invariants(&u) == 0);
    }
}

/* covers: STOPPING+EXEC_FAILED, STOPPING+READY, STOPPING+RESET, STOPPING+START_TIMEOUT */
void t_stopping_illegal_events_noop(void)
{
    keel_unit u = fresh();

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_STOP_REQ));

    keel_outcome a = step(&u, ev(KEEL_EV_EXEC_FAILED));
    CHECK(!a.changed);
    CHECK(u.st == KEEL_STOPPING);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);   /* 非法时机不得改写 cause */

    keel_outcome b = step(&u, ev(KEEL_EV_READY));
    CHECK(!b.changed);
    CHECK(u.st == KEEL_STOPPING);

    keel_outcome d = step(&u, ev(KEEL_EV_START_TIMEOUT));
    CHECK(!d.changed);                        /* 矩阵：STOPPING + START_TIMEOUT = R */
    CHECK(u.st == KEEL_STOPPING);

    keel_outcome c = step(&u, ev(KEEL_EV_RESET));
    CHECK(c.reset_rejected);                  /* 矩阵：STOPPING + RESET = R */
    CHECK(!c.changed);
    CHECK(u.st == KEEL_STOPPING);
    CHECK(keel_check_invariants(&u) == 0);
}
