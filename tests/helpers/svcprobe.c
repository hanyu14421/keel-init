/*
 * svcprobe —— R1-B 的测试替身进程。
 *
 * 它只做"进程与管道"的事：向测试侧汇报自己的状态、按命令退出。
 * 不 include 状态机、不做收尸、不判定任何结论 —— 判定全在 tests/real/real_test.c。
 *
 * 通道（测试侧 fork 后 dup2 到固定编号）：
 *   fd 3 = 通知管道写端（子 → 测试）："READY <pid>\n"、"EXECFAIL <errno>\n"
 *   fd 4 = 命令管道读端（测试 → 子）：任意一行即"罢手"，读到 EOF 同样退出
 *   fd 5 = exec 报告管道写端（子 → 测试）
 *
 * fd 5 的约定（这是 R1-B 唯一要验证的握手）：
 *   普通模式在本进程启动时就 close(fd 5)：测试侧读到 EOF 即"到这里没有发生 exec 失败"。
 *   exec-fail 模式先把 fd 5 设 FD_CLOEXEC，再去 execv 一个不存在的路径：
 *     exec 成功 → 内核关掉 fd 5 → 测试侧读到 EOF；
 *     exec 失败 → fd 5 仍开着 → 写 "EXECFAIL <errno>" 后 _exit(127)。
 *   所以"EOF 还是数据"就是成败判据，不许用退出码猜。
 *
 * 用法：svcprobe <mode> [arg]
 *   ok          记 READY 后 _exit(0)
 *   exit-code n 记 READY 后 _exit(n)
 *   sleep       记 READY 后等 fd 4（TERM/KILL 用）
 *   ignore-term 先忽略 SIGTERM，再记 READY，再等 fd 4
 *   exec-fail   立刻 execv 一个不存在的路径，按上面的约定报失败
 *   flaky f n   在状态文件 f 里累加自己的第几次启动；前 n 次 READY 后 _exit(7)，
 *               之后 READY 后 _exit(0)。用来验证重启策略（退避、预算、撤销）
 *   flaky-orphan f n ms
 *               同 flaky，但前 n 次在退出前 fork 一个后代，后代睡 ms 后自己退出。
 *               主进程退出后进程组里仍有成员：用来验证"旧 attempt 没结算完，重启计划不能被丢掉"
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FD_NOTIFY 3
#define FD_CMD 4
#define FD_EXEC 5

/* 一次性写全，EINTR 重试；写不进去不是这里要判的事，静默放弃。 */
static void say(int fd, const char *s, size_t n)
{
    while (n > 0U) {
        ssize_t w = write(fd, s, n);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        s += (size_t)w;
        n -= (size_t)w;
    }
}

static void say_pid(int fd, const char *tag)
{
    char b[64];
    long pid = (long)getpid();
    int n = snprintf(b, sizeof b, "%s %ld\n", tag, pid);
    if (n > 0 && (size_t)n < sizeof b) {
        say(fd, b, (size_t)n);
    }
}

/* 等测试侧下令：读 fd 4 一行或读到 EOF 都算"罢手"，不必区分。 */
static void wait_quit(void)
{
    char b[32];
    for (;;) {
        ssize_t r = read(FD_CMD, b, sizeof b);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            _exit(90);
        }
        _exit(0);
    }
}

static int run_exec_fail(void)
{
    /* 只有这一次 exec，成败靠 fd 5 告状：先把写端设为 CLOEXEC。 */
    int fl = fcntl(FD_EXEC, F_GETFD);
    if (fl < 0 || fcntl(FD_EXEC, F_SETFD, fl | FD_CLOEXEC) < 0) {
        _exit(126);
    }
    char path[] = "/nonexistent/keel-probe";
    char *av[] = { path, NULL };
    execv(path, av);
    int e = errno;
    char b[64];
    int n = snprintf(b, sizeof b, "EXECFAIL %d\n", e);
    if (n > 0 && (size_t)n < sizeof b) {
        say(FD_EXEC, b, (size_t)n);
    }
    _exit(127);
}

int main(int argc, char **argv)
{
    const char *mode = (argc > 1) ? argv[1] : "ok";

    if (strcmp(mode, "exec-fail") == 0) {
        return run_exec_fail();
    }
    if (strcmp(mode, "flaky") == 0 || strcmp(mode, "flaky-orphan") == 0) {
        long fail_times = (argc > 3) ? strtol(argv[3], NULL, 10) : 0;
        long child_ms = (argc > 4) ? strtol(argv[4], NULL, 10) : 300;
        int fd = open(argv[2], O_RDWR | O_CREAT, 0600);
        if (fd < 0) {
            _exit(124);
        }
        char b[32];
        memset(b, 0, sizeof b);
        ssize_t r = read(fd, b, sizeof b - 1);
        long n = (r > 0) ? strtol(b, NULL, 10) : 0;
        n++;
        char w[32];
        int len = snprintf(w, sizeof w, "%ld", n);
        if (len > 0 && (size_t)len < sizeof w) {
            if (lseek(fd, 0, SEEK_SET) == 0) {
                say(fd, w, (size_t)len);
            }
        }
        (void)close(fd);
        int orphan = 0;
        if (n <= fail_times && strcmp(mode, "flaky-orphan") == 0) {
            /* 后代留在同一进程组里：主进程退了它还在，组就不空。 */
            /* 后代必须忽略 TERM（清理驱动会先发 TERM），否则"退避到期时
             * 旧 attempt 仍有后代"这个前提就不成立。忽略要在 fork 之前装好：
             * 如果在子分支里才 signal()，TERM 可能抢在它之前到达。 */
            (void)signal(SIGTERM, SIG_IGN);
            pid_t c = fork();
            if (c == 0) {
                struct timespec ts;
                ts.tv_sec = child_ms / 1000;
                ts.tv_nsec = (child_ms % 1000) * 1000000L;
                (void)nanosleep(&ts, NULL);
                _exit(0);
            }
            if (c > 0)
                orphan = 1;
        }
        say_pid(FD_NOTIFY, "READY");
        (void)orphan;
        _exit(n <= fail_times ? 7 : 0);
    }
    /* 普通模式：到此没有 exec 失败，直接关掉报告端让测试侧读 EOF。 */
    (void)close(FD_EXEC);

    if (strcmp(mode, "ignore-term") == 0) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_IGN;
        if (sigaction(SIGTERM, &sa, NULL) != 0) {
            _exit(126);
        }
        say_pid(FD_NOTIFY, "READY");
        wait_quit();
    }
    if (strcmp(mode, "exit-code") == 0) {
        char b[16];
        if (argc > 2) {
            snprintf(b, sizeof b, "%s", argv[2]);
        } else {
            snprintf(b, sizeof b, "0");
        }
        int code = (int)strtol(b, NULL, 10);
        say_pid(FD_NOTIFY, "READY");
        _exit(code & 0xFF);
    }
    /* ok / sleep 走同一条：ok 记完 READY 就退，sleep 记完 READY 等命令。 */
    say_pid(FD_NOTIFY, "READY");
    if (strcmp(mode, "sleep") == 0) {
        wait_quit();
    }
    _exit(0);
}
