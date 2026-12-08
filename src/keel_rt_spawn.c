/* keel_rt_spawn.c — fork/exec 与三条通道的装配（父侧留哪端、子侧装哪端）
 *
 * 这里只有"把进程起出来"与"把 fd 移交清楚"两件事；成败判据仍归状态机与运行时。
 */
#include "keel_rt_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

#define FD_NOTIFY 3
#define FD_CMD 4
#define FD_EXEC 5

/* 子进程侧：装三条通道、exec；exec 失败按 fd 5 的约定报错。只在 fork 后调用，不返回。 */
static void child_side(char *const *argv, int *fds, size_t nfds)
    __attribute__((noreturn));
#if defined(__GNUC__) && __GNUC__ >= 12 && !defined(__clang__)
/* 同一处告警的第二个落点：dup2 之后的三端在 child 分支上无法被 -fanalyzer
 * 归一（它不建模"exec 会接管 fd"），条件与上例一致，仅限本函数体。 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-fd-leak"
#endif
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
#if defined(__GNUC__) && __GNUC__ >= 12 && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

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
int keel_rt_spawn(keel_rt *rt, keel_rt_unit *u)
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

    uint64_t now = keel_rt_now_ms();
    u->exec_pending = true;
    u->handshake_deadline = now + (uint64_t)u->start_timeout_ms;
    u->start_deadline = now + (uint64_t)u->start_timeout_ms;
    u->sm.action_inflight = true; /* 等 exec 握手：真实存在的未完成动作 */
    u->sm.group_empty = false;    /* 组里有进程，不可能是空 */
    keel_rt_log(rt, "[%s] spawn pid=%ld argv0=%s", u->name, (long)pid, u->argv[0]);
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
        keel_rt_log(rt, "[%s] spawn 失败 errno=%d", u->name, saved);
    }
    return rc;
}
#if defined(__GNUC__) && __GNUC__ >= 12 && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

