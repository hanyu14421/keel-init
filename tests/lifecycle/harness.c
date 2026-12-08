/* harness.c — harness.h 的实现。 */
/* NOLINTBEGIN(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
 * 原因：trace 只是把固定格式的整数写进我们自己打开的文件，不存在"缓冲区未界定"的
 * 风险；该检查建议的 fprintf_s 属于 C11 Annex K，Linux/musl 的 libc 都不提供。
 * 用 NOLINT 局部豁免，而不是在 CI 里关掉整条检查。 */
#include "harness.h"

#include "keel_invariants.h"

#include <stdlib.h>

int fails;
unsigned asserts_run;
unsigned step_no;
unsigned sc_total;
FILE *trace;

static const char *sc_name;
static unsigned sc_no;

static void out_i(int v) { fprintf(trace, " %d", v); }

/* 不变量闸门：违反就报「场景名 + 事件序号 + 具体编号」，并且只报告、不修复。 */
static void inv_gate(const keel_unit *u, unsigned at_step)
{
    unsigned m = keel_check_invariants(u);
    if (!m)
        return;
    printf("INVARIANT %s step %u ->", sc_name ? sc_name : "(no scenario)", at_step);
    for (unsigned bit = 1u; bit <= (1u << 13); bit <<= 1) {
        if (m & bit)
            printf(" | %s", keel_inv_str(bit));
    }
    printf("\n");
    fails++;
}

keel_unit fresh(void)
{
    keel_unit u;
    keel_unit_init(&u);
    inv_gate(&u, 0);
    return u;
}

void scenario_begin(const char *name, unsigned no)
{
    sc_name = name;
    sc_no = no;
    asserts_run = 0;
    step_no = 0;
    if (trace)
        fprintf(trace, "# scenario %u %s\n", no, name);
}

void scenario_end(void)
{
    if (trace)
        fprintf(trace, "# end %u asserts %u\n", sc_no, asserts_run);
}

keel_outcome step(keel_unit *u, keel_input in)
{
    keel_outcome o = keel_dispatch(u, in);
    step_no++;
    inv_gate(u, step_no);
    if (trace) {
        fprintf(trace, "%u %u ev%u gen%u pay%d ->",
                sc_no, step_no, (unsigned)in.ev, in.gen, in.payload);
        out_i((int)u->st);
        out_i((int)u->sub);
        out_i((int)u->phase);
        out_i((int)u->cause);
        out_i((int)u->clear);
        out_i((int)u->notify_code);
        fprintf(trace, " refs=%u pend=%d ovr=%d gen=%u dec=%u not=%u",
                u->refs, u->pending_start ? 1 : 0, u->stop_override ? 1 : 0,
                u->attempt_gen, u->decided_at_gen, u->notified_gen);
        fprintf(trace, " sat=%d pe=%d ge=%d af=%d dly=%d hx=%d xs=%d ck=%d",
                u->satisfied ? 1 : 0, u->proc_exists ? 1 : 0,
                u->group_empty ? 1 : 0, u->action_inflight ? 1 : 0,
                u->delayed ? 1 : 0, u->has_exit_status ? 1 : 0,
                u->exit_status, keel_check_code(u));
        fprintf(trace, " oc=%d os=%d orj=%d otj=%d onw=%d ont=%d odc=%d\n",
                o.changed ? 1 : 0, o.stale ? 1 : 0, o.reset_rejected ? 1 : 0,
                o.stop_rejected ? 1 : 0, o.start_now ? 1 : 0,
                (int)o.notify, o.decided_now ? 1 : 0);
    }
    return o;
}

int harness_open_trace(const char *path)
{
    trace = fopen(path, "w");
    if (!trace) {
        printf("cannot open trace file: %s\n", path);
        return -1;
    }
    return 0;
}

void harness_close_trace(void)
{
    if (trace) {
        fprintf(trace, "# scenarios %u\n", sc_total);
        fclose(trace);
        trace = NULL;
    }
}
/* NOLINTEND(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
