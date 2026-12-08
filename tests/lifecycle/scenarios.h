/* scenarios.h — 各场景函数的声明，按原执行顺序排列。 */
#ifndef KEEL_TEST_SCENARIOS_H
#define KEEL_TEST_SCENARIOS_H

void t_starting_stop_declined_then_exec_fail(void);
void t_starting_stop_accepted_with_proc(void);
void t_starting_stop_accepted_no_proc(void);
void t_normal_stop(void);
void t_self_failure(void);
void t_dependency_lost_timeout(void);
void t_stopping_exception_keeps_cause(void);
void t_stop_failed(void);
void t_settle_twice(void);
void t_stale_generation(void);
void t_pending_start_gate(void);
void t_reset_gate(void);
void t_no_auto_restart_after_start_failure(void);
void t_start_timeout_both(void);
void t_settled_predicate(void);
void t_failed_settled_start(void);
void t_stopping_timeout_scan(void);
void t_stopping_exit_evidence(void);
void t_decide_binds_generation(void);

void t_stopped_stop_req_no_transition(void);
void t_stopped_reset_rejected(void);
void t_stopped_resource_events_idempotent(void);
void t_stopping_exit_ok_intermediate(void);
void t_stopping_start_req_queue(void);
void t_starting_duplicate_start_req(void);
void t_running_duplicate_ready(void);
void t_starting_exit_fail_no_restart(void);
void t_starting_exit_sig_no_restart(void);
void t_starting_start_timeout_with_proc(void);
void t_running_exec_failed_ignored(void);
void t_running_scan_noop(void);
void t_failed_settled_scan_idempotent(void);
void t_failed_settled_multi_start(void);

void t_stopped_start_req_opens_round(void);
void t_stopped_illegal_events_noop(void);
void t_stopping_illegal_events_noop(void);
void t_starting_illegal_events_noop(void);
void t_running_illegal_events_noop(void);
void t_failed_illegal_events_noop(void);

void t_starting_deps_failed_two_paths(void);
void t_proc_exit_ok_both_stages(void);

void t_new_round_clears_stop_override(void);
void t_deps_failed_reference_contract(void);
void t_failed_restart_req(void);

#endif
