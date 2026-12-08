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

#endif
