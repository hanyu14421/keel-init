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
#include <time.h>
#include <unistd.h>

#define FD_NOTIFY 3
#define FD_CMD 4
#define FD_EXEC 5

static void log_line(keel_rt *rt, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static uint64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}

static const char *phase_str(keel_phase p)
{
    switch (p) {
    case KEEL_PHASE_NONE: return "-";
    case KEEL_PHASE_WAIT_DEPS: return "WAIT_DEPS";
    case KEEL_PHASE_EXEC: return "EXEC";
    case KEEL_PHASE_WAIT_READY: return "WAIT_READY";
    case KEEL_PHASE_WAIT_RESTART: return "WAIT_RESTART";
    }
    return "?";
}

static void log_line(keel_rt *rt, const char *fmt, ...)
{
    if (rt->log == NULL)
        return;
    va_list ap;
    va_start(ap, fmt);
    (void)vfprintf(rt->log, fmt, ap);
    va_end(ap);
    (void)fputc('\n', rt->log);
    (void)fflush(rt->log);
}

static void log_state(keel_rt *rt, keel_rt_unit *u)
{
    if (u->sm.st == u->logged_st && u->sm.phase == u->logged_phase &&
        u->sm.attempt_gen == u->logged_gen)
        return;
    u->logged_st = u->sm.st;
    u->logged_phase = u->sm.phase;
    u->logged_gen = u->sm.attempt_gen;
    rt->transitions++;
    log_line(rt, "[%s] %s(%s) gen=%u cause=%s clear=%s sub=%s", u->name,
             keel_state_name(u->sm.st), phase_str(u->sm.phase),
             u->sm.attempt_gen, keel_cause_name(u->sm.cause),
             keel_clear_name(u->sm.clear), keel_sub_name(u->sm.sub));
}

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

/* 子进程侧：装三条通道、exec；exec 失败按 fd 5 的约定报错。只在 fork 后调用，不返回。 */
static void child_side(char *const *argv, int *fds, size_t nfds)
    __attribute__((noreturn));
static void child_side(char *const *argv, int *fds, size_t nfds)
{
    (void)setpgid(0, 0);
    int ntf_w = fds[1];
    int cmd_r = fds[2];
    int exf_w = fds[5];
    if (dup2(ntf_w, FD_NOTIFY) < 0 || dup2(cmd_r, FD_CMD) < 0 ||
        dup2(exf_w, FD_EXEC) < 0)
        _exit(126);
    /* dup2 会清掉 CLOEXEC，必须补回去：fd 5 的判据就是"exec 成功则内核关掉它"。
     * 不补这一步，exec 成功的进程会一直持有 fd 5，握手永远等不到 EOF。 */
    if (fcntl(FD_EXEC, F_SETFD, FD_CLOEXEC) < 0)
        _exit(126);
    /* dup2 得到的三端不带 CLOEXEC；其余原 fd 一律关掉（含本单元的其它 pipe 端）。 */
    for (size_t i = 0; i < nfds; i++) {
        int fd = fds[i];
        if (fd > FD_EXEC)
            (void)close(fd);
    }
    execv(argv[0], argv);
    int e = errno;
    char b[48];
    int k = snprintf(b, sizeof b, "EXECFAIL %d\n", e);
    if (k > 0)
        (void)write(FD_EXEC, b, (size_t)k);
    _exit(127);
}

/* 成功返回 0；失败返回 -1 并把 errno 留住（单元级错误，不杀管理器）。
 *
 * 静态分析说明：gcc-13 的 -fanalyzer 无法跟踪"fd 所有权跨 fork 转移"，
 * 会把 child 分支里 dup2/close 之后的端点在函数末尾报成 fd leak（同一处告警在
 * tests/real/real_test.c 里已按 §7 S-1…S-5 的条件做过局部屏蔽）。这里同样只压
 * 这一条诊断、只覆盖这一个函数体、只在 GCC≥12 且非 clang 时生效；
 * clang / gcc<12 照常分析；本函数的 fd 移交逻辑一旦改动必须复审这条屏蔽。
 */
#if defined(__GNUC__) && __GNUC__ >= 12 && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-fd-leak"
#endif
static int spawn_unit(keel_rt *rt, keel_rt_unit *u)
{
    int ntf_r = -1, ntf_w = -1;
    int cmd_r = -1, cmd_w = -1;
    int exf_r = -1, exf_w = -1;
    int rc = -1;
    int ntf[2] = { -1, -1 };
    int cmd[2] = { -1, -1 };
    int exf[2] = { -1, -1 };

    if (pipe2(ntf, O_CLOEXEC) != 0)
        goto out;
    ntf_r = ntf[0];
    ntf_w = ntf[1];
    if (pipe2(cmd, O_CLOEXEC) != 0)
        goto out;
    cmd_r = cmd[0];
    cmd_w = cmd[1];
    if (pipe2(exf, O_CLOEXEC) != 0)
        goto out;
    exf_r = exf[0];
    exf_w = exf[1];

    pid_t pid = fork();
    if (pid < 0)
        goto out;
    if (pid == 0) {
        int fds[6];
        fds[0] = ntf_r;
        fds[1] = ntf_w;
        fds[2] = cmd_r;
        fds[3] = cmd_w;
        fds[4] = exf_r;
        fds[5] = exf_w;
        child_side(u->argv, fds, 6U);
    }

    /* 父侧只留三个读/写端，其余立刻关掉（不留到 out 分支之外）。 */
    u->pid = pid;
    u->pgid = pid;
    u->notify_fd = ntf_r;
    u->cmd_wfd = cmd_w;
    u->exec_fd = exf_r;
    (void)close(ntf_w);
    (void)close(cmd_r);
    (void)close(exf_w);
    ntf_w = -1;
    cmd_r = -1;
    exf_w = -1;

    uint64_t now = now_ms();
    u->exec_pending = true;
    u->handshake_deadline = now + (uint64_t)u->start_timeout_ms;
    u->start_deadline = now + (uint64_t)u->start_timeout_ms;
    u->sm.action_inflight = true; /* 等 exec 握手：真实存在的未完成动作 */
    u->sm.group_empty = false;    /* 组里有进程，不可能是空 */
    log_line(rt, "[%s] spawn pid=%ld argv0=%s", u->name, (long)pid, u->argv[0]);
    rc = 0;
out:
    if (rc != 0) {
        int saved = errno;
        if (ntf_r >= 0) (void)close(ntf_r);
        if (ntf_w >= 0) (void)close(ntf_w);
        if (cmd_r >= 0) (void)close(cmd_r);
        if (cmd_w >= 0) (void)close(cmd_w);
        if (exf_r >= 0) (void)close(exf_r);
        if (exf_w >= 0) (void)close(exf_w);
        errno = saved;
        log_line(rt, "[%s] spawn 失败 errno=%d", u->name, saved);
    }
    return rc;
}
#if defined(__GNUC__) && __GNUC__ >= 12 && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

/* ---------- 投事件 + 执行标记 ---------- */

static void dispatch_and_act(keel_rt *rt, keel_rt_unit *u, keel_event ev,
                             int payload)
{
    keel_input in = { .ev = ev, .gen = u->sm.attempt_gen, .payload = payload };
    keel_outcome out = keel_dispatch(&u->sm, in);

    if (out.stale) {
        log_line(rt, "[%s] 丢弃旧代际事件 ev=%d gen=%u", u->name, (int)ev, in.gen);
        return;
    }
    if (out.start_now) {
        reset_attempt(u); /* 新开一轮：本轮事实清零，不沿用上一轮 */
        if (spawn_unit(rt, u) != 0) {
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
    if (out.notify != KEEL_NOTIFY_NONE)
        log_line(rt, "[%s] 通知 %s gen=%u", u->name, keel_notify_name(out.notify),
                 u->sm.attempt_gen);
    log_state(rt, u);
}

/* ---------- 子进程通道 ---------- */

static void on_exec_report(keel_rt *rt, keel_rt_unit *u)
{
    char b[64];
    ssize_t r = read(u->exec_fd, b, sizeof b - 1U);
    if (r < 0) {
        if (errno == EINTR || errno == EAGAIN)
            return;
        log_line(rt, "[%s] exec 报告读失败 errno=%d", u->name, errno);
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
    log_line(rt, "[%s] exec 失败 errno=%d，等收尸后落账", u->name, code);
}

static void on_notify(keel_rt *rt, keel_rt_unit *u)
{
    char b[64];
    ssize_t r = read(u->notify_fd, b, sizeof b - 1U);
    if (r < 0) {
        if (errno == EINTR || errno == EAGAIN)
            return;
        log_line(rt, "[%s] 通知通道读失败 errno=%d", u->name, errno);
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
    close_fd(&u->exec_fd);
    u->pid = 0;
    u->handshake_deadline = 0;
    u->start_deadline = 0;

    if (u->exec_failed_wait) {
        u->exec_failed_wait = false;
        u->sm.action_inflight = false;
        u->sm.group_empty = group_is_empty(u->pgid);
        log_line(rt, "[%s] exec 失败的进程已收尸，落 EXEC_FAILED", u->name);
        dispatch_and_act(rt, u, KEEL_EV_EXEC_FAILED, u->exec_errno);
        return;
    }
    if (u->exec_pending) {
        /* 进程已经死了但握手还没处理：先补读一次 fd 5，不能凭"没读到"就判失败。
         * EOF → exec 其实成功（只是 EOF 与 SIGCHLD 同时到），补投 PROC_CREATED 再走退出；
         * 有数据 → 真的 exec 失败；读失败 → 按失败记账。 */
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
            log_line(rt, "[%s] 握手前即退出（判 exec 失败）wstatus=%d", u->name,
                     wstatus);
            dispatch_and_act(rt, u, KEEL_EV_EXEC_FAILED, code);
            return;
        }
    }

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
        u->rescan_deadline = now_ms() + 50U; /* 组里还有成员：稍后再看 */
    }
}

static void pump_children(keel_rt *rt)
{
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
            log_line(rt, "[%s] SIGTERM 发送失败 errno=%d", u->name, errno);
        u->term_sent = true;
        u->grace_deadline = now + (uint64_t)u->stop_grace_ms;
        log_line(rt, "[%s] 发 SIGTERM pgid=%ld", u->name, (long)u->pgid);
        return;
    }
    if (!u->kill_sent && u->grace_deadline != 0 && now >= u->grace_deadline) {
        if (kill(-u->pgid, SIGKILL) != 0 && errno != ESRCH)
            log_line(rt, "[%s] SIGKILL 发送失败 errno=%d", u->name, errno);
        u->kill_sent = true;
        u->grace_deadline = 0;
        u->kill_deadline = now + (uint64_t)u->kill_wait_ms;
        log_line(rt, "[%s] 发 SIGKILL pgid=%ld", u->name, (long)u->pgid);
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
            log_line(rt, "[%s] exec 握手超时", u->name);
            close_fd(&u->exec_fd);
            u->exec_pending = false;
            u->handshake_deadline = 0;
            u->sm.action_inflight = false;
            dispatch_and_act(rt, u, KEEL_EV_EXEC_FAILED, ETIMEDOUT);
            if (u->pid > 0 && kill(-u->pgid, SIGKILL) != 0 && errno != ESRCH)
                log_line(rt, "[%s] 超时收尾 KILL 失败 errno=%d", u->name, errno);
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
        uint64_t ds[5];
        ds[0] = u->handshake_deadline;
        ds[1] = u->start_deadline;
        ds[2] = u->grace_deadline;
        ds[3] = u->kill_deadline;
        ds[4] = u->rescan_deadline;
        for (int k = 0; k < 5; k++) {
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
    dispatch_and_act(rt, &rt->units[idx], KEEL_EV_STOP_REQ, 0);
    return 0;
}

int keel_rt_run(keel_rt *rt, unsigned max_ms)
{
    if (rt == NULL || !rt->inited) {
        errno = EINVAL;
        return -1;
    }
    uint64_t stop_at = max_ms != 0U ? now_ms() + (uint64_t)max_ms : 0;

    while (!all_terminal(rt)) {
        uint64_t now = now_ms();
        if (stop_at != 0 && now >= stop_at)
            return 1;
        fire_deadlines(rt, now);

        struct pollfd pfds[1 + 2 * KEEL_RT_MAX_UNITS];
        size_t nf = 0;
        pfds[nf].fd = rt->sigfd;
        pfds[nf].events = POLLIN;
        pfds[nf].revents = 0;
        nf++;
        size_t slot_n[KEEL_RT_MAX_UNITS];
        size_t slot_e[KEEL_RT_MAX_UNITS];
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
            log_line(rt, "[manager] poll 失败 errno=%d", errno);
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
            log_line(rt, "[%s] close 时 KILL 失败 errno=%d", u->name, errno);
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
