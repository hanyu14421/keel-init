/* keel_lifecycle.h — M1：五态生命周期核心（纯状态机，不碰进程、不碰 I/O）
 *
 * 语义来源：docs/STATE.md（状态与不变量）、docs/FAILED.md（第五态细节）、
 *           docs/STATE-MATRIX.md（转换矩阵）、docs/LANDING.md（落点判决）。
 *
 * 本模块只做一件事：给一个单元 + 一个事件，算出新的状态与副作用标记。
 * 真实进程、cgroup、信号、依赖图都不在这里——它们只作为"资源事实"喂进来。
 */
#ifndef KEEL_LIFECYCLE_H
#define KEEL_LIFECYCLE_H

#include <stdbool.h>
#include <stddef.h>

#include "keel/c_compat.h"

typedef enum {
    KEEL_STOPPED = 0,
    KEEL_STARTING,
    KEEL_RUNNING,
    KEEL_STOPPING,
    KEEL_FAILED
} keel_state;

/* FAILED 的子阶段。只由 is_settled() 判定，不由命令结果或超时事件替代。 */
typedef enum {
    KEEL_TERMINATING = 0,
    KEEL_SETTLED
} keel_sub;

/* STARTING 的子阶段（注 M：进 WAIT_DEPS / WAIT_RESTART 时才递增 attempt_gen） */
typedef enum {
    KEEL_PHASE_NONE = 0,
    KEEL_PHASE_WAIT_DEPS,
    KEEL_PHASE_EXEC,
    KEEL_PHASE_WAIT_READY,
    KEEL_PHASE_WAIT_RESTART
} keel_phase;

/* 为什么离开"可用状态"。正常类与自身失败类分两组，集合见 landing.c。 */
typedef enum {
    KEEL_CAUSE_NONE = 0,
    /* 正常类 */
    KEEL_CAUSE_EXIT_SUCCESS,
    KEEL_CAUSE_USER_STOP,
    KEEL_CAUSE_PART_OF_STOP,
    KEEL_CAUSE_MANAGER_SHUTDOWN,
    KEEL_CAUSE_DEPENDENCY_LOST,
    /* 自身失败类 */
    KEEL_CAUSE_EXIT_FAILURE,
    KEEL_CAUSE_SIGNAL,
    KEEL_CAUSE_START_TIMEOUT,
    KEEL_CAUSE_EXEC_FAILED,
    KEEL_CAUSE_START_FAILED,
    KEEL_CAUSE_RESTART_EXHAUSTED,
    /* 人工出面：唯一允许覆盖 cause 的动作 */
    KEEL_CAUSE_CLEARED
} keel_cause;

/* 本轮资源有没有收干净。NOT SET 表示还没有结论。 */
typedef enum {
    KEEL_CLEAR_NONE = 0,
    KEEL_CLEAR_OK,
    KEEL_CLEAR_TIMEOUT,
    KEEL_CLEAR_FAILED
} keel_clear;

/* 三档通知码，互斥，与 cause / clear_result / 最终状态四维独立。 */
typedef enum {
    KEEL_NOTIFY_NONE = 0,
    KEEL_NOTIFY_SELF_FAILURE,
    KEEL_NOTIFY_DEPENDENCY_LOST,
    KEEL_NOTIFY_PLANNED_STOP
} keel_notify;

typedef enum {
    KEEL_EV_START_REQ = 0,   /* 收启动请求（来源不限，M1 只看是否受理） */
    KEEL_EV_STOP_REQ,        /* 收停止请求 */
    KEEL_EV_PROC_CREATED,    /* 主进程真的被创建出来（exec 成功） */
    KEEL_EV_EXEC_FAILED,     /* exec 失败，本轮从未有进程 */
    KEEL_EV_READY,           /* 就绪信号 */
    KEEL_EV_PROC_EXIT_OK,    /* 主进程正常退出 */
    KEEL_EV_PROC_EXIT_FAIL,  /* 主进程非 0 退出 */
    KEEL_EV_PROC_EXIT_SIG,   /* 主进程被信号杀死 */
    KEEL_EV_START_TIMEOUT,   /* 启动超时 */
    KEEL_EV_DEPS_FAILED,     /* 依赖失效 */
    KEEL_EV_PROCS_GONE,      /* 收尸完成：进程与组都空了 */
    KEEL_EV_CLEANUP_TIMEOUT, /* 停止超时到期（只记事实，不直接转状态） */
    KEEL_EV_CLEANUP_FAILED,  /* 清理明确失败（SIGKILL 后仍不空） */
    KEEL_EV_RESET,           /* 人工 reset */
    KEEL_EV_SHUTDOWN,        /* 管理器关机 */
    KEEL_EV_SCAN             /* 周期性资源扫描 / 清理完成回调 */
} keel_event;

/* 一个事件。gen 为发送方自称的代际；0 表示"无代际"（内部定时器之类）。 */
typedef struct {
    keel_event ev;
    unsigned gen;
} keel_input;

typedef struct {
    keel_state st;
    keel_sub sub;
    keel_phase phase;

    unsigned round_seq;    /* 每开一轮 +1，只做轮次身份，不影响 attempt_gen */
    unsigned decided_round;/* 一次性决算标志已落定在哪一轮；0 = 未决算 */
    bool decided;

    keel_cause cause;
    bool cause_locked;      /* cause 写一次即锁，唯一解锁点是 reset */
    keel_clear clear;

    unsigned attempt_gen;   /* 只在进程真的创建出来时 +1 */
    unsigned decided_at_gen;/* 一次性决算标志：绑定轮次身份，不是裸布尔 */
    unsigned notified_gen;  /* 本轮已发通知的代际；0 = 未发 */
    keel_notify notify_code;

    bool satisfied;         /* 当前可用性：只有 RUNNING 为 true */
    bool ever_satisfied;

    bool stop_override;     /* 已受理的停止请求事实（只存档） */
    bool pending_start;     /* 排队意图，不携带启动授权 */

    /* 资源事实——is_settled() 的全部输入 */
    bool oneshot;           /* oneshot 单元：成功退出即 STOPPED */
    bool proc_exists;
    bool group_empty;
    bool action_inflight;   /* 信号已发未收尸 / 等 cgroup 排空 / 回调未返回 */
    bool delayed;           /* 有延迟任务（重启退避、socket 激活等） */

    bool has_exit_status;
    int exit_status;

    unsigned notified_round;/* 已发通知所在轮次；0 = 本轮未发 */
    bool notified;
    bool stop_timed_out;    /* 过程组事实，落点要读 */
    unsigned refs;          /* 引用计数：是否还有别人要它跑 */
    bool restart_allowed;   /* 重启策略 */
    bool budget_ok;         /* 重启预算 */
} keel_unit;

typedef struct {
    bool changed;           /* 状态或字段有变 */
    bool stale;             /* 代际不符，整条事件被丢弃 */
    bool reset_rejected;    /* reset 被拒（F(term) 或未 settled） */
    bool stop_rejected;     /* stop 被拒（还有别人要它跑） */
    bool start_now;         /* 本轮要开新一轮（含兑现排队请求） */
    keel_notify notify;     /* 本次要发出去的通知，NONE 表示不发 */
    bool decided_now;       /* 本次完成了决算 */
} keel_outcome;

void keel_unit_init(keel_unit *u);

/* 单谓词：无存活进程 ∧ 组空 ∧ 无在途生命周期动作 ∧ 无延迟任务 */
KEEL_NODISCARD bool is_settled(const keel_unit *u);

/* 唯一入口。返回副作用标记，不自己执行副作用。 */
keel_outcome keel_dispatch(keel_unit *u, keel_input in);

/* 供外部查询（status / --check）：3 = FAILED(SETTLED)，5 = FAILED(TERMINATING) */
KEEL_NODISCARD int keel_check_code(const keel_unit *u);

const char *keel_state_name(keel_state s);
const char *keel_sub_name(keel_sub s);
const char *keel_cause_name(keel_cause c);
const char *keel_clear_name(keel_clear c);
const char *keel_notify_name(keel_notify n);

/* ABI：不依赖编译器对枚举宽度的默认处理。真出现非 int 宽度就编译失败，
 * 而不是让跨模块接口悄悄错位。 */
KEEL_STATIC_ASSERT(sizeof(keel_state) == sizeof(int), "keel_state 必须是 int 宽度");
KEEL_STATIC_ASSERT(sizeof(keel_cause) == sizeof(int), "keel_cause 必须是 int 宽度");
KEEL_STATIC_ASSERT(sizeof(keel_clear) == sizeof(int), "keel_clear 必须是 int 宽度");

#endif /* KEEL_LIFECYCLE_H */
