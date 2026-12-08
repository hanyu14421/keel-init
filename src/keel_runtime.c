/* keel_runtime.c — 阶段 1 真实运行时。只做四件事：接事件、投状态机、执行副作用标记、隔离错误。
 *
 * 纪律（来自 docs/RESOURCE-MODEL.md §5.2 与 §5.3）：
 *   - `kill()` 返回只是"发送事实"，不置 `action_inflight`；
 *   - `proc_exists` / `group_empty` 只按真实观测写（收尸、`kill(-pgid,0)`），
 *     `EPERM` 一律不当作"组空"；
 *   - `PROCS_GONE` 必须过 `had_procs` 门禁并带当前代际；
 *   - 不设 `delayed`：阶段 1 的定时器只是截止时间，不是"延迟任务"，
 *     否则会把 `is_settled()` 永久钉成假。
 */
#include "keel_runtime.h"
#include "keel_rt_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <unistd.h>

#define FD_NOTIFY 3
#define FD_CMD 4
#define FD_EXEC 5

static void close_fd(int *fd)
{
    if (*fd >= 0) {
        (void)close(*fd);
        *fd = -1;
    }
}

/* 组是否为空：只认 ESRCH。EPERM（无权发信号）说明组里还有别人，绝不当空。 */
static bool group_is_empty(pid_t pgid)
{
    if (pgid <= 0)
        return true;
    if (kill(-pgid, 0) == 0)
        return false;
    return errno == ESRCH;
}

static void reset_attempt(keel_rt_unit *u)
{
    u->had_procs = false;
    u->exec_pending = false;
    u->ready_seen = false;
    u->term_sent = false;
    u->kill_sent = false;
    u->timed_out = false;
    u->exec_failed_wait = false;
    u->exec_errno = 0;
    u->handshake_deadline = 0;
    u->start_deadline = 0;
    u->grace_deadline = 0;
    u->kill_deadline = 0;
    u->rescan_deadline = 0;
}

int keel_rt_find(const keel_rt *rt, const char *name)
{
    if (rt == NULL || name == NULL)
        return -1;
    for (size_t i = 0; i < rt->n; i++) {
        if (strcmp(rt->units[i].name, name) == 0)
            return (int)i;
    }
    return -1;
}

int keel_rt_init(keel_rt *rt, const keel_rt_spec *specs, size_t n, FILE *log)
{
    if (rt == NULL || specs == NULL || n > KEEL_RT_MAX_UNITS) {
        errno = EINVAL;
        return -1;
    }
    memset(rt, 0, sizeof *rt);
    rt->log = log;
    rt->n = n;

    sigset_t mask;
    (void)sigemptyset(&mask);
    (void)sigaddset(&mask, SIGCHLD);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0)
        return -1;
    rt->sigfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (rt->sigfd < 0) {
        (void)sigprocmask(SIG_UNBLOCK, &mask, NULL);
        return -1;
    }

    for (size_t i = 0; i < n; i++) {
        keel_rt_unit *u = &rt->units[i];
        keel_unit_init(&u->sm);
        u->name = specs[i].name;
        u->argv = specs[i].argv;
        u->start_timeout_ms = specs[i].start_timeout_ms != 0U
                                  ? specs[i].start_timeout_ms
                                  : KEEL_RT_DEFAULT_START_TIMEOUT_MS;
        u->stop_grace_ms = specs[i].stop_grace_ms != 0U ? specs[i].stop_grace_ms
                                                        : KEEL_RT_DEFAULT_STOP_GRACE_MS;
        u->kill_wait_ms = specs[i].kill_wait_ms != 0U ? specs[i].kill_wait_ms
                                                      : KEEL_RT_DEFAULT_KILL_WAIT_MS;
        u->sm.oneshot = specs[i].oneshot;
        u->policy = specs[i].restart;
        u->restart_delay_ms = specs[i].restart_delay_ms != 0U
                                  ? specs[i].restart_delay_ms
                                  : KEEL_RT_DEFAULT_RESTART_DELAY_MS;
        if (!specs[i].restart_limit_set)
            u->restart_limit_count = KEEL_RT_DEFAULT_RESTART_LIMIT_COUNT;
        else
            u->restart_limit_count = specs[i].restart_limit_count; /* 0 = 不限 */
        u->restart_interval_ms = specs[i].restart_interval_ms != 0U
                                     ? specs[i].restart_interval_ms
                                     : KEEL_RT_DEFAULT_RESTART_INTERVAL_MS;
        u->sm.restart_allowed = specs[i].restart != KEEL_RT_RESTART_NONE;
        u->sm.budget_ok = u->sm.restart_allowed;
        u->pid = 0;
        u->pgid = 0;
        u->notify_fd = -1;
        u->cmd_wfd = -1;
        u->exec_fd = -1;
        u->logged_st = u->sm.st;
        u->logged_phase = u->sm.phase;
        u->logged_gen = u->sm.attempt_gen;
    }
    rt->inited = true;
    return 0;
}

/* ---------- 副作用：spawn ---------- */

/* ---------- 投事件 + 执行标记 ---------- */

/* 这次退出算不算"失败"？口径取 dinit 的 PROCESS_ERR（proc-service.cc:246-259）：
 * 非 0 退出算失败；被信号杀死时，SIGHUP/SIGINT/SIGUSR1/SIGUSR2/SIGTERM 视为干净退出，
 * 其余信号算失败。systemd 的 on-failure 口径相同（四信号 + 超时），超时那一半不跟：
 * 本骨架的启动超时不重启（dinit failed_to_start 也不重启）。 */
static bool exit_is_failure(keel_event ev, int payload)
{
    if (ev == KEEL_EV_PROC_EXIT_FAIL)
        return true;
    if (ev != KEEL_EV_PROC_EXIT_SIG)
        return false;
    switch (payload) {
    case SIGHUP:
    case SIGINT:
    case SIGUSR1:
    case SIGUSR2:
    case SIGTERM:
        return false;
    default:
        return true;
    }
}

/* 退出之后按策略决定要不要重启。只做决定与记账，不 spawn。
 * 三条约束：① 必须进过 RUNNING（启动期失败不重启）；② 预算按"窗口内次数"算；
 * ③ 计划重启期间 delayed 必须为真，否则单元会在 is_settled() 为真时被当成终结，
 *    新 attempt 就会在旧 attempt 结算前起来（这是底线 2）。 */
static void maybe_schedule_restart(keel_rt *rt, keel_rt_unit *u, keel_event ev,
                                   int payload)
{
    if (u->sm.st != KEEL_FAILED || u->policy == KEEL_RT_RESTART_NONE)
        return;
    if (!u->ready_seen) {
        keel_rt_log(rt, "[%s] 启动期失败，不自动重启（策略只作用于运行期退出）", u->name);
        return;
    }
    bool failed_exit = exit_is_failure(ev, payload);
    if (u->policy == KEEL_RT_RESTART_ON_FAILURE && !failed_exit)
        return;
    /* oneshot 的正常退出是终局：systemd 对 Type=oneshot 直接拒绝 always/on-success */
    if (u->sm.oneshot && !failed_exit)
        return;

    uint64_t now = keel_rt_now_ms();
    if (u->restart_limit_count != 0U) {
        if (u->restart_window_start == 0U ||
            now - u->restart_window_start >= u->restart_interval_ms) {
            u->restart_window_start = now;
            u->restarts = 0; /* 窗口外重置：dinit check_restart 的 else 分支同口径 */
        }
        if (u->restarts >= u->restart_limit_count) {
            u->sm.budget_ok = false;
            keel_rt_log(rt,
                        "[%s] 重启预算耗尽（%u 次 / %u ms 窗口）：保持 FAILED，不再重启",
                        u->name, u->restarts, u->restart_interval_ms);
            return;
        }
    }
    u->restarts++;
    u->sm.budget_ok = true;

    /* 退避从上次 spawn 起算：不足 delay 就补剩余（dinit restart_ps_process 同口径） */
    uint64_t due = now;
    if (u->restart_delay_ms != 0U && u->last_spawn_at != 0U) {
        uint64_t since = now - u->last_spawn_at;
        if (since < u->restart_delay_ms)
            due = now + (uint64_t)(u->restart_delay_ms - since);
    }
    u->restart_at = due;
    u->restart_retries = 0;
    u->restart_wanted = true;
    u->sm.delayed = true;
    keel_rt_log(rt, "[%s] 计划重启：第 %u 次（预算 %u/%u），%llu ms 后", u->name,
                u->restarts, u->restarts,
                u->restart_limit_count != 0U ? u->restart_limit_count : 0U,
                (unsigned long long)(due - now));
}

bool dispatch_and_act(keel_rt *rt, keel_rt_unit *u, keel_event ev, int payload)
{
    keel_input in = { .ev = ev, .gen = u->sm.attempt_gen, .payload = payload };
    keel_outcome out = keel_dispatch(&u->sm, in);

    if (out.stale) {
        keel_rt_log(rt, "[%s] 丢弃旧代际事件 ev=%d gen=%u", u->name, (int)ev, in.gen);
        return false;
    }
    if (out.start_now) {
        reset_attempt(u); /* 新开一轮：本轮事实清零，不沿用上一轮 */
        u->last_spawn_at = keel_rt_now_ms();
        if (keel_rt_spawn(rt, u) != 0) {
            /* 起不来不是"已运行"：本轮没有进程，组按"空"记；
             * 再按 EXEC_FAILED 落账，失败留在本单元里。 */
            u->sm.group_empty = true;
            u->sm.action_inflight = false;
            keel_input f = { .ev = KEEL_EV_EXEC_FAILED,
                             .gen = u->sm.attempt_gen,
                             .payload = errno };
            (void)keel_dispatch(&u->sm, f);
        }
    }
    if (ev == KEEL_EV_PROC_EXIT_OK || ev == KEEL_EV_PROC_EXIT_FAIL ||
        ev == KEEL_EV_PROC_EXIT_SIG)
        maybe_schedule_restart(rt, u, ev, payload);
    if (out.notify != KEEL_NOTIFY_NONE)
        keel_rt_log(rt, "[%s] 通知 %s gen=%u", u->name, keel_notify_name(out.notify),
                 u->sm.attempt_gen);
    keel_rt_log_state(rt, u);
    return out.start_now;
}

/* ---------- 子进程通道 ---------- */

static void on_exec_report(keel_rt *rt, keel_rt_unit *u)
{
    if (u->exec_fd < 0)
        return; /* 通道已收：静态分析与运行期都不该在这里读 -1 */
    char b[64];
    ssize_t r = read(u->exec_fd, b, sizeof b - 1U);
    if (r < 0) {
        if (errno == EINTR || errno == EAGAIN)
            return;
        keel_rt_log(rt, "[%s] exec 报告读失败 errno=%d", u->name, errno);
        close_fd(&u->exec_fd);
        return;
    }
    if (r == 0) {
        /* EOF：exec 成功（CLOEXEC 被内核关掉），到此才有真实进程。 */
        close_fd(&u->exec_fd);
        u->handshake_deadline = 0;
        u->exec_pending = false;
        u->had_procs = true;
        dispatch_and_act(rt, u, KEEL_EV_PROC_CREATED, 0);
        return;
    }
    b[r] = '\0';
    int code = 0;
    if (sscanf(b, "EXECFAIL %d", &code) != 1)
        code = EIO;
    close_fd(&u->exec_fd);
    u->handshake_deadline = 0;
    u->exec_pending = false;
    u->exec_failed_wait = true; /* fork 出来的进程还在，等它退出被收尸后再投事件 */
    u->exec_errno = code;
    keel_rt_log(rt, "[%s] exec 失败 errno=%d，等收尸后落账", u->name, code);
}

static void on_notify(keel_rt *rt, keel_rt_unit *u)
{
    if (u->notify_fd < 0)
        return;
    /* 顺序纪律：exec 握手没过之前，READY 不算就绪证据。
     * 子进程可能在 exec 成功（内核关掉 fd 5）之后、我们读到那个 EOF 之前就把 READY 写进来；
     * 若先消费 READY，状态机会在 phase=EXEC/WAIT_DEPS 上直接进 RUNNING，
     * 随后的 PROC_CREATED 落在 RUNNING 里被忽略，整轮就"没有 PROC_CREATED"了。
     * 越快越容易中：ASan 慢机器上少，musl 静态链接上会中。 */
    if (u->exec_pending)
        return;
    char b[64];
    ssize_t r = read(u->notify_fd, b, sizeof b - 1U);
    if (r < 0) {
        if (errno == EINTR || errno == EAGAIN)
            return;
        keel_rt_log(rt, "[%s] 通知通道读失败 errno=%d", u->name, errno);
        close_fd(&u->notify_fd);
        return;
    }
    if (r <= 0) {
        /* 通知端关闭却没收到 READY：不是就绪，交给超时路径。 */
        close_fd(&u->notify_fd);
        return;
    }
    b[r] = '\0';
    bool ok = strncmp(b, "READY", 5) == 0;
    close_fd(&u->notify_fd);
    if (ok) {
        u->ready_seen = true;
        u->start_deadline = 0;
        dispatch_and_act(rt, u, KEEL_EV_READY, 0);
    }
}

/* ---------- 收尸 ---------- */

static void finish_process(keel_rt *rt, keel_rt_unit *u, int wstatus)
{
    close_fd(&u->notify_fd);
    close_fd(&u->cmd_wfd);
    u->pid = 0;
    u->handshake_deadline = 0;
    u->start_deadline = 0;

    if (u->exec_failed_wait) {
        u->exec_failed_wait = false;
        u->sm.action_inflight = false;
        u->sm.group_empty = group_is_empty(u->pgid);
        keel_rt_log(rt, "[%s] exec 失败的进程已收尸，落 EXEC_FAILED", u->name);
        dispatch_and_act(rt, u, KEEL_EV_EXEC_FAILED, u->exec_errno);
        return;
    }
    if (u->exec_pending && u->exec_fd >= 0) {
        /* 进程已经死了但握手还没处理：先补读一次 fd 5，不能凭"没读到"就判失败。
         * EOF → exec 其实成功（只是 EOF 与 SIGCHLD 同时到），补投 PROC_CREATED 再走退出；
         * 有数据 → 真的 exec 失败；读失败 → 按失败记账。
         * 通道已被本帧的通道排空收走时不再补读（那时 exec_pending 已为假）。 */
        char b[64];
        ssize_t r = read(u->exec_fd, b, sizeof b - 1U);
        u->exec_pending = false;
        u->handshake_deadline = 0;
        if (r == 0) {
            u->had_procs = true;
            dispatch_and_act(rt, u, KEEL_EV_PROC_CREATED, 0);
        } else {
            close_fd(&u->exec_fd);
            u->sm.action_inflight = false;
            u->sm.group_empty = true;
            int code = ECHILD;
            if (r > 0) {
                b[r] = '\0';
                if (sscanf(b, "EXECFAIL %d", &code) != 1)
                    code = EIO;
            }
            keel_rt_log(rt, "[%s] 握手前即退出（判 exec 失败）wstatus=%d", u->name,
                     wstatus);
            dispatch_and_act(rt, u, KEEL_EV_EXEC_FAILED, code);
            return;
        }
    }
    close_fd(&u->exec_fd);

    keel_event ev = KEEL_EV_PROC_EXIT_OK;
    int payload = 0;
    if (WIFSIGNALED(wstatus)) {
        ev = KEEL_EV_PROC_EXIT_SIG;
        payload = (int)WTERMSIG(wstatus);
    } else if (WIFEXITED(wstatus)) {
        payload = (int)WEXITSTATUS(wstatus);
        ev = payload == 0 ? KEEL_EV_PROC_EXIT_OK : KEEL_EV_PROC_EXIT_FAIL;
    }
    dispatch_and_act(rt, u, ev, payload);

    /* 组检测：这是存在性检测（R9b），不承诺所有权已清。 */
    if (group_is_empty(u->pgid)) {
        u->sm.group_empty = true;
        if (u->had_procs)
            dispatch_and_act(rt, u, KEEL_EV_PROCS_GONE, 0);
    } else {
        u->sm.group_empty = false;
        u->rescan_deadline = keel_rt_now_ms() + 50U; /* 组里还有成员：稍后再看 */
    }
}

/* 收尸之前必须先处理已到达的通道事件。
 * 否则"子进程先写 READY 再立刻退出"这种最普通的序列会变成：
 * SIGCHLD 先到 → 在 STARTING 里收尸 → 记成启动期退出（START_FAILED），
 * 而 READY 永远没被消费。这是顺序问题，不是概率问题。 */
static void drain_channels(keel_rt *rt)
{
    for (size_t i = 0; i < rt->n; i++) {
        keel_rt_unit *u = &rt->units[i];
        for (int pass = 0; pass < 2; pass++) {
            int fd = pass == 0 ? u->exec_fd : u->notify_fd;
            if (fd < 0)
                continue;
            struct pollfd p = { .fd = fd, .events = POLLIN, .revents = 0 };
            if (poll(&p, 1, 0) != 1 || p.revents == 0)
                continue;
            if (pass == 0)
                on_exec_report(rt, u);
            else
                on_notify(rt, u);
        }
    }
}

static void pump_children(keel_rt *rt)
{
    drain_channels(rt);
    for (;;) {
        int wstatus = 0;
        pid_t pid = waitpid(-1, &wstatus, WNOHANG);
        if (pid == 0)
            return;
        if (pid < 0) {
            if (errno == EINTR)
                continue;
            return; /* ECHILD：没有可收的子进程，不是错误 */
        }
        for (size_t i = 0; i < rt->n; i++) {
            if (rt->units[i].pid == pid) {
                finish_process(rt, &rt->units[i], wstatus);
                break;
            }
        }
    }
}

/* ---------- 清理驱动与截止时间 ---------- */

static void drive_cleanup(keel_rt *rt, keel_rt_unit *u, uint64_t now)
{
    bool cleaning = u->sm.st == KEEL_STOPPING ||
                    (u->sm.st == KEEL_FAILED && u->sm.sub == KEEL_TERMINATING);
    if (!cleaning || u->pgid <= 0)
        return;
    if (u->sm.group_empty && u->pid == 0)
        return;

    if (!u->term_sent) {
        if (kill(-u->pgid, SIGTERM) != 0 && errno != ESRCH)
            keel_rt_log(rt, "[%s] SIGTERM 发送失败 errno=%d", u->name, errno);
        u->term_sent = true;
        u->grace_deadline = now + (uint64_t)u->stop_grace_ms;
        keel_rt_log(rt, "[%s] 发 SIGTERM pgid=%ld", u->name, (long)u->pgid);
        return;
    }
    if (!u->kill_sent && u->grace_deadline != 0 && now >= u->grace_deadline) {
        if (kill(-u->pgid, SIGKILL) != 0 && errno != ESRCH)
            keel_rt_log(rt, "[%s] SIGKILL 发送失败 errno=%d", u->name, errno);
        u->kill_sent = true;
        u->grace_deadline = 0;
        u->kill_deadline = now + (uint64_t)u->kill_wait_ms;
        keel_rt_log(rt, "[%s] 发 SIGKILL pgid=%ld", u->name, (long)u->pgid);
        return;
    }
    if (u->kill_sent && u->kill_deadline != 0 && now >= u->kill_deadline) {
        u->kill_deadline = 0;
        if (!u->timed_out) {
            u->timed_out = true;
            /* 只记事实：状态转换仍等 PROCS_GONE（注 E 第 1 步才定案）。 */
            dispatch_and_act(rt, u, KEEL_EV_CLEANUP_TIMEOUT, 0);
        }
    }
}

static void fire_deadlines(keel_rt *rt, uint64_t now)
{
    for (size_t i = 0; i < rt->n; i++) {
        keel_rt_unit *u = &rt->units[i];
        if (u->exec_pending && u->handshake_deadline != 0 &&
            now >= u->handshake_deadline) {
            keel_rt_log(rt, "[%s] exec 握手超时", u->name);
            close_fd(&u->exec_fd);
            u->exec_pending = false;
            u->handshake_deadline = 0;
            u->sm.action_inflight = false;
            dispatch_and_act(rt, u, KEEL_EV_EXEC_FAILED, ETIMEDOUT);
            if (u->pid > 0 && kill(-u->pgid, SIGKILL) != 0 && errno != ESRCH)
                keel_rt_log(rt, "[%s] 超时收尾 KILL 失败 errno=%d", u->name, errno);
        }
        if (u->sm.st == KEEL_STARTING && u->sm.proc_exists &&
            u->start_deadline != 0 && now >= u->start_deadline) {
            u->start_deadline = 0;
            dispatch_and_act(rt, u, KEEL_EV_START_TIMEOUT, 0);
        }
        if (u->rescan_deadline != 0 && now >= u->rescan_deadline) {
            u->rescan_deadline = 0;
            if (group_is_empty(u->pgid) && u->had_procs) {
                u->sm.group_empty = true;
                dispatch_and_act(rt, u, KEEL_EV_PROCS_GONE, 0);
            } else {
                u->rescan_deadline = now + 50U;
            }
        }
        drive_cleanup(rt, u, now);
        if (u->sm.st == KEEL_STOPPED ||
            (u->sm.st == KEEL_FAILED && u->sm.sub == KEEL_SETTLED)) {
            u->grace_deadline = 0;
            u->kill_deadline = 0;
            u->rescan_deadline = 0;
        }
    }
}

static bool all_terminal(const keel_rt *rt)
{
    for (size_t i = 0; i < rt->n; i++) {
        const keel_rt_unit *u = &rt->units[i];
        /* 还有计划重启的单元不算终结：否则"旧 attempt 刚结算"的那一刻
         * run() 就会带着未消费的重启计划返回，计划随之丢失。 */
        if (u->restart_wanted)
            return false;
        if (!(u->sm.st == KEEL_STOPPED ||
              (u->sm.st == KEEL_FAILED && u->sm.sub == KEEL_SETTLED)))
            return false;
    }
    return true;
}

static int next_timeout_ms(const keel_rt *rt, uint64_t now)
{
    uint64_t best = UINT64_MAX;
    for (size_t i = 0; i < rt->n; i++) {
        const keel_rt_unit *u = &rt->units[i];
        uint64_t ds[6];
        ds[0] = u->handshake_deadline;
        ds[1] = u->start_deadline;
        ds[2] = u->grace_deadline;
        ds[3] = u->kill_deadline;
        ds[4] = u->rescan_deadline;
        ds[5] = u->restart_at;
        for (int k = 0; k < 6; k++) {
            if (ds[k] != 0 && ds[k] < best)
                best = ds[k];
        }
    }
    if (best == UINT64_MAX)
        return 1000; /* 兜底：任何未终结的单元都要在 1s 内被复查一次，绝不无截止阻塞 */
    if (best <= now)
        return 0;
    uint64_t d = best - now;
    return d > 1000U ? 1000 : (int)d;
}

int keel_rt_start(keel_rt *rt, const char *name)
{
    int idx = keel_rt_find(rt, name);
    if (idx < 0)
        return -1;
    dispatch_and_act(rt, &rt->units[idx], KEEL_EV_START_REQ, 0);
    return 0;
}

int keel_rt_stop(keel_rt *rt, const char *name)
{
    int idx = keel_rt_find(rt, name);
    if (idx < 0)
        return -1;
    keel_rt_unit *u = &rt->units[idx];
    if (u->restart_wanted) {
        /* 停止请求撤销计划重启：dinit 靠 desired_state != STARTED 抑制自动重启
         * （src/service.cc:741-752），这里用"清掉计划 + 落 delayed"达到同一效果。 */
        u->restart_wanted = false;
        u->restart_at = 0;
        u->restart_retries = 0;
        u->sm.delayed = false;
        keel_rt_log(rt, "[%s] 停止请求撤销了计划重启", u->name);
    }
    dispatch_and_act(rt, u, KEEL_EV_STOP_REQ, 0);
    return 0;
}

int keel_rt_run(keel_rt *rt, unsigned max_ms)
{
    if (rt == NULL || !rt->inited) {
        errno = EINVAL;
        return -1;
    }
    uint64_t stop_at = max_ms != 0U ? keel_rt_now_ms() + (uint64_t)max_ms : 0;

    while (!all_terminal(rt)) {
        uint64_t now = keel_rt_now_ms();
        if (stop_at != 0 && now >= stop_at)
            return 1;
        fire_restarts(rt, now);
        fire_deadlines(rt, now);
        scan_units(rt);

        struct pollfd pfds[1 + 2 * KEEL_RT_MAX_UNITS];
        size_t nf = 0;
        pfds[nf].fd = rt->sigfd;
        pfds[nf].events = POLLIN;
        pfds[nf].revents = 0;
        nf++;
        size_t slot_n[KEEL_RT_MAX_UNITS];
        size_t slot_e[KEEL_RT_MAX_UNITS];
        for (size_t k = 0; k < KEEL_RT_MAX_UNITS; k++) {
            slot_n[k] = SIZE_MAX;
            slot_e[k] = SIZE_MAX;
        }
        for (size_t i = 0; i < rt->n; i++) {
            slot_n[i] = SIZE_MAX;
            slot_e[i] = SIZE_MAX;
            if (rt->units[i].notify_fd >= 0) {
                pfds[nf].fd = rt->units[i].notify_fd;
                pfds[nf].events = POLLIN;
                pfds[nf].revents = 0;
                slot_n[i] = nf;
                nf++;
            }
            if (rt->units[i].exec_fd >= 0) {
                pfds[nf].fd = rt->units[i].exec_fd;
                pfds[nf].events = POLLIN;
                pfds[nf].revents = 0;
                slot_e[i] = nf;
                nf++;
            }
        }

        int tmo = next_timeout_ms(rt, now);
        int r = poll(pfds, (nfds_t)nf, tmo);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            keel_rt_log(rt, "[manager] poll 失败 errno=%d", errno);
            return -1;
        }
        if (r == 0)
            continue;

        if (pfds[0].revents != 0) {
            struct signalfd_siginfo si;
            while (read(rt->sigfd, &si, sizeof si) == (ssize_t)sizeof si)
                ; /* SIGCHLD 只是提示；真实状态一律来自 waitpid */
            pump_children(rt);
        }
        for (size_t i = 0; i < rt->n; i++) {
            keel_rt_unit *u = &rt->units[i];
            size_t sn = slot_n[i];
            size_t se = slot_e[i];
            if (sn != SIZE_MAX && sn < nf && pfds[sn].revents != 0 &&
                u->notify_fd >= 0 && pfds[sn].fd == u->notify_fd)
                on_notify(rt, u);
            if (se != SIZE_MAX && se < nf && pfds[se].revents != 0 &&
                u->exec_fd >= 0 && pfds[se].fd == u->exec_fd)
                on_exec_report(rt, u);
        }
    }
    return 0;
}

void keel_rt_close(keel_rt *rt)
{
    if (rt == NULL)
        return;
    for (size_t i = 0; i < rt->n; i++) {
        keel_rt_unit *u = &rt->units[i];
        if (u->pid > 0 && kill(-u->pgid, SIGKILL) != 0 && errno != ESRCH)
            keel_rt_log(rt, "[%s] close 时 KILL 失败 errno=%d", u->name, errno);
        close_fd(&u->notify_fd);
        close_fd(&u->cmd_wfd);
        close_fd(&u->exec_fd);
    }
    close_fd(&rt->sigfd);
    sigset_t mask;
    (void)sigemptyset(&mask);
    (void)sigaddset(&mask, SIGCHLD);
    (void)sigprocmask(SIG_UNBLOCK, &mask, NULL);
    rt->inited = false;
}
