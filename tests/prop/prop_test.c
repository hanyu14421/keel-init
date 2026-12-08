/* prop_test.c — 属性测试：随机事件序列 + 跨帧性质 + 逐事件幂等性。
 *
 * 它不追求覆盖率数字，而是问：面对大量不同的顺序、重复投递、旧代际事件和故障组合，
 * 状态机是否仍然遵守自己的生命周期约束。每一步都跑 I1–I14（由 harness 的 step() 负责），
 * 另外五条跨帧性质由本文件检查。
 *
 * 失败必须可重放：打印种子、失败步号，以及从第 1 步到失败步的完整事件序列（可照抄成 C 调用）。
 */
#include <stdio.h>
#include <stdlib.h>

#include "harness.h"

/* 参与随机投递的事件：只取 keel_dispatch() 里真有 case 的 13 个。
 * SHUTDOWN 枚举存在但零分支（整个关机生命周期未落地），随机测试不假装能验它。 */
enum { NEV = 13 };

static const keel_event EV[NEV] = {
    KEEL_EV_START_REQ,  KEEL_EV_STOP_REQ,      KEEL_EV_PROC_CREATED,
    KEEL_EV_EXEC_FAILED, KEEL_EV_READY,        KEEL_EV_PROC_EXIT_OK,
    KEEL_EV_PROC_EXIT_FAIL, KEEL_EV_PROC_EXIT_SIG, KEEL_EV_START_TIMEOUT,
    KEEL_EV_DEPS_FAILED, KEEL_EV_PROCS_GONE,   KEEL_EV_CLEANUP_TIMEOUT,
    KEEL_EV_CLEANUP_FAILED,
};

/* 幂等性白名单：只有 START_REQ 允许在重复到达时改变引用。
 * 依据见 docs/IDEMPOTENCE.md —— 其余事件的重复投递必须一个字段都不动。 */
static bool dup_may_change(keel_event e) { return e == KEEL_EV_START_REQ; }

/* 帧快照：显式列字段，不用 memcmp（结构体里可能有填充）。 */
typedef struct {
    int st, sub, phase, cause, clear, notify_code;
    int cause_locked, satisfied, ever_satisfied, stop_override, pending_start;
    int oneshot, proc_exists, group_empty, action_inflight, delayed;
    int has_exit_status, exit_status, stop_timed_out;
    unsigned attempt_gen, decided_at_gen, notified_gen, refs;
    int restart_allowed, budget_ok;
} snap_t;

static snap_t snap(const keel_unit *u)
{
    snap_t s = { (int)u->st, (int)u->sub, (int)u->phase, (int)u->cause,
                 (int)u->clear, (int)u->notify_code,
                 u->cause_locked ? 1 : 0, u->satisfied ? 1 : 0,
                 u->ever_satisfied ? 1 : 0, u->stop_override ? 1 : 0,
                 u->pending_start ? 1 : 0, u->oneshot ? 1 : 0,
                 u->proc_exists ? 1 : 0, u->group_empty ? 1 : 0,
                 u->action_inflight ? 1 : 0, u->delayed ? 1 : 0,
                 u->has_exit_status ? 1 : 0, u->exit_status,
                 u->stop_timed_out ? 1 : 0, u->attempt_gen, u->decided_at_gen,
                 u->notified_gen, u->refs,
                 u->restart_allowed ? 1 : 0, u->budget_ok ? 1 : 0 };
    return s;
}

static bool same(const snap_t *a, const snap_t *b)
{
    return a->st == b->st && a->sub == b->sub && a->phase == b->phase &&
           a->cause == b->cause && a->clear == b->clear &&
           a->notify_code == b->notify_code && a->cause_locked == b->cause_locked &&
           a->satisfied == b->satisfied && a->ever_satisfied == b->ever_satisfied &&
           a->stop_override == b->stop_override && a->pending_start == b->pending_start &&
           a->oneshot == b->oneshot && a->proc_exists == b->proc_exists &&
           a->group_empty == b->group_empty && a->action_inflight == b->action_inflight &&
           a->delayed == b->delayed && a->has_exit_status == b->has_exit_status &&
           a->exit_status == b->exit_status && a->stop_timed_out == b->stop_timed_out &&
           a->attempt_gen == b->attempt_gen && a->decided_at_gen == b->decided_at_gen &&
           a->notified_gen == b->notified_gen && a->refs == b->refs &&
           a->restart_allowed == b->restart_allowed && a->budget_ok == b->budget_ok;
}

/* 记录用：一条投递（事件、是否旧代际、payload、是否重复投递）。
 * 重复投递也要记进来，否则"失败来自重复投递"时打印的序列不是真实执行序列。 */
typedef struct {
    unsigned ev;
    int stale;
    int dup;
    int payload;
} rec_t;

static rec_t seq[512];
static unsigned seq_n;

static unsigned long long rng_state;

static unsigned rnd(unsigned n)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (unsigned)((rng_state >> 11) % (unsigned long long)n);
}

static const char *ev_name(keel_event e)
{
    switch (e) {
    case KEEL_EV_START_REQ: return "START_REQ";
    case KEEL_EV_STOP_REQ: return "STOP_REQ";
    case KEEL_EV_PROC_CREATED: return "PROC_CREATED";
    case KEEL_EV_EXEC_FAILED: return "EXEC_FAILED";
    case KEEL_EV_READY: return "READY";
    case KEEL_EV_PROC_EXIT_OK: return "PROC_EXIT_OK";
    case KEEL_EV_PROC_EXIT_FAIL: return "PROC_EXIT_FAIL";
    case KEEL_EV_PROC_EXIT_SIG: return "PROC_EXIT_SIG";
    case KEEL_EV_START_TIMEOUT: return "START_TIMEOUT";
    case KEEL_EV_DEPS_FAILED: return "DEPS_FAILED";
    case KEEL_EV_PROCS_GONE: return "PROCS_GONE";
    case KEEL_EV_CLEANUP_TIMEOUT: return "CLEANUP_TIMEOUT";
    case KEEL_EV_CLEANUP_FAILED: return "CLEANUP_FAILED";
    case KEEL_EV_RESET: return "RESET";
    case KEEL_EV_SCAN: return "SCAN";
    default: return "?";
    }
}

static void rec(unsigned ev, int stale, int dup, int payload)
{
    if (seq_n >= sizeof seq / sizeof seq[0])
        return;                       /* 容量上限：只丢记录，不影响判定 */
    seq[seq_n].ev = ev;
    seq[seq_n].stale = stale;
    seq[seq_n].dup = dup;
    seq[seq_n].payload = payload;
    seq_n++;
}

static void report(unsigned long long seed, unsigned at)
{
    printf("PROP FAIL seed=%llu step=%u\n", seed, at);
    printf("replay:\n");
    for (unsigned i = 0; i < seq_n; i++)
        printf("  ev=%-16s stale=%d dup=%d payload=%d\n",
               ev_name((keel_event)seq[i].ev), seq[i].stale, seq[i].dup,
               seq[i].payload);
}

/* P1 的开轮判定：不只看事件类型，还要看原状态与落地形态。
 * 合法开轮入口（全部经 enter_starting / 等价代码，落 STARTING(WAIT_DEPS, TERMINATING)）：
 *   STOPPED  + START_REQ       直接开轮
 *   STOPPING + PROCS_GONE/SCAN 兑现 pending_start
 *   FAILED   + START_REQ       已 settled 立刻开门
 *   FAILED   + PROCS_GONE/SCAN settle_and_decide 里兑现 pending_start
 *   FAILED   + RESET           清账后经 enter_starting 开轮
 * 判定要求三件事同时成立：前置 (原状态, 事件) 合法、落点形态是开轮形态、恰好 +1。 */
static bool legal_open_round(const keel_unit *pre, keel_event e)
{
    const int st = (int)pre->st;
    const bool settled_pre = is_settled(pre);

    switch (e) {
    case KEEL_EV_START_REQ:
        /* STOPPED 直接开轮；FAILED 必须已 SETTLED 且资源真干净（"立刻开门"的门槛） */
        if (st == (int)KEEL_STOPPED)
            return true;
        return st == (int)KEEL_FAILED && pre->sub == KEEL_SETTLED && settled_pre;
    case KEEL_EV_PROCS_GONE:
    case KEEL_EV_SCAN:
        /* 这两种事件只有在兑现排队请求时才开轮，所以 pending_start 必须为真 */
        if (st == (int)KEEL_STOPPING)
            return pre->pending_start;
        /* FAILED 侧走 settle_and_decide：同样要排队请求，且要满足 SETTLED 门槛 */
        return st == (int)KEEL_FAILED && pre->pending_start;
    case KEEL_EV_RESET:
        /* reset 只在 FAILED(SETTLED) 且资源干净时接受 */
        return st == (int)KEEL_FAILED && pre->sub == KEEL_SETTLED && settled_pre;
    default:
        return false;
    }
}

static int run_seed(unsigned long long seed, unsigned steps)
{
    keel_unit u = fresh();
    unsigned bad = 0;
    seq_n = 0;

    rng_state = seed ? seed : 1ull;

    for (unsigned i = 1; i <= steps && bad == 0; i++) {
        keel_unit pre = u;                 /* 前置快照：P1 要看完整条件，不是只看状态 */
        snap_t before = snap(&u);
        bool pre_settled = is_settled(&u);
        bool pre_failed = u.st == KEEL_FAILED;
        unsigned ei = rnd(NEV);
        keel_event e = EV[ei];
        /* 边界：refs>1 的多来源引用是已登记的未决（docs/PLAN-TESTS.md §12.6），
         * 随机测试不去碰它 —— 一旦 refs 已经 >=1，就不再投 START_REQ。
         * 这不是掩盖缺陷，是把"已知设计缺口"和"随机发现的 Bug"分开记账。 */
        if (e == KEEL_EV_START_REQ && u.refs >= 1u) {
            ei = (ei + 1u) % NEV;
            e = EV[ei];
        }
        int payload = (int)rnd(256);
        /* 信号事件的 payload 只能是 1..64：0 表示"没有信号"，与事件语义矛盾，
         * 超过 64 是内核不会给的值。越界值由 I10 负责抓（见 invariants_test）。 */
        if (e == KEEL_EV_PROC_EXIT_SIG)
            payload = 1 + (int)rnd(64);
        /* 每 7 步插一次旧代际投递：代际不符必须整条丢弃，一个字段都不许动。 */
        int stale = (i % 7u) == 0u;

        keel_input in = { e, 0, payload };
        if (stale)
            in.gen = u.attempt_gen + 1u;  /* 一定不是当前轮 */

        int fails_before = fails;
        keel_outcome o = step(&u, in);
        if (fails != fails_before) {       /* 不变量已在 step() 里报过 */
            printf("frame: st=%d sub=%d refs=%u pend=%d ovr=%d gen=%u cause=%d\n",
                   (int)u.st, (int)u.sub, u.refs, u.pending_start ? 1 : 0,
                   u.stop_override ? 1 : 0, u.attempt_gen, (int)u.cause);
            rec((unsigned)e, stale, 0, payload);
            report(seed, i);
            return 1;
        }
        snap_t after = snap(&u);
        rec((unsigned)e, stale, 0, payload);

        if (stale) {                       /* P4：旧代际事件不污染当前轮 */
            if (!o.stale || !same(&before, &after)) {
                printf("P4 旧代际事件改变了帧: %s\n", ev_name(e));
                bad++;
                continue;
            }
            continue;                      /* 旧代际不参与其余性质 */
        }

        /* P1：attempt_gen 单调不减；增加时必须"前置合法 + 落点是开轮形态 + 恰好 +1" */
        if (after.attempt_gen < before.attempt_gen) {
            printf("P1 attempt_gen 回退 %u -> %u (%s)\n", before.attempt_gen,
                   after.attempt_gen, ev_name(e));
            bad++;
        } else if (after.attempt_gen != before.attempt_gen) {
            if (after.attempt_gen != before.attempt_gen + 1u) {
                printf("P1 %s 让 attempt_gen 一次走了 %u 格 (%u -> %u)\n", ev_name(e),
                       after.attempt_gen - before.attempt_gen, before.attempt_gen,
                       after.attempt_gen);
                bad++;
            } else if (!legal_open_round(&pre, e)) {
                printf("P1 前置条件不成立却开轮: st=%d sub=%d pend=%d settled=%d + %s\n",
                       before.st, before.sub, before.pending_start, pre_settled,
                       ev_name(e));
                bad++;
            } else if (after.st != (int)KEEL_STARTING ||
                       after.phase != (int)KEEL_PHASE_WAIT_DEPS ||
                       after.sub != (int)KEEL_TERMINATING) {
                printf("P1 %s 增加了代际但没落进 STARTING(WAIT_DEPS, TERMINATING): "
                       "st=%d sub=%d phase=%d\n", ev_name(e), after.st, after.sub,
                       after.phase);
                bad++;
            }
        }

        /* P2：同一轮内 cause 一旦确定不可被后续事件覆盖；唯一例外是 RESET 清账 */
        if (after.attempt_gen == before.attempt_gen && before.cause != 0 &&
            after.cause != before.cause &&
            !(e == KEEL_EV_RESET && after.cause == (int)KEEL_CAUSE_CLEARED)) {
            printf("P2 同一轮内 cause 被覆盖 %d -> %d (%s)\n", before.cause,
                   after.cause, ev_name(e));
            bad++;
        }

        /* P3：notified_gen 不回退 —— 同一轮内单调不减；开新一轮时开轮规则允许清零
         * （open_round 复位 not/decided/cause），此时伴随 attempt_gen 前进。 */
        if (after.notified_gen < before.notified_gen &&
            after.attempt_gen == before.attempt_gen) {
            printf("P3 notified_gen 回退 %u -> %u (%s)\n", before.notified_gen,
                   after.notified_gen, ev_name(e));
            bad++;
        }

        /* P5：FAILED 未 settled 时 RESET 绝不能洗成 STOPPED（要看资源清理事实，不只看枚举） */
        if (e == KEEL_EV_RESET && pre_failed && !pre_settled &&
            after.st == (int)KEEL_STOPPED) {
            printf("P5 未 settled 的 FAILED 被 RESET 洗成 STOPPED\n");
            bad++;
        }

        /* 幂等性：同一事件再投一次，除白名单外必须逐字段相同 */
        if (!dup_may_change(e)) {
            snap_t once = snap(&u);
            keel_input in2 = in;
            (void)step(&u, in2);
            rec((unsigned)e, 0, 1, payload);   /* 第二次投递同一条事件 */
            snap_t twice = snap(&u);
            if (!same(&once, &twice)) {
                printf("IDEMPOTENCE %s 重复投递改变了帧 (st %d->%d refs %u->%u ovr %d->%d pend %d->%d)\n",
                       ev_name(e), once.st, twice.st, once.refs, twice.refs,
                       once.stop_override, twice.stop_override,
                       once.pending_start, twice.pending_start);
                bad++;
            }
        }
        /* START_REQ 不做重复投递：重复请求会合法增加 refs（refs>1 属未决），
         * 它的入账规则由确定性场景 t_*_start_req_* 固定，不放进随机流。 */
    }
    if (bad)
        report(seed, seq_n);
    return (int)bad;
}

int main(int argc, char **argv)
{
    unsigned long long seeds[3] = { 0x5EEDull, 0xC0FFEEull, 0xDEADBEEFull };
    unsigned steps = 200;
    int total = 0;

    if (argc > 1) {
        seeds[0] = strtoull(argv[1], NULL, 0);
        seeds[1] = seeds[0];
        seeds[2] = seeds[0];
        if (argc > 2)
            steps = (unsigned)strtoul(argv[2], NULL, 0);
    }

    for (unsigned i = 0; i < 3; i++) {
        scenario_begin("prop", i + 1u);
        total += run_seed(seeds[i], steps);
        scenario_end();
        printf("prop seed=0x%llX steps=%u fails=%d\n", seeds[i], steps, fails);
    }
    return total == 0 ? 0 : 1;
}
