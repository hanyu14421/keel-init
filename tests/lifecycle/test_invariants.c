/* test_invariants.c — 检查器自身的测试（独立可执行，不参与 golden trace）。
 *
 * 为什么独立：这组用例要故意构造状态机永远走不到的帧（半截字段、互斥字段同时为真），
 * 一旦混进场景表，golden trace 就会记录一堆伪造轨迹，基线也就失去意义了。
 * 所以这里直接调 keel_dispatch() 造"合法帧"，再用字段手术造"非法帧"。
 */
#include <stdio.h>

#include "inv_seed.h"
#include "keel_invariants.h"
#include "keel_lifecycle.h"

static unsigned fails;

#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) {                                                           \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);               \
            fails++;                                                          \
        }                                                                     \
    } while (0)

#define OK 0u

/* 显式字段快照：不用 memcmp()，结构体有 padding，逐字段比才可靠 */
typedef struct {
    keel_state st; keel_sub sub; keel_phase phase; keel_cause cause;
    bool cause_locked; keel_clear clear; keel_notify notify_code;
    unsigned attempt_gen; unsigned decided_at_gen; unsigned notified_gen;
    bool satisfied; bool ever_satisfied; bool stop_override; bool pending_start;
    bool oneshot; bool proc_exists; bool group_empty; bool action_inflight;
    bool delayed; bool has_exit_status; int exit_status;
    bool stop_timed_out; unsigned refs; bool restart_allowed; bool budget_ok;
} snap;

static snap take(const keel_unit *u)
{
    snap s;
    s.st = u->st; s.sub = u->sub; s.phase = u->phase; s.cause = u->cause;
    s.cause_locked = u->cause_locked; s.clear = u->clear;
    s.notify_code = u->notify_code;
    s.attempt_gen = u->attempt_gen; s.decided_at_gen = u->decided_at_gen;
    s.notified_gen = u->notified_gen;
    s.satisfied = u->satisfied; s.ever_satisfied = u->ever_satisfied;
    s.stop_override = u->stop_override; s.pending_start = u->pending_start;
    s.oneshot = u->oneshot; s.proc_exists = u->proc_exists;
    s.group_empty = u->group_empty; s.action_inflight = u->action_inflight;
    s.delayed = u->delayed; s.has_exit_status = u->has_exit_status;
    s.exit_status = u->exit_status;
    s.stop_timed_out = u->stop_timed_out; s.refs = u->refs;
    s.restart_allowed = u->restart_allowed; s.budget_ok = u->budget_ok;
    return s;
}

static bool same(const snap *a, const snap *b)
{
    return a->st == b->st && a->sub == b->sub && a->phase == b->phase &&
           a->cause == b->cause && a->cause_locked == b->cause_locked &&
           a->clear == b->clear && a->notify_code == b->notify_code &&
           a->attempt_gen == b->attempt_gen &&
           a->decided_at_gen == b->decided_at_gen &&
           a->notified_gen == b->notified_gen &&
           a->satisfied == b->satisfied &&
           a->ever_satisfied == b->ever_satisfied &&
           a->stop_override == b->stop_override &&
           a->pending_start == b->pending_start && a->oneshot == b->oneshot &&
           a->proc_exists == b->proc_exists &&
           a->group_empty == b->group_empty &&
           a->action_inflight == b->action_inflight &&
           a->delayed == b->delayed &&
           a->has_exit_status == b->has_exit_status &&
           a->exit_status == b->exit_status &&
           a->stop_timed_out == b->stop_timed_out && a->refs == b->refs &&
           a->restart_allowed == b->restart_allowed &&
           a->budget_ok == b->budget_ok;
}

/* 越界枚举只能靠"分析器求不出的值"来造：常量字面量与 volatile 局部都会被
 * clang-analyzer 的 EnumCastOutOfRange 判死，而这里要的恰恰是越界本身。
 * 取数点放在另一个 TU（inv_seed.c），跨 TU 分析器不求值。 */
static keel_state bad_state(int v)
{
    return (keel_state)keel_test_seed(v);
}

static keel_sub bad_sub(int v)
{
    return (keel_sub)keel_test_seed(v);
}

static keel_unit init_unit(void)
{
    keel_unit u;
    keel_unit_init(&u);
    return u;
}

/* 把一次事件喂给单元（这里不走 harness.step()：本测试不生成 trace） */
static void feed(keel_unit *u, keel_event e)
{
    keel_input in = { e, 0, 0 };
    (void)keel_dispatch(u, in);
}

/* ---------- 1. 合法帧：初始态与每个已定义状态 ---------- */

static void t_legal_frames(void)
{
    keel_unit u = init_unit();
    CHECK(keel_check_invariants(&u) == OK);

    feed(&u, KEEL_EV_START_REQ);              /* STARTING(WAIT_DEPS) */
    CHECK(keel_check_invariants(&u) == OK);
    feed(&u, KEEL_EV_PROC_CREATED);           /* STARTING(WAIT_READY) */
    CHECK(keel_check_invariants(&u) == OK);
    feed(&u, KEEL_EV_READY);                  /* RUNNING */
    CHECK(keel_check_invariants(&u) == OK);
    feed(&u, KEEL_EV_STOP_REQ);               /* STOPPING */
    CHECK(keel_check_invariants(&u) == OK);
    feed(&u, KEEL_EV_PROC_EXIT_OK);           /* FAILED(TERMINATING)，有残留 */
    CHECK(keel_check_invariants(&u) == OK);
    feed(&u, KEEL_EV_PROCS_GONE);             /* FAILED(SETTLED) */
    CHECK(keel_check_invariants(&u) == OK);
    feed(&u, KEEL_EV_RESET);                  /* STOPPED */
    CHECK(keel_check_invariants(&u) == OK);

    /* 从未创建进程的失败：直接 SETTLED 的一条独立合法路径 */
    keel_unit v = init_unit();
    feed(&v, KEEL_EV_START_REQ);
    feed(&v, KEEL_EV_EXEC_FAILED);
    CHECK(keel_check_invariants(&v) == OK);
}

/* ---------- 2. 诊断接口：14 条都有稳定名字 ---------- */

static void t_diag_names(void)
{
    CHECK(keel_inv_count() == 14u);
    for (unsigned i = 0; i < 14u; i++) {
        const char *s = keel_inv_str(1u << i);
        CHECK(s != NULL);
        if (s != NULL)
            CHECK(s[0] == 'I');        /* 每条都以编号开头 */
    }
    CHECK(keel_inv_str(1u << 20) != NULL); /* 未知位不返回空指针 */
}

/* ---------- 3. 单条违反：掩码必须恰好等于那一位 ---------- */

static void t_single_violations(void)
{
    keel_unit u;
    unsigned m;

    /* I1：状态值越界 */
    u = init_unit();
    u.st = bad_state(7);
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_STATE);

    /* I2：子阶段越界 */
    u = init_unit();
    u.st = KEEL_FAILED;
    u.sub = bad_sub(9);
    u.proc_exists = true; u.group_empty = false; u.action_inflight = true;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_SUB);

    /* I3（正向）：宣称 SETTLED 但资源没干净 */
    u = init_unit();
    u.st = KEEL_FAILED;
    u.attempt_gen = 1;
    u.sub = KEEL_SETTLED;
    u.decided_at_gen = 1;
    u.proc_exists = true; u.group_empty = false; u.action_inflight = true;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_SETTLED_EQ);

    /* I3（反向）：已经干净却还挂在 TERMINATING */
    u = init_unit();
    u.st = KEEL_FAILED;
    u.attempt_gen = 1;
    u.sub = KEEL_TERMINATING;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_SETTLED_EQ);

    /* I4：STOPPED 却带着引用 */
    u = init_unit();
    u.refs = 1;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_STOPPED_CLEAN);

    /* I4：STOPPED 却还有进程 */
    u = init_unit();
    u.proc_exists = true; u.group_empty = false;
    m = keel_check_invariants(&u);
    CHECK((m & KEEL_INV_STOPPED_CLEAN) != 0);

    /* I5：RUNNING 里挂着在途动作 */
    u = init_unit();
    u.st = KEEL_RUNNING;
    u.proc_exists = true; u.group_empty = false; u.satisfied = true;
    u.action_inflight = true;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_INFLIGHT);

    /* I6：RUNNING 里挂着延迟任务 */
    u = init_unit();
    u.st = KEEL_RUNNING;
    u.proc_exists = true; u.group_empty = false; u.satisfied = true;
    u.delayed = true;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_DELAYED);

    /* I7：SETTLED 却没决算本轮 */
    u = init_unit();
    u.st = KEEL_FAILED;
    u.attempt_gen = 1;
    u.sub = KEEL_SETTLED;    /* decided_at_gen 故意留 0 */
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_DECIDED);

    /* I7：决算代际超前 */
    u = init_unit();
    u.st = KEEL_FAILED;
    u.attempt_gen = 1;
    u.sub = KEEL_TERMINATING;
    u.proc_exists = true; u.group_empty = false; u.action_inflight = true;
    u.decided_at_gen = 3;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_DECIDED);

    /* I8：通知代际超前 */
    u = init_unit();
    u.st = KEEL_RUNNING;
    u.proc_exists = true; u.group_empty = false; u.satisfied = true;
    u.attempt_gen = 1;
    u.notified_gen = 5;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_NOTIFIED);

    /* I8：发过通知却仍宣称可用 */
    u = init_unit();
    u.st = KEEL_RUNNING;
    u.proc_exists = true; u.group_empty = false; u.satisfied = true;
    u.attempt_gen = 1;
    u.notified_gen = 1;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_NOTIFIED);

    /* I9：停着却宣称可用 */
    u = init_unit();
    u.satisfied = true;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_SATISFIED);

    /* I10：退出证据编码混合（信号位与退出码位同时有值） */
    u = init_unit();
    u.has_exit_status = true;
    u.exit_status = (3 << 8) | 5;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_EXITSTATUS);

    /* I10：信号号超出有效范围（0x89 = bit7 + 9，低 7 位 9 但整体 137 > 64） */
    u = init_unit();
    u.has_exit_status = true;
    u.exit_status = 0x89;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_EXITSTATUS);

    /* I10：bit7 单独置位（自定义编码不承载 core dump，bit7 必须为 0） */
    u = init_unit();
    u.has_exit_status = true;
    u.exit_status = 0x80;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_EXITSTATUS);

    /* I10：没有证据却留着非零退出值 */
    u = init_unit();
    u.exit_status = 256;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_EXITSTATUS);

    /* I11：RUNNING 里排队启动 */
    u = init_unit();
    u.st = KEEL_RUNNING;
    u.proc_exists = true; u.group_empty = false; u.satisfied = true;
    u.pending_start = true;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_PENDING);

    /* I12：STARTING 里挂着停止事实 */
    u = init_unit();
    u.st = KEEL_STARTING;
    u.attempt_gen = 1;
    u.stop_override = true;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_OVERRIDE);

    /* I13：没开过轮却有失败原因 */
    u = init_unit();
    u.cause = KEEL_CAUSE_EXIT_FAILURE;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_GENERATION);

    /* I14：RUNNING 里留着失败原因 */
    u = init_unit();
    u.attempt_gen = 1;
    u.st = KEEL_RUNNING;
    u.proc_exists = true; u.group_empty = false; u.satisfied = true;
    u.cause = KEEL_CAUSE_EXIT_FAILURE;
    m = keel_check_invariants(&u);
    CHECK(m == KEEL_INV_CAUSE_CLEAR);
}

/* ---------- 4. 多条同时违反 ---------- */

static void t_multi_violations(void)
{
    keel_unit u = init_unit();
    u.st = KEEL_RUNNING;
    u.attempt_gen = 1;
    u.proc_exists = true; u.group_empty = false;
    u.satisfied = true;
    u.action_inflight = true;    /* I5 */
    u.delayed = true;            /* I6 */
    u.cause = KEEL_CAUSE_SIGNAL; /* I14 */
    unsigned m = keel_check_invariants(&u);
    CHECK(m == (KEEL_INV_INFLIGHT | KEEL_INV_DELAYED | KEEL_INV_CAUSE_CLEAR));

    /* 三态互斥字段全开：能一次报出多个不同状态约束 */
    keel_unit v = init_unit();
    v.pending_start = true;   /* I4（STOPPED 不干净）+ I11 */
    v.refs = 2;               /* I4 */
    m = keel_check_invariants(&v);
    CHECK(m == (KEEL_INV_STOPPED_CLEAN | KEEL_INV_PENDING));
}

/* ---------- 5. 纯检查：检查前后对象逐字段不变 ---------- */

static void t_purity(void)
{
    keel_unit u = init_unit();
    u.st = KEEL_FAILED;
    u.attempt_gen = 1;
    u.sub = KEEL_SETTLED;         /* 非法帧：I7 */
    u.proc_exists = true;         /* 也非法：I3 */
    u.group_empty = false;
    u.action_inflight = true;

    snap before = take(&u);
    CHECK(keel_check_invariants(&u) != 0);
    snap after = take(&u);
    CHECK(same(&before, &after));

    /* 合法帧同样不许被写 */
    keel_unit v = init_unit();
    before = take(&v);
    CHECK(keel_check_invariants(&v) == 0);
    after = take(&v);
    CHECK(same(&before, &after));
}

int main(void)
{
    t_legal_frames();
    t_diag_names();
    t_single_violations();
    t_multi_violations();
    t_purity();

    if (fails) {
        printf("invariants: %u check(s) failed\n", fails);
        return 1;
    }
    printf("invariants: all checks passed (5 groups, 14 invariants)\n");
    return 0;
}
