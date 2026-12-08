/* lifecycle_test.c — M1 的确定性事件驱动测试。
 * 不 fork、不 sleep、不依赖时序：每个用例都是"喂一串事件、断言一串字段"。
 */
#include "../src/keel_lifecycle.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);           \
            fails++;                                                         \
        }                                                                    \
    } while (0)

static keel_input ev(keel_event e) { keel_input i = { e, 0, 0 }; return i; }
static keel_input evp(keel_event e, int payload)
{
    keel_input i = { e, 0, payload };
    return i;
}
static keel_input evg(keel_event e, unsigned g)
{
    keel_input i = { e, g, 0 };
    return i;
}

/* 1. STARTING + stop 被拒 + 启动失败：cause 是失败事件、不发通知、无 pending_start */
static void t_starting_stop_declined_then_exec_fail(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    (void)keel_dispatch(&u, ev(KEEL_EV_START_REQ)); /* refs 0 -> 1：这里不关心返回值 */
    CHECK(u.st == KEEL_STARTING);
    CHECK(u.attempt_gen == 1);
    (void)keel_dispatch(&u, ev(KEEL_EV_START_REQ)); /* refs -> 2，别的引用还在 */
    CHECK(u.refs == 2);

    o = keel_dispatch(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(o.stop_rejected);
    CHECK(u.st == KEEL_STARTING);
    CHECK(!u.stop_override);          /* 被拒的请求不算"已受理" */
    CHECK(u.refs == 2);

    o = keel_dispatch(&u, ev(KEEL_EV_EXEC_FAILED));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_EXEC_FAILED); /* 不是 USER_STOP */
    CHECK(o.notify == KEEL_NOTIFY_NONE);      /* 从未 RUNNING，不通知 */
    CHECK(!u.pending_start);
    CHECK(u.clear == KEEL_CLEAR_OK);
    CHECK(keel_check_code(&u) == 3);
}

/* 2. STARTING + stop 被受理、进程已创建 -> FAILED(USER_STOP, TERMINATING) */
static void t_starting_stop_accepted_with_proc(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    CHECK(u.proc_exists);
    CHECK(u.attempt_gen == 1); /* 建进程不再递增 */

    o = keel_dispatch(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(!o.stop_rejected);
    CHECK(u.stop_override);
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.sub == KEEL_TERMINATING);
    CHECK(o.notify == KEEL_NOTIFY_NONE);
    CHECK(keel_check_code(&u) == 5);

    /* 收尸完成才算 settled；注意 stop_override 不改落点 */
    keel_dispatch(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.st == KEEL_FAILED);
}

/* 3. STARTING + stop 被受理、进程尚未创建 -> STOPPED(USER_STOP) */
static void t_starting_stop_accepted_no_proc(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.clear == KEEL_CLEAR_OK);
    CHECK(keel_check_code(&u) == 2);
}

/* 4. 正常生命周期：RUNNING -> STOPPING 发 PLANNED_STOP -> STOPPED */
static void t_normal_stop(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    (void)keel_dispatch(&u, ev(KEEL_EV_READY));
    CHECK(u.st == KEEL_RUNNING);
    CHECK(u.satisfied);
    CHECK(keel_check_code(&u) == 0);

    o = keel_dispatch(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(u.st == KEEL_STOPPING);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(o.notify == KEEL_NOTIFY_PLANNED_STOP); /* 翻转那一刻就发 */

    /* 清理期间的重复事件不得重发通知 */
    o = keel_dispatch(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(o.notify == KEEL_NOTIFY_NONE);
    o = keel_dispatch(&u, ev(KEEL_EV_DEPS_FAILED));
    CHECK(o.notify == KEEL_NOTIFY_NONE);

    o = keel_dispatch(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.clear == KEEL_CLEAR_OK);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP); /* cause 仍是离开时的那个 */
    CHECK(o.notify == KEEL_NOTIFY_NONE);
}

/* 5. 自身失败：RUNNING 进程非 0 退出 -> FAILED(TERM, SELF_FAILURE) -> SETTLED */
static void t_self_failure(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));

    o = keel_dispatch(&u, ev(KEEL_EV_PROC_EXIT_FAIL));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_TERMINATING); /* 不清 STOPPING，直接进 FAILED */
    CHECK(u.cause == KEEL_CAUSE_EXIT_FAILURE);
    CHECK(o.notify == KEEL_NOTIFY_SELF_FAILURE);
    CHECK(keel_check_code(&u) == 5);

    o = keel_dispatch(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(o.decided_now);
    CHECK(keel_check_code(&u) == 3);
}

/* 6. 依赖失效：先 STOPPING，清理超时落 FAILED(cause 不变、clear=TIMEOUT) */
static void t_dependency_lost_timeout(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));

    o = keel_dispatch(&u, ev(KEEL_EV_DEPS_FAILED));
    CHECK(u.st == KEEL_STOPPING);
    CHECK(u.cause == KEEL_CAUSE_DEPENDENCY_LOST);
    CHECK(o.notify == KEEL_NOTIFY_DEPENDENCY_LOST);

    (void)keel_dispatch(&u, ev(KEEL_EV_CLEANUP_TIMEOUT)); /* 只记事实，返回值无意义 */
    CHECK(u.stop_timed_out);
    CHECK(u.st == KEEL_STOPPING);

    o = keel_dispatch(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_DEPENDENCY_LOST);
    CHECK(u.clear == KEEL_CLEAR_TIMEOUT);
    CHECK(o.notify == KEEL_NOTIFY_NONE); /* 超时不构成第二次通知 */
}

/* 7. STOPPING 期间自身异常：cause 不变，只写退出证据 */
static void t_stopping_exception_keeps_cause(void)
{
    keel_unit u; keel_unit_init(&u);

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));
    keel_dispatch(&u, ev(KEEL_EV_STOP_REQ));
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);

    keel_dispatch(&u, ev(KEEL_EV_PROC_EXIT_SIG));
    CHECK(u.cause == KEEL_CAUSE_USER_STOP); /* 不改写 */
    CHECK(u.st == KEEL_STOPPING);           /* 也不转 FAILED */
    CHECK(u.has_exit_status);

    keel_dispatch(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
}

/* 8. 清理明确失败：STOPPING -> FAILED(clear=FAILED, TERMINATING)，cause 不变 */
static void t_stop_failed(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));
    (void)keel_dispatch(&u, ev(KEEL_EV_STOP_REQ));

    o = keel_dispatch(&u, ev(KEEL_EV_CLEANUP_FAILED));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_TERMINATING);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.clear == KEEL_CLEAR_FAILED);
    CHECK(o.notify == KEEL_NOTIFY_NONE);
    CHECK(keel_check_code(&u) == 5);
}

/* 9. 收敛只一次：回调与扫描都发现 settled */
static void t_settle_twice(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o1, o2, o3;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));
    keel_dispatch(&u, ev(KEEL_EV_PROC_EXIT_FAIL));
    CHECK(u.sub == KEEL_TERMINATING);

    u.proc_exists = false;
    u.group_empty = true;
    u.action_inflight = false;

    o1 = keel_dispatch(&u, ev(KEEL_EV_PROCS_GONE)); /* 回调先到 */
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(o1.decided_now);

    o2 = keel_dispatch(&u, ev(KEEL_EV_SCAN)); /* 扫描后到 */
    CHECK(!o2.decided_now);
    CHECK(!o2.changed);
    CHECK(o2.notify == KEEL_NOTIFY_NONE);

    o3 = keel_dispatch(&u, ev(KEEL_EV_SCAN));
    CHECK(!o3.decided_now);
}

/* 10. 旧代际迟到事件：整条丢弃 */
static void t_stale_generation(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    CHECK(u.attempt_gen == 1);
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));

    o = keel_dispatch(&u, evg(KEEL_EV_PROC_EXIT_FAIL, 0)); /* 无代际的内部事件仍受理 */
    CHECK(!o.stale);

    /* 造一个新代际，再送旧代际事件 */
    keel_unit v; keel_unit_init(&v);
    keel_dispatch(&v, ev(KEEL_EV_START_REQ));
    keel_dispatch(&v, ev(KEEL_EV_START_REQ));
    keel_dispatch(&v, ev(KEEL_EV_STOP_REQ));
    o = keel_dispatch(&v, evg(KEEL_EV_PROCS_GONE, v.attempt_gen + 1));
    CHECK(o.stale);
    CHECK(!o.changed);
}

/* 11. pending_start 只排队，不授权；兑现与 reset 过同一道门 */
static void t_pending_start_gate(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));
    keel_dispatch(&u, ev(KEEL_EV_PROC_EXIT_FAIL));
    CHECK(u.sub == KEEL_TERMINATING);

    o = keel_dispatch(&u, ev(KEEL_EV_START_REQ)); /* 清理期间排队 */
    CHECK(u.pending_start);
    CHECK(u.st == KEEL_FAILED);      /* 不改本轮目标 */
    CHECK(u.sub == KEEL_TERMINATING);/* 也不提前推进子阶段 */
    CHECK(!o.start_now);
    unsigned gen_before = u.attempt_gen;

    o = keel_dispatch(&u, ev(KEEL_EV_SCAN)); /* 未 settled：不兑现 */
    CHECK(!o.start_now);
    CHECK(u.pending_start);

    o = keel_dispatch(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(o.start_now);              /* 门槛过了才兑现 */
    CHECK(u.st == KEEL_STARTING);
    CHECK(u.attempt_gen == gen_before + 1);
    CHECK(!u.pending_start);
}

/* 12. reset：TERM 拒绝，SETTLED 放行 */
static void t_reset_gate(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));
    keel_dispatch(&u, ev(KEEL_EV_PROC_EXIT_FAIL));

    o = keel_dispatch(&u, ev(KEEL_EV_RESET));
    CHECK(o.reset_rejected);
    CHECK(u.st == KEEL_FAILED);

    keel_dispatch(&u, ev(KEEL_EV_PROCS_GONE));
    o = keel_dispatch(&u, ev(KEEL_EV_RESET));
    CHECK(!o.reset_rejected);
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.cause == KEEL_CAUSE_CLEARED);
    CHECK(u.has_exit_status); /* 证据保留 */
    CHECK(keel_check_code(&u) == 2);
}

/* 13. 启动失败后不自动重启，即便重启策略与预算都允许 */
static void t_no_auto_restart_after_start_failure(void)
{
    keel_unit u; keel_unit_init(&u);
    u.restart_allowed = true;
    u.budget_ok = true;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_EXEC_FAILED));
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_EXEC_FAILED);
}

/* 14. 启动超时：无进程 -> SETTLED；有进程 -> TERMINATING */
static void t_start_timeout_both(void)
{
    keel_unit a; keel_unit_init(&a);
    keel_dispatch(&a, ev(KEEL_EV_START_REQ));
    keel_dispatch(&a, ev(KEEL_EV_START_TIMEOUT));
    CHECK(a.st == KEEL_FAILED);
    CHECK(a.sub == KEEL_SETTLED);
    CHECK(a.cause == KEEL_CAUSE_START_TIMEOUT);

    keel_unit b; keel_unit_init(&b);
    keel_dispatch(&b, ev(KEEL_EV_START_REQ));
    keel_dispatch(&b, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&b, ev(KEEL_EV_START_TIMEOUT));
    CHECK(b.st == KEEL_FAILED);
    CHECK(b.sub == KEEL_TERMINATING);
    CHECK(keel_check_code(&b) == 5);
}

/* 15. is_settled() 的反例：进程 0、cgroup 0、但异步动作还在跑 */
static void t_settled_predicate(void)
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


/* 16. FAILED(SETTLED) + START_REQ：立刻开门（P0） */
static void t_failed_settled_start(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));
    keel_dispatch(&u, ev(KEEL_EV_PROC_EXIT_FAIL));
    keel_dispatch(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.sub == KEEL_SETTLED);

    unsigned gen_before = u.attempt_gen;
    o = keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    CHECK(o.start_now);
    CHECK(u.st == KEEL_STARTING);
    CHECK(u.attempt_gen == gen_before + 1);
    CHECK(!u.pending_start);
}

/* 17. STOPPING + 超时 + 扫描发现干净：必须与 PROCS_GONE 同落点（P1） */
static void t_stopping_timeout_scan(void)
{
    keel_unit u; keel_unit_init(&u);
    keel_outcome o;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));
    keel_dispatch(&u, ev(KEEL_EV_STOP_REQ));
    keel_dispatch(&u, ev(KEEL_EV_CLEANUP_TIMEOUT));
    CHECK(u.stop_timed_out);

    /* 资源事实由扫描看到：进程没了、组空了、无在途动作 */
    u.proc_exists = false;
    u.group_empty = true;
    u.action_inflight = false;
    o = keel_dispatch(&u, ev(KEEL_EV_SCAN));
    CHECK(o.changed);
    CHECK(u.st == KEEL_FAILED);
    CHECK(u.sub == KEEL_SETTLED);
    CHECK(u.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u.clear == KEEL_CLEAR_TIMEOUT);
}

/* 18. STOPPING 期间非零/信号退出：退出证据必须落全（P1） */
static void t_stopping_exit_evidence(void)
{
    keel_unit a; keel_unit_init(&a);
    keel_dispatch(&a, ev(KEEL_EV_START_REQ));
    keel_dispatch(&a, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&a, ev(KEEL_EV_READY));
    keel_dispatch(&a, ev(KEEL_EV_STOP_REQ));
    keel_dispatch(&a, evp(KEEL_EV_PROC_EXIT_FAIL, 3));
    CHECK(a.has_exit_status);
    CHECK(a.exit_status == (3 << 8));

    keel_unit b; keel_unit_init(&b);
    keel_dispatch(&b, ev(KEEL_EV_START_REQ));
    keel_dispatch(&b, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&b, ev(KEEL_EV_READY));
    keel_dispatch(&b, ev(KEEL_EV_STOP_REQ));
    keel_dispatch(&b, evp(KEEL_EV_PROC_EXIT_SIG, 9));
    CHECK(b.has_exit_status);
    CHECK(b.exit_status == 9);
    CHECK(b.cause == KEEL_CAUSE_USER_STOP); /* 证据改了，cause 没改 */
}

/* 19. 决算标志必须绑定 attempt_gen（P1） */
static void t_decide_binds_generation(void)
{
    keel_unit u; keel_unit_init(&u);

    keel_dispatch(&u, ev(KEEL_EV_START_REQ));
    keel_dispatch(&u, ev(KEEL_EV_PROC_CREATED));
    keel_dispatch(&u, ev(KEEL_EV_READY));
    keel_dispatch(&u, ev(KEEL_EV_PROC_EXIT_FAIL));
    keel_dispatch(&u, ev(KEEL_EV_PROCS_GONE));
    CHECK(u.decided_at_gen == u.attempt_gen);
    unsigned settled_gen = u.attempt_gen;

    keel_dispatch(&u, ev(KEEL_EV_START_REQ)); /* 开门，新一轮 */
    CHECK(u.attempt_gen == settled_gen + 1);
    CHECK(u.decided_at_gen != u.attempt_gen); /* 旧代际的决算不能覆盖新一轮 */
}

int main(void)
{
    t_starting_stop_declined_then_exec_fail();
    t_starting_stop_accepted_with_proc();
    t_starting_stop_accepted_no_proc();
    t_normal_stop();
    t_self_failure();
    t_dependency_lost_timeout();
    t_stopping_exception_keeps_cause();
    t_stop_failed();
    t_settle_twice();
    t_stale_generation();
    t_pending_start_gate();
    t_reset_gate();
    t_no_auto_restart_after_start_failure();
    t_start_timeout_both();
    t_settled_predicate();
    t_failed_settled_start();
    t_stopping_timeout_scan();
    t_stopping_exit_evidence();
    t_decide_binds_generation();

    if (fails) {
        printf("lifecycle: %d check(s) failed\n", fails);
        return 1;
    }
    printf("lifecycle: all checks passed (19 scenarios)\n");
    return 0;
}
