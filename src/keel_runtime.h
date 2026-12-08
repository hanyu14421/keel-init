/* keel_runtime.h — 阶段 1：真实运行时（事件循环 + 信号 + 子进程跟踪）
 *
 * 职责边界（对应 docs/PID1-ROADMAP.md §2 阶段 1）：
 *   - 把真实事件源接进状态机：外部 start/stop 请求、SIGCHLD、子进程 fd 事件、截止时间；
 *   - 执行状态机返回的副作用标记（`start_now` / `notify`），不在这里改状态；
 *   - 单元级错误隔离：任何单元的错误只落到该单元（日志 + 状态事实），不让运行时退出。
 *
 * 明确不做（留到后续阶段）：
 *   - 不做 cgroup（阶段 3）、不做 subreaper（阶段 3）、不做重启策略与依赖图（阶段 2）；
 *   - 不做配置语言、不做 CLI 解析（本阶段只有库 + 测试）；
 *   - 不把"信号已发出"写成 `action_inflight`（docs/RESOURCE-MODEL.md §5.2）。
 *
 * 子进程通道（与 tests/helpers/svcprobe.c 同一套约定）：
 *   fd 3 = 通知（子 → 管理）：写 "READY <pid>\n" 表示就绪；
 *   fd 4 = 控制（父 → 子）：关闭写端即"罢手"，子进程读到 EOF 自行退出；
 *   fd 5 = exec 报告（子 → 管理，CLOEXEC）：exec 成功时内核关闭它 → 父侧读到 EOF；
 *          exec 失败时它仍开着，子进程写 "EXECFAIL <errno>"。
 *   三条通道都是"事件源"，不是状态判据的替代品：判据仍只由 keel_dispatch 给出。
 */
#ifndef KEEL_RUNTIME_H
#define KEEL_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#include "keel_lifecycle.h"

#define KEEL_RT_MAX_UNITS 8

#define KEEL_RT_DEFAULT_START_TIMEOUT_MS 5000U
#define KEEL_RT_DEFAULT_STOP_GRACE_MS 3000U
#define KEEL_RT_DEFAULT_KILL_WAIT_MS 5000U

/* 一个单元的静态配置。argv 必须以 NULL 结尾，argv[0] 是可执行路径。 */
typedef struct {
    const char *name;
    char *const *argv;
    unsigned start_timeout_ms; /* 0 → 默认 5s；自 spawn 起算，含 exec 握手 */
    unsigned stop_grace_ms;    /* 0 → 默认 3s；TERM 到 KILL 的宽限 */
    unsigned kill_wait_ms;     /* 0 → 默认 5s；KILL 后等排空的兜底 */
    bool oneshot;              /* oneshot 单元：成功退出即 STOPPED（状态机既有语义） */
} keel_rt_spec;

/* 一个运行时单元。字段对外开放是为了让测试能断言事实；
 * 外部只读，不要直接改 sm / pid / *_fd / *_deadline。 */
typedef struct {
    const char *name;
    char *const *argv;

    keel_unit sm; /* 五态状态机（唯一语义来源） */

    pid_t pid;  /* 0 = 无被跟踪进程 */
    pid_t pgid; /* 进程组；停止与组检测用，收尸后仍保留本轮值 */

    unsigned start_timeout_ms;
    unsigned stop_grace_ms;
    unsigned kill_wait_ms;

    /* 本轮事实（随 attempt 复位，不跨代沿用记录） */
    bool had_procs;  /* 本轮至少成功 exec 过一个被跟踪进程（PROCS_GONE 的门禁） */
    bool exec_pending; /* 等 exec 握手（此期间 action_inflight 为真） */
    bool ready_seen;   /* 本轮已收到 READY */
    bool term_sent;    /* 本轮发过 SIGTERM（历史事实，永不撤销） */
    bool kill_sent;    /* 本轮发过 SIGKILL */
    bool timed_out;    /* 本轮已投过 CLEANUP_TIMEOUT，不重复投 */
    bool exec_failed_wait; /* exec 已失败但那个 fork 出来的进程还没收尸：不许先报 settled */
    int exec_errno;        /* 与上配套：等到收尸后再把 EXEC_FAILED 投给状态机 */

    /* 通道与截止时间（单调时钟毫秒；0 = 无截止） */
    int notify_fd;
    int cmd_wfd;
    int exec_fd;
    uint64_t handshake_deadline;
    uint64_t start_deadline;
    uint64_t grace_deadline;
    uint64_t kill_deadline;
    uint64_t rescan_deadline;

    /* 日志去重 */
    keel_state logged_st;
    keel_phase logged_phase;
    unsigned logged_gen;
} keel_rt_unit;

typedef struct {
    keel_rt_unit units[KEEL_RT_MAX_UNITS];
    size_t n;
    int sigfd;   /* SIGCHLD 的 signalfd */
    FILE *log;   /* 状态轨迹落点；NULL 表示不落 */
    bool inited;
    unsigned transitions; /* 状态转换条数（观测用） */
} keel_rt;

/* 初始化：屏蔽 SIGCHLD 并建 signalfd。返回 0 成功，-1 失败（errno 已设）。 */
int keel_rt_init(keel_rt *rt, const keel_rt_spec *specs, size_t n, FILE *log);

/* 外部请求入口：等价于投一条 START_REQ / STOP_REQ（gen 取当前代际）。
 * 返回 0 = 事件已投递（不代表已运行）；-1 = 找不到单元或参数非法。 */
int keel_rt_start(keel_rt *rt, const char *name);
int keel_rt_stop(keel_rt *rt, const char *name);

/* 事件循环：驱动到"全部单元终结"或到 max_ms 截止（0 = 无总截止）。
 * 返回 0 = 全部终结；1 = 总截止先到（还有单元未终结）；-1 = 管理端错误。 */
int keel_rt_run(keel_rt *rt, unsigned max_ms);

/* 释放：关闭 signalfd 与残留通道，恢复信号屏蔽。可重入。 */
void keel_rt_close(keel_rt *rt);

/* 按名字取单元下标；-1 = 没有。 */
int keel_rt_find(const keel_rt *rt, const char *name);

#endif /* KEEL_RUNTIME_H */
