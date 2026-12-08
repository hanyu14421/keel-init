/* test_main.c — 注册并按原顺序执行全部场景。 */
#include "harness.h"
#include "scenarios.h"
#include "scenarios.h"

#include <stdlib.h>

int main(void)
{
    const char *path = getenv("KEEL_TRACE");
    if (path && path[0] && harness_open_trace(path) != 0)
        return 2;

    unsigned no = 0;

#define RUN(fn)                                                              \
    do {                                                                     \
        scenario_begin(#fn, ++no);                                           \
        fn();                                                                \
        scenario_end();                                                      \
    } while (0)

    RUN(t_starting_stop_declined_then_exec_fail);
    RUN(t_starting_stop_accepted_with_proc);
    RUN(t_starting_stop_accepted_no_proc);
    RUN(t_normal_stop);
    RUN(t_self_failure);
    RUN(t_dependency_lost_timeout);
    RUN(t_stopping_exception_keeps_cause);
    RUN(t_stop_failed);
    RUN(t_settle_twice);
    RUN(t_stale_generation);
    RUN(t_pending_start_gate);
    RUN(t_reset_gate);
    RUN(t_no_auto_restart_after_start_failure);
    RUN(t_start_timeout_both);
    RUN(t_settled_predicate);
    RUN(t_failed_settled_start);
    RUN(t_stopping_timeout_scan);
    RUN(t_stopping_exit_evidence);
    RUN(t_decide_binds_generation);
#undef RUN

    sc_total = no;
    harness_close_trace();

    if (fails) {
        printf("lifecycle: %d check(s) failed\n", fails);
        return 1;
    }
    printf("lifecycle: all checks passed (%u scenarios)\n", sc_total);
    return 0;
}
