/* 进程操作：只做动作，不判"这一轮算不算结束"——后者是落点的事（docs/LANDING.md）。
 *
 * 本文件的核心约束：
 *   主进程退出  ≠  服务进程组清空。
 * 主进程退出后只要进程组里还有成员，单元就停在 STOPPING，等整组消失才落终态。
 * 没有 cgroup 时，"整组是否清空"用 kill(-pgid, 0) 探测；清不掉就如实挂 quarantined。 */
#define _GNU_SOURCE
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "keel.h"

#define RESTART_DELAY_MS 200      /* 与 dinit 的 restart-delay 默认值同 */
#define RESTART_WINDOW_MS 10000
#define RESTART_WINDOW_MAX 5

static bool group_alive(pid_t pgid);
static bool schedule_restart(struct unit *u);
static void land_unit(struct unit *u);
static void fill_reason(struct unit *u, int wstatus, bool killed);

/* ---------- 进程组探测 ---------- */

/* 整组是否还有"活着的"成员。僵尸不算：僵尸已经是死的，只是还没被收尸，
 * 若把它算成活的，"没被我们收的僵尸"会伪造 quarantined（非 PID 1 模式下尤其明显）。
 *
 * 优先扫 /proc 按 pgrp 精确判断并跳过 Z 状态；拿不到 /proc 时退回 kill(-pgid,0)。 */
/* /proc 是否属于"我们这个 PID 命名空间"：未挂载/未 remount 时它反映的是外层，
 * 这时按 pgrp 比对会把所有成员都判成不存在（假清空），必须退回 kill 探测。 */
static bool proc_in_our_ns(void)
{
    static int cached = -1;
    if (cached >= 0)
        return cached == 1;

    char buf[256];
    FILE *f = fopen("/proc/self/stat", "r");
    if (!f) {
        cached = 0;
        return false;
    }
    bool ok = false;
    if (fgets(buf, sizeof buf, f)) {
        long pid = strtol(buf, NULL, 10);
        ok = (pid == (long)getpid());
    }
    fclose(f);
    cached = ok ? 1 : 0;
    return ok;
}

static bool group_alive(pid_t pgid)
{
    if (pgid <= 0)
        return false;

    DIR *d = proc_in_our_ns() ? opendir("/proc") : NULL;
    if (d) {
        bool alive = false;
        struct dirent *de;
        while (!alive && (de = readdir(d)) != NULL) {
            if (de->d_name[0] < '1' || de->d_name[0] > '9')
                continue;

            char path[300];
            if (snprintf(path, sizeof path, "/proc/%.30s/stat", de->d_name) >= (int)sizeof path)
                continue;
            FILE *f = fopen(path, "r");
            if (!f)
                continue;

            char buf[512];
            if (!fgets(buf, sizeof buf, f)) {
                fclose(f);
                continue;
            }
            fclose(f);

            /* 格式：pid (comm) state ppid pgrp ...；comm 里可能有空格和括号 */
            char *rp = strrchr(buf, ')');
            if (!rp)
                continue;
            char st = 0;
            long ppid = 0, pgrp = 0;
            if (sscanf(rp + 1, " %c %ld %ld", &st, &ppid, &pgrp) != 3)
                continue;
            (void)ppid;
            if (pgrp == (long)pgid && st != 'Z')
                alive = true;
        }
        closedir(d);
        return alive;
    }

    if (kill(-pgid, 0) == 0)
        return true;
    return errno == EPERM; /* 组里还有进程，只是打不动 */
}

/* 供主循环用：这个单元是否还在等进程组清空 */
bool unit_group_alive(const struct unit *u)
{
    return u->main_gone && u->state == U_STOPPING && group_alive(u->pgid);
}

/* ---------- 启动 ---------- */

int unit_start(struct unit *u)
{
    if (u->state != U_STOPPED && u->state != U_STARTING) {
        log_err(u->log_fd, "拒绝启动：当前 %s，不是 STOPPED/STARTING", state_name(u->state));
        return -1;
    }

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) {
        u->reason = R_START_FAILED;
        u->state = U_STOPPED;
        log_err(u->log_fd, "pipe2: %s，落 STOPPED(START_FAILED)，视图 FAILED", strerror(errno));
        return -1;
    }

    u->attempts++;
    int64_t t0 = mono_ms();
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        u->reason = R_START_FAILED;
        u->state = U_STOPPED;
        log_err(u->log_fd, "fork: %s，落 STOPPED(START_FAILED)，视图 FAILED", strerror(errno));
        return -1;
    }

    if (pid == 0) {
        close(pipefd[0]);
        setsid(); /* 自己是组长：停止时整组收割 */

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

    close(pipefd[1]);
    int exec_errno = 0;
    ssize_t r = read(pipefd[0], &exec_errno, sizeof exec_errno);
    close(pipefd[0]);

    u->pid = pid;
    u->pgid = pid;
    u->main_gone = false;
    u->quarantined = false;
    u->kill_sent = false;
    u->kill_at_ms = -1;
    u->restart_at_ms = -1;

    if (r == (ssize_t)sizeof exec_errno) {
        /* exec 失败：子进程随后以 127 退出。先置于 STOPPING 等 SIGCHLD 收尸，
         * 这样关机路径不会跳过它（不许留下"没有主的活进程"）。 */
        u->last_exec_error = exec_errno;
        u->reason = R_EXEC_FAILED;
        u->state = U_STOPPING;
        u->kill_at_ms = -1;
        log_err(u->log_fd, "exec 失败：%s（命令：%s），等收尸后落终态", strerror(exec_errno),
                u->command);
        return -1;
    }

    u->last_exec_error = 0;
    u->state = U_RUNNING;
    log_msg(u->log_fd, "已启动 pid=%d（第 %u 次尝试，装配耗时 %lldms）", (int)pid, u->attempts,
            (long long)(mono_ms() - t0));
    return 0;
}

/* ---------- 停止 ---------- */

void unit_signal(struct unit *u, int sig)
{
    if (u->pgid > 0) {
        if (kill(-u->pgid, sig) < 0 && errno != ESRCH)
            log_err(u->log_fd, "kill(-%d, %d): %s", (int)u->pgid, sig, strerror(errno));
        return;
    }
    if (u->pid > 0 && kill(u->pid, sig) < 0 && errno != ESRCH)
        log_err(u->log_fd, "kill(%d, %d): %s", (int)u->pid, sig, strerror(errno));
}

void unit_begin_stop(struct unit *u)
{
    switch (u->state) {
    case U_RUNNING:
        u->state = U_STOPPING;
        u->kill_at_ms = mono_ms() + u->stop_timeout_ms;
        log_msg(u->log_fd, "开始停止 整组 %d：先 SIGTERM，%dms 后 SIGKILL", (int)u->pgid,
                u->stop_timeout_ms);
        unit_signal(u, SIGTERM);
        return;
    case U_STARTING:
        /* 等重启退避期间被叫停：没有进程，直接落终态 */
        u->restart_at_ms = -1;
        u->state = U_STOPPED;
        u->reason = g_closing ? R_SHUTDOWN : R_USER_STOP;
        log_msg(u->log_fd, "退避期间被叫停，落 STOPPED(%s)", reason_name(u->reason));
        return;
    case U_STOPPING:
        /* 已在清理流程（主进程已退等整组，或 exec 失败等收尸）：不重复发信号 */
        if (u->kill_at_ms < 0 && !u->quarantined)
            u->kill_at_ms = mono_ms() + u->stop_timeout_ms;
        return;
    case U_STOPPED:
        return;
    }
}

/* ---------- 落点 ---------- */

static void fill_reason(struct unit *u, int wstatus, bool killed)
{
    if (u->reason == R_EXEC_FAILED)
        return; /* exec 失败优先：本轮根本没起来 */

    if (killed) {
        u->reason = R_STOP_TIMEOUT; /* 被打死的，不许记成正常停止 */
        return;
    }
    if (WIFSIGNALED(wstatus))
        u->reason = R_SIGNAL;
    else if (WEXITSTATUS(wstatus) == 0)
        u->reason = R_EXIT_SUCCESS;
    else
        u->reason = R_EXIT_FAILURE;
}

static bool schedule_restart(struct unit *u)
{
    int64_t now = mono_ms();
    if (u->window_start_ms == 0 || now - u->window_start_ms > RESTART_WINDOW_MS) {
        u->window_start_ms = now;
        u->window_attempts = 0;
    }
    u->window_attempts++;
    if (u->window_attempts > RESTART_WINDOW_MAX) {
        u->state = U_STOPPED;
        u->reason = R_RESTART_EXHAUSTED;
        log_err(u->log_fd, "%ds 内已重启 %u 次，判定 RESTART_EXHAUSTED，停止重启（视图 FAILED）",
                RESTART_WINDOW_MS / 1000, u->window_attempts - 1);
        return false;
    }
    u->state = U_STARTING;
    u->restart_at_ms = now + RESTART_DELAY_MS;
    log_msg(u->log_fd, "%dms 后重启（%ds 窗口内第 %u 次）", RESTART_DELAY_MS,
            RESTART_WINDOW_MS / 1000, u->window_attempts);
    return true;
}

static void land_unit(struct unit *u)
{
    u->kill_at_ms = -1;

    if (g_closing) {
        if (u->reason != R_STOP_TIMEOUT && u->reason != R_EXEC_FAILED && u->reason != R_START_FAILED)
            u->reason = R_SHUTDOWN;
        u->state = U_STOPPED;
    } else if (u->restart == RESTART_ALWAYS &&
               (u->reason == R_EXIT_FAILURE || u->reason == R_SIGNAL || u->reason == R_STOP_TIMEOUT ||
                u->reason == R_EXEC_FAILED || u->reason == R_START_FAILED)) {
        if (schedule_restart(u))
            return;
    } else {
        u->state = U_STOPPED;
    }

    log_msg(u->log_fd, "落 %s(%s)%s", state_name(u->state), reason_name(u->reason),
            unit_is_failed(u) ? "，视图 FAILED" : "");
}

void unit_on_exit(struct unit *u, int wstatus)
{
    pid_t pid = u->pid;
    u->pid = 0;
    u->main_gone = true;
    u->has_exit_status = false;

    if (WIFEXITED(wstatus) || WIFSIGNALED(wstatus))
        u->has_exit_status = true;

    if (WIFEXITED(wstatus)) {
        u->last_exit_status = WEXITSTATUS(wstatus);
        u->last_signal = 0;
        if (u->last_exit_status == 127 && u->reason != R_EXEC_FAILED)
            log_msg(u->log_fd, "退出码 127：通常是命令不存在或不可执行（走 /bin/sh，故不算 exec 失败）");
    } else if (WIFSIGNALED(wstatus)) {
        u->last_signal = WTERMSIG(wstatus);
        u->last_exit_status = 0;
    }

    bool killed = u->kill_sent; /* 先取样：下面清 kill_sent，判定要用旧值 */
    u->kill_sent = false;
    u->kill_at_ms = -1;
    fill_reason(u, wstatus, killed);

    if (group_alive(u->pgid)) {
        /* 主进程走了、整组没清空：不许落终态，也不许重启 */
        u->state = U_STOPPING;
        u->kill_at_ms = mono_ms() + u->stop_timeout_ms;
        log_msg(u->log_fd,
                "主进程 pid=%d 已退出（%s），但进程组 %d 仍有成员：停在 STOPPING 等清空，%dms 后 SIGKILL",
                (int)pid, reason_name(u->reason), (int)u->pgid, u->stop_timeout_ms);
        return;
    }

    log_msg(u->log_fd, "主进程 pid=%d 结束（%s），整组已清空", (int)pid, reason_name(u->reason));
    land_unit(u);
}

void unit_check_groups(void)
{
    for (int i = 0; i < g_unit_count; i++) {
        struct unit *u = &g_units[i];
        if (!u->main_gone || u->state != U_STOPPING)
            continue;
        if (group_alive(u->pgid))
            continue;
        log_msg(u->log_fd, "进程组 %d 已清空（%s）", (int)u->pgid, reason_name(u->reason));
        u->main_gone = false;
        u->pgid = 0;
        land_unit(u);
    }
}

/* 启动动作本身失败（fork/pipe/exec）之后：单元已经落 STOPPED(START_FAILED/EXEC_FAILED)，
 * 但 restart=always 的服务不该停在"一次 fork 失败就永久不跑"。此处统一补一次退避重试，
 * 并纳入同一套限流，避免变成忙等。 */
void unit_recover_after_start_failure(struct unit *u)
{
    if (g_closing || u->restart != RESTART_ALWAYS)
        return;
    if (u->reason != R_START_FAILED && u->reason != R_EXEC_FAILED)
        return;
    (void)schedule_restart(u);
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
            /* 不是受管单元的直接子进程；作为 PID 1 也要收尸，否则留僵尸 */
            log_msg(g_mgr_fd, "回收无主进程 pid=%d（非受管单元）", (int)pid);
        }
    }
    unit_check_groups();
    return reaped;
}
