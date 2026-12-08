/* test_main.c — 注册并按原顺序执行全部场景。 */
#include "harness.h"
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
    RUN(t_stopped_stop_req_no_transition);
    RUN(t_stopped_reset_rejected);
    RUN(t_stopped_resource_events_idempotent);
    RUN(t_stopping_exit_ok_intermediate);
    RUN(t_stopping_start_req_queue);
    RUN(t_starting_duplicate_start_req);
    RUN(t_running_duplicate_ready);
    RUN(t_starting_exit_fail_no_restart);
    RUN(t_starting_exit_sig_no_restart);
    RUN(t_starting_start_timeout_with_proc);
    RUN(t_running_exec_failed_ignored);
    RUN(t_running_scan_noop);
    RUN(t_failed_settled_scan_idempotent);
    RUN(t_failed_settled_multi_start);
    RUN(t_stopped_start_req_opens_round);
    RUN(t_stopped_illegal_events_noop);
    RUN(t_stopping_illegal_events_noop);
    RUN(t_starting_illegal_events_noop);
    RUN(t_running_illegal_events_noop);
    RUN(t_failed_illegal_events_noop);
    RUN(t_starting_deps_failed_two_paths);
    RUN(t_proc_exit_ok_both_stages);
    RUN(t_new_round_clears_stop_override);
    RUN(t_deps_failed_reference_contract);
    RUN(t_failed_restart_req);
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
