# TEST-MATRIX.md — 覆盖台账（自动生成，勿手改）

由 `scripts/matrix_ledger.py --write` 从 `docs/STATE-MATRIX.md` 的表头与
`tests/lifecycle/*.c` 里的 `/* covers: 状态+事件 */` 标注生成。语义权威是
`STATE.md`，矩阵权威是 `STATE-MATRIX.md`；本文件只回答“这一格有没有人管”。
它读的是 `covers` 注释，**不执行测试**：“覆盖”= 有场景声明了这一格且该场景
在测试里被执行，既不是形式化证明，也不是分支覆盖率。

四类结论：`覆盖` / `未覆盖：待补` / `尚未覆盖：事件未实现` / `尚未覆盖：来源不可区分`。

| 事件 | 状态 | 结论 |
|---|---|---|
| `START_REQ` | `STOPPED` | 覆盖：t_new_round_clears_stop_override, t_stopped_start_req_opens_round |
| `START_REQ` | `STARTING` | 覆盖：t_failed_settled_multi_start, t_starting_duplicate_start_req |
| `START_REQ` | `RUNNING` | 覆盖：t_running_illegal_events_noop |
| `START_REQ` | `STOPPING` | 覆盖：t_new_round_clears_stop_override, t_stopping_start_req_queue |
| `START_REQ` | `F(term)` | 覆盖：t_pending_start_gate |
| `START_REQ` | `F(settled)` | 覆盖：t_failed_settled_multi_start, t_failed_settled_start |
| `START_REQ(timer)` | `STOPPED` | 尚未覆盖：来源不可区分 |
| `START_REQ(timer)` | `STARTING` | 尚未覆盖：来源不可区分 |
| `START_REQ(timer)` | `RUNNING` | 尚未覆盖：来源不可区分 |
| `START_REQ(timer)` | `STOPPING` | 尚未覆盖：来源不可区分 |
| `START_REQ(timer)` | `F(term)` | 尚未覆盖：来源不可区分 |
| `START_REQ(timer)` | `F(settled)` | 尚未覆盖：来源不可区分 |
| `STOP_REQ` | `STOPPED` | 覆盖：t_stopped_stop_req_no_transition |
| `STOP_REQ` | `STARTING` | 覆盖：t_starting_stop_accepted_no_proc, t_starting_stop_accepted_with_proc, t_starting_stop_declined_then_exec_fail |
| `STOP_REQ` | `RUNNING` | 覆盖：t_normal_stop |
| `STOP_REQ` | `STOPPING` | 覆盖：t_normal_stop |
| `STOP_REQ` | `F(term)` | 覆盖：t_failed_illegal_events_noop |
| `STOP_REQ` | `F(settled)` | 覆盖：t_failed_illegal_events_noop |
| `PART_OF_STOP` | `STOPPED` | 尚未覆盖：事件未实现 |
| `PART_OF_STOP` | `STARTING` | 尚未覆盖：事件未实现 |
| `PART_OF_STOP` | `RUNNING` | 尚未覆盖：事件未实现 |
| `PART_OF_STOP` | `STOPPING` | 尚未覆盖：事件未实现 |
| `PART_OF_STOP` | `F(term)` | 尚未覆盖：事件未实现 |
| `PART_OF_STOP` | `F(settled)` | 尚未覆盖：事件未实现 |
| `INTERNAL_RELEASE` | `STOPPED` | 尚未覆盖：事件未实现 |
| `INTERNAL_RELEASE` | `STARTING` | 尚未覆盖：事件未实现 |
| `INTERNAL_RELEASE` | `RUNNING` | 尚未覆盖：事件未实现 |
| `INTERNAL_RELEASE` | `STOPPING` | 尚未覆盖：事件未实现 |
| `INTERNAL_RELEASE` | `F(term)` | 尚未覆盖：事件未实现 |
| `INTERNAL_RELEASE` | `F(settled)` | 尚未覆盖：事件未实现 |
| `UNPIN` | `STOPPED` | 尚未覆盖：事件未实现 |
| `UNPIN` | `STARTING` | 尚未覆盖：事件未实现 |
| `UNPIN` | `RUNNING` | 尚未覆盖：事件未实现 |
| `UNPIN` | `STOPPING` | 尚未覆盖：事件未实现 |
| `UNPIN` | `F(term)` | 尚未覆盖：事件未实现 |
| `UNPIN` | `F(settled)` | 尚未覆盖：事件未实现 |
| `MANAGER_SHUTDOWN` | `STOPPED` | 尚未覆盖：事件未实现 |
| `MANAGER_SHUTDOWN` | `STARTING` | 尚未覆盖：事件未实现 |
| `MANAGER_SHUTDOWN` | `RUNNING` | 尚未覆盖：事件未实现 |
| `MANAGER_SHUTDOWN` | `STOPPING` | 尚未覆盖：事件未实现 |
| `MANAGER_SHUTDOWN` | `F(term)` | 尚未覆盖：事件未实现 |
| `MANAGER_SHUTDOWN` | `F(settled)` | 尚未覆盖：事件未实现 |
| `DEPS_READY` | `STOPPED` | 尚未覆盖：事件未实现 |
| `DEPS_READY` | `STARTING` | 尚未覆盖：事件未实现 |
| `DEPS_READY` | `RUNNING` | 尚未覆盖：事件未实现 |
| `DEPS_READY` | `STOPPING` | 尚未覆盖：事件未实现 |
| `DEPS_READY` | `F(term)` | 尚未覆盖：事件未实现 |
| `DEPS_READY` | `F(settled)` | 尚未覆盖：事件未实现 |
| `DEPS_FAILED` | `STOPPED` | 覆盖：t_deps_failed_reference_contract, t_stopped_illegal_events_noop |
| `DEPS_FAILED` | `STARTING` | 覆盖：t_deps_failed_reference_contract, t_starting_deps_failed_two_paths |
| `DEPS_FAILED` | `RUNNING` | 覆盖：t_dependency_lost_timeout |
| `DEPS_FAILED` | `STOPPING` | 覆盖：t_normal_stop |
| `DEPS_FAILED` | `F(term)` | 覆盖：t_failed_illegal_events_noop |
| `DEPS_FAILED` | `F(settled)` | 覆盖：t_failed_illegal_events_noop |
| `EXEC_STARTED` | `STOPPED` | 尚未覆盖：事件未实现 |
| `EXEC_STARTED` | `STARTING` | 尚未覆盖：事件未实现 |
| `EXEC_STARTED` | `RUNNING` | 尚未覆盖：事件未实现 |
| `EXEC_STARTED` | `STOPPING` | 尚未覆盖：事件未实现 |
| `EXEC_STARTED` | `F(term)` | 尚未覆盖：事件未实现 |
| `EXEC_STARTED` | `F(settled)` | 尚未覆盖：事件未实现 |
| `EXEC_FAILED` | `STOPPED` | 覆盖：t_stopped_illegal_events_noop |
| `EXEC_FAILED` | `STARTING` | 覆盖：t_starting_stop_declined_then_exec_fail |
| `EXEC_FAILED` | `RUNNING` | 覆盖：t_running_exec_failed_ignored |
| `EXEC_FAILED` | `STOPPING` | 覆盖：t_stopping_illegal_events_noop |
| `EXEC_FAILED` | `F(term)` | 覆盖：t_failed_illegal_events_noop |
| `EXEC_FAILED` | `F(settled)` | 覆盖：t_failed_illegal_events_noop |
| `READY` | `STOPPED` | 覆盖：t_stopped_illegal_events_noop |
| `READY` | `STARTING` | 覆盖：t_running_duplicate_ready |
| `READY` | `RUNNING` | 覆盖：t_running_duplicate_ready |
| `READY` | `STOPPING` | 覆盖：t_stopping_illegal_events_noop |
| `READY` | `F(term)` | 覆盖：t_failed_illegal_events_noop |
| `READY` | `F(settled)` | 覆盖：t_failed_illegal_events_noop |
| `PROC_EXIT_OK` | `STOPPED` | 覆盖：t_stopped_illegal_events_noop |
| `PROC_EXIT_OK` | `STARTING` | 覆盖：t_proc_exit_ok_both_stages |
| `PROC_EXIT_OK` | `RUNNING` | 覆盖：t_proc_exit_ok_both_stages |
| `PROC_EXIT_OK` | `STOPPING` | 覆盖：t_stopping_exit_ok_intermediate |
| `PROC_EXIT_OK` | `F(term)` | 覆盖：t_failed_illegal_events_noop |
| `PROC_EXIT_OK` | `F(settled)` | 覆盖：t_failed_illegal_events_noop |
| `PROC_EXIT_FAIL` | `STOPPED` | 覆盖：t_stopped_illegal_events_noop |
| `PROC_EXIT_FAIL` | `STARTING` | 覆盖：t_starting_exit_fail_no_restart |
| `PROC_EXIT_FAIL` | `RUNNING` | 覆盖：t_self_failure |
| `PROC_EXIT_FAIL` | `STOPPING` | 覆盖：t_stopping_exit_evidence |
| `PROC_EXIT_FAIL` | `F(term)` | 覆盖：t_failed_illegal_events_noop |
| `PROC_EXIT_FAIL` | `F(settled)` | 覆盖：t_failed_illegal_events_noop |
| `START_TIMEOUT` | `STOPPED` | 覆盖：t_stopped_illegal_events_noop |
| `START_TIMEOUT` | `STARTING` | 覆盖：t_no_auto_restart_after_start_failure, t_start_timeout_both, t_starting_start_timeout_with_proc |
| `START_TIMEOUT` | `RUNNING` | 覆盖：t_running_illegal_events_noop |
| `START_TIMEOUT` | `STOPPING` | 覆盖：t_stopping_illegal_events_noop |
| `START_TIMEOUT` | `F(term)` | 覆盖：t_failed_illegal_events_noop |
| `START_TIMEOUT` | `F(settled)` | 覆盖：t_failed_illegal_events_noop |
| `RESTART_DELAY_ELAPSED` | `STOPPED` | 尚未覆盖：事件未实现 |
| `RESTART_DELAY_ELAPSED` | `STARTING` | 尚未覆盖：事件未实现 |
| `RESTART_DELAY_ELAPSED` | `RUNNING` | 尚未覆盖：事件未实现 |
| `RESTART_DELAY_ELAPSED` | `STOPPING` | 尚未覆盖：事件未实现 |
| `RESTART_DELAY_ELAPSED` | `F(term)` | 尚未覆盖：事件未实现 |
| `RESTART_DELAY_ELAPSED` | `F(settled)` | 尚未覆盖：事件未实现 |
| `PROCS_GONE` | `STOPPED` | 覆盖：t_stopped_resource_events_idempotent |
| `PROCS_GONE` | `STARTING` | 覆盖：t_starting_illegal_events_noop |
| `PROCS_GONE` | `RUNNING` | 覆盖：t_running_illegal_events_noop |
| `PROCS_GONE` | `STOPPING` | 覆盖：t_normal_stop, t_stopping_exception_keeps_cause |
| `PROCS_GONE` | `F(term)` | 覆盖：t_decide_binds_generation, t_pending_start_gate, t_self_failure, t_settle_twice |
| `PROCS_GONE` | `F(settled)` | 覆盖：t_failed_settled_scan_idempotent |
| `STOP_TIMEOUT` | `STOPPED` | 尚未覆盖：事件未实现 |
| `STOP_TIMEOUT` | `STARTING` | 尚未覆盖：事件未实现 |
| `STOP_TIMEOUT` | `RUNNING` | 尚未覆盖：事件未实现 |
| `STOP_TIMEOUT` | `STOPPING` | 尚未覆盖：事件未实现 |
| `STOP_TIMEOUT` | `F(term)` | 尚未覆盖：事件未实现 |
| `STOP_TIMEOUT` | `F(settled)` | 尚未覆盖：事件未实现 |
| `RESET` | `STOPPED` | 覆盖：t_stopped_reset_rejected |
| `RESET` | `STARTING` | 覆盖：t_starting_illegal_events_noop |
| `RESET` | `RUNNING` | 覆盖：t_running_illegal_events_noop |
| `RESET` | `STOPPING` | 覆盖：t_stopping_illegal_events_noop |
| `RESET` | `F(term)` | 覆盖：t_reset_gate |
| `RESET` | `F(settled)` | 覆盖：t_reset_gate |
| `CONFIG_RELOAD` | `STOPPED` | 尚未覆盖：事件未实现 |
| `CONFIG_RELOAD` | `STARTING` | 尚未覆盖：事件未实现 |
| `CONFIG_RELOAD` | `RUNNING` | 尚未覆盖：事件未实现 |
| `CONFIG_RELOAD` | `STOPPING` | 尚未覆盖：事件未实现 |
| `CONFIG_RELOAD` | `F(term)` | 尚未覆盖：事件未实现 |
| `CONFIG_RELOAD` | `F(settled)` | 尚未覆盖：事件未实现 |
| `CLOSING` | `STOPPED` | 尚未覆盖：事件未实现 |
| `CLOSING` | `STARTING` | 尚未覆盖：事件未实现 |
| `CLOSING` | `RUNNING` | 尚未覆盖：事件未实现 |
| `CLOSING` | `STOPPING` | 尚未覆盖：事件未实现 |
| `CLOSING` | `F(term)` | 尚未覆盖：事件未实现 |
| `CLOSING` | `F(settled)` | 尚未覆盖：事件未实现 |
| `DEVICE_UP` | `STOPPED` | 尚未覆盖：事件未实现 |
| `DEVICE_UP` | `STARTING` | 尚未覆盖：事件未实现 |
| `DEVICE_UP` | `RUNNING` | 尚未覆盖：事件未实现 |
| `DEVICE_UP` | `STOPPING` | 尚未覆盖：事件未实现 |
| `DEVICE_UP` | `F(term)` | 尚未覆盖：事件未实现 |
| `DEVICE_UP` | `F(settled)` | 尚未覆盖：事件未实现 |
| `DEVICE_DOWN` | `STOPPED` | 尚未覆盖：事件未实现 |
| `DEVICE_DOWN` | `STARTING` | 尚未覆盖：事件未实现 |
| `DEVICE_DOWN` | `RUNNING` | 尚未覆盖：事件未实现 |
| `DEVICE_DOWN` | `STOPPING` | 尚未覆盖：事件未实现 |
| `DEVICE_DOWN` | `F(term)` | 尚未覆盖：事件未实现 |
| `DEVICE_DOWN` | `F(settled)` | 尚未覆盖：事件未实现 |

## 统计

格子总数 138：覆盖 60、待补 0、事件未实现 72、来源不可区分 6。

## 矩阵未登记、但代码里有 case 的事件

这些事件在 `src/` 里有处理分支，但 `STATE-MATRIX.md` §2/§4 没有对应行，所以没有格子可挂。要么补矩阵行，要么明确它们不是生命周期事件：

- `CLEANUP_FAILED`
- `CLEANUP_TIMEOUT`
- `PROC_CREATED`
- `PROC_EXIT_SIG`
- `RESTART_REQ`
- `SCAN`

## 枚举存在、但没有任何 case 的事件

- `SHUTDOWN`（矩阵有定义，代码未实现，其格子一律记为“事件未实现”）
