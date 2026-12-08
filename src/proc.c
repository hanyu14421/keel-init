/* 进程操作：只做动作，不判"这一轮算结束了没有"——后者是落点的事（docs/LANDING.md）。 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "keel.h"

/* exec 是否真的成功，只能靠 CLOEXEC 管道区分：成功时 exec 关掉写端，父进程读到 EOF；
 * 失败时子进程把 errno 写回来。这样"exec 失败"与"程序自己退了 127"不会混。 */
int unit_start(struct unit *u)
{
    if (u->state != U_STOPPED && u->state != U_STARTING) {
        log_err(u->log_fd, "拒绝启动：当前 %s，不是 STOPPED/STARTING", state_name(u->state));
        return -1;
    }

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) {
        log_err(u->log_fd, "pipe2: %s", strerror(errno));
        return -1;
    }

    u->attempts++;
    int64_t t0 = mono_ms();
    pid_t pid = fork();
    if (pid < 0) {
        log_err(u->log_fd, "fork: %s", strerror(errno));
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    if (pid == 0) {
        /* 子进程：新会话 → 自己是进程组长，停止时能整组收割 */
        close(pipefd[0]);
        setsid();

        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);

        if (dup2(u->log_fd, STDOUT_FILENO) < 0 || dup2(u->log_fd, STDERR_FILENO) < 0)
            _exit(127);

        execl("/bin/sh", "sh", "-c", u->command, (char *)NULL);
        int e = errno;
        ssize_t w = write(pipefd[1], &e, sizeof e);
        (void)w;
        _exit(127);
    }

    /* 父进程 */
    close(pipefd[1]);
    int exec_errno = 0;
    ssize_t r = read(pipefd[0], &exec_errno, sizeof exec_errno);
    close(pipefd[0]);
    u->pid = pid;

    if (r == (ssize_t)sizeof exec_errno) {
        /* exec 失败：子进程马上会以 127 退出，SIGCHLD 会带回收尸 */
        u->last_exec_error = exec_errno;
        u->reason = R_EXEC_FAILED;
        log_err(u->log_fd, "exec 失败：%s（命令：%s）", strerror(exec_errno), u->command);
        return -1;
    }

    u->last_exec_error = 0;
    u->kill_sent = false;
    u->state = U_RUNNING;
    u->restart_at_ms = -1;
    u->kill_at_ms = -1;
    log_msg(u->log_fd, "已启动 pid=%d（第 %u 次尝试，装配耗时 %lldms）",
            (int)pid, u->attempts, (long long)(mono_ms() - t0));
    return 0;
}

void unit_signal(struct unit *u, int sig)
{
    if (u->pid <= 0)
        return;
    /* 子进程已 setsid，自身即是组长：负 pid 直接打整组（含它自己拉起的子进程） */
    if (kill(-u->pid, sig) < 0 && errno != ESRCH)
        log_err(u->log_fd, "kill(-%d, %d): %s", (int)u->pid, sig, strerror(errno));
}

void unit_begin_stop(struct unit *u)
{
    if (u->state == U_RUNNING) {
        u->state = U_STOPPING;
        u->kill_at_ms = mono_ms() + u->stop_timeout_ms;
        log_msg(u->log_fd, "开始停止 pid=%d：先 SIGTERM，%dms 后 SIGKILL", (int)u->pid,
                u->stop_timeout_ms);
        unit_signal(u, SIGTERM);
        return;
    }
    if (u->state == U_STARTING) {
        /* 等重启退避期间被叫停：没有进程，直接落终态 */
        u->restart_at_ms = -1;
        u->state = U_STOPPED;
        u->reason = R_USER_STOP;
        log_msg(u->log_fd, "退避期间被叫停，落 STOPPED(USER_STOP)");
    }
}

void unit_on_exit(struct unit *u, int wstatus)
{
    pid_t pid = u->pid;
    u->pid = 0;
    u->has_exit_status = false;

    if (WIFEXITED(wstatus) || WIFSIGNALED(wstatus))
        u->has_exit_status = true;

    if (WIFEXITED(wstatus)) {
        u->last_exit_status = WEXITSTATUS(wstatus);
        u->last_signal = 0;
        if (u->last_exit_status == 127)
            log_msg(u->log_fd, "退出码 127：通常是命令不存在或不可执行（M1 走 /bin/sh，故不是 exec 失败）");
    } else if (WIFSIGNALED(wstatus)) {
        u->last_signal = WTERMSIG(wstatus);
        u->last_exit_status = 0;
    }

    /* 落点：决定"落了什么、还起不起下一轮" */
    if (u->reason != R_EXEC_FAILED) {
        if (WIFSIGNALED(wstatus))
            u->reason = R_SIGNAL;
        else if (WEXITSTATUS(wstatus) == 0)
            u->reason = R_EXIT_SUCCESS;
        else
            u->reason = R_EXIT_FAILURE;
    }

    u->kill_at_ms = -1;

    bool killed = u->kill_sent;
    u->kill_sent = false;

    if (u->reason != R_EXEC_FAILED && killed)
        u->reason = R_STOP_TIMEOUT; /* 被打死说明是超时收尾，不许记成"正常停止" */

    if (g_closing) {
        if (u->reason != R_STOP_TIMEOUT && u->reason != R_EXEC_FAILED)
            u->reason = R_SHUTDOWN;
        u->state = U_STOPPED;
    } else if (u->reason == R_USER_STOP) {
        u->state = U_STOPPED;
    } else if (u->restart == RESTART_ALWAYS) {
        /* 重启限流：10s 内最多 5 次。dinit 缺这一层，慢速崩溃循环能一直转下去，
         * 我们不让它转（docs/ 里 restart-exhausted 那一节）。 */
        int64_t now = mono_ms();
        if (u->window_start_ms == 0 || now - u->window_start_ms > 10000) {
            u->window_start_ms = now;
            u->window_attempts = 0;
        }
        u->window_attempts++;
        if (u->window_attempts > 5) {
            u->state = U_STOPPED;
            u->reason = R_RESTART_EXHAUSTED;
            log_err(u->log_fd, "10s 内已重启 %u 次，判定 RESTART_EXHAUSTED，停止重启（视图 FAILED）",
                    u->window_attempts - 1);
            return;
        }
        u->state = U_STARTING;
        u->restart_at_ms = now + 200; /* restart-delay 默认 200ms，与 dinit 同值 */
        log_msg(u->log_fd, "pid=%d 结束（%s），200ms 后重启（第 %u 次/10s 窗口）", (int)pid,
                reason_name(u->reason), u->window_attempts);
        return;
    } else {
        u->state = U_STOPPED;
    }

    log_msg(u->log_fd, "pid=%d 结束，落 %s(%s)%s", (int)pid, state_name(u->state),
            reason_name(u->reason), unit_is_failed(u) ? "，视图 FAILED" : "");
}

int reap_children(void)
{
    int reaped = 0;
    for (;;) {
        int wstatus = 0;
        pid_t pid = waitpid(-1, &wstatus, WNOHANG);
        if (pid <= 0)
            break;

        reaped++;
        struct unit *u = unit_by_pid(pid);
        if (u) {
            unit_on_exit(u, wstatus);
        } else {
            /* 不是我们的直接子进程：作为 PID 1 也要负责收尸，否则会留僵尸 */
            log_msg(g_mgr_fd, "回收无主进程 pid=%d（非受管单元）", (int)pid);
        }
    }
    return reaped;
}
