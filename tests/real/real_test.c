/*
 * R1-B：单进程真实生命周期。只测"一个 fork/exec 出来的进程"能不能被创建、被观测、
 * 被信号终止、被收尸，以及收尸的 ECHILD 该怎么分类。
 *
 * 边界（见 docs/RESOURCE-MODEL.md §7.1）：不测进程组整树排空、不接状态机、
 * 不改 is_settled() 语义。"单进程过了"不等于"进程组排空已解决"。
 *
 * 用法：real_test <svcprobe 路径>；截止时间由 KEEL_DEADLINE_MS 给（默认 5000）。
 * 不等固定 sleep：所有等待都是 poll/超时轮询 + 统一截止时间。
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { FD_NOTIFY = 3, FD_CMD = 4, FD_EXEC = 5 };

#define ARRAY_LEN(a) ((int)(sizeof (a) / sizeof (a)[0]))

static int g_fails;
static int g_checks;
static const char *g_probe;
static long g_deadline = 5000;

#define CHECK(c)                                                       \
    do {                                                               \
        g_checks++;                                                    \
        if (!(c)) {                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);        \
            g_fails++;                                                 \
        }                                                              \
    } while (0)

/* 一个我们观测的进程。has_status 只由 reap 写入，绝不靠猜。 */
struct proc {
    pid_t pid;
    int notify;  /* fd 3 读端 */
    int cmd;     /* fd 4 写端 */
    int execf;   /* fd 5 读端 */
    int exec_state; /* 0 未定，1 = 没有 exec 失败，2 = exec 失败 */
    int exec_errno;
    int registered; /* 是否已登记（RT-06 的第三种情形要区分） */
    int reaped_by_us;
    int has_status;
    int status;
};

static long now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long)ts.tv_sec * 1000L + (long)(ts.tv_nsec / 1000000L);
}

/* 1 = 可读，0 = 超时，-1 = 出错。 */
static int wait_readable(int fd, long ms)
{
    if (fd < 0) {
        return -1;
    }
    long end = now_ms() + ms;
    for (;;) {
        struct pollfd p;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;
        long left = end - now_ms();
        if (left < 0) {
            left = 0;
        }
        int r = poll(&p, 1, (int)left);
        if (r == 0) {
            return 0;
        }
        if (r > 0) {
            return 1;
        }
        if (errno != EINTR) {
            return -1;
        }
        /* poll 不随 SA_RESTART 重启：被 SIGCHLD 打断就按剩余时间重来。 */
    }
}

/* 1 = 读到一行（去掉换行），0 = EOF，-1 = 超时或出错。 */
static int read_line(int fd, char *buf, size_t cap)
{
    if (fd < 0 || cap < 2U) {
        return -1;
    }
    size_t used = 0U;
    long end = now_ms() + g_deadline;
    while (used + 1U < cap) {
        long left = end - now_ms();
        if (left <= 0) {
            return -1;
        }
        int rr = wait_readable(fd, left);
        if (rr < 0) {
            return -1;
        }
        if (rr == 0) {
            return -1;
        }
        ssize_t n = read(fd, buf + used, cap - 1U - used);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            buf[used] = '\0';
            return 0;
        }
        used += (size_t)n;
        if (memchr(buf, '\n', used) != NULL) {
            buf[used] = '\0';
            char *nl = strchr(buf, '\n');
            if (nl != NULL) {
                *nl = '\0';
            }
            return 1;
        }
    }
    return -1;
}

/* 子进程侧：把三条管道的端装到 3/4/5，再 exec svcprobe。
 * noreturn 是事实（exec 成功或 _exit），也让静态分析看到"这条路径到不了父进程代码"。 */
__attribute__((noreturn))
static void child_run(int np[2], int cp[2], int ep[2], const char *mode,
                      const char *extra)
{
    /* gcc-13 的 -fanalyzer 看不到 execv 会带走 3/4/5（非 CLOEXEC 的 fd 随 exec 转给 svcprobe），
       会把"转移"报成"泄漏"。只在装好 3/4/5 这一段屏蔽这一个检查，
       本文件其它 fd 仍受它约束；父进程侧的 fd 一条不许屏蔽。
       这是**有明确理由的例外**，不是遇到 fd 告警的通用处理方式：
       一旦这段移交逻辑变了（换成传 fd 号、改成 CLOEXEC、或不再 exec），
       必须重新审查这条屏蔽是否仍然必要，必要时直接删掉。 */
    int keep[3];
    keep[0] = np[1];
    keep[1] = cp[0];
    keep[2] = ep[1];
    for (int i = 0; i < 3; i++) {
        int t = fcntl(keep[i], F_DUPFD, 10);
        if (t < 0) {
            _exit(126);
        }
        keep[i] = t;
    }
#if defined(__GNUC__) && !defined(__clang__) && (__GNUC__ >= 12)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-fd-leak"
#endif
    for (int i = 0; i < 3; i++) {
        if (dup2(keep[i], 3 + i) < 0) {
            _exit(126);
        }
    }
#if defined(__GNUC__) && !defined(__clang__) && (__GNUC__ >= 12)
#pragma GCC diagnostic pop
#endif
    /* 只关 3/4/5 以外的 fd：np[1]、cp[0] 这些原始号可能正好落在 3..5 上，
       而它们此刻已经是 3/4/5 的同一对象，关掉就等于把刚装好的管道关了。 */
    int all[9];
    all[0] = np[0];
    all[1] = np[1];
    all[2] = cp[0];
    all[3] = cp[1];
    all[4] = ep[0];
    all[5] = ep[1];
    all[6] = keep[0];
    all[7] = keep[1];
    all[8] = keep[2];
    for (int i = 0; i < 9; i++) {
        if (all[i] > 5) {
            close(all[i]);
        }
    }

    char path[4096];
    char mbuf[64];
    char xbuf[64];
    snprintf(path, sizeof path, "%s", g_probe);
    snprintf(mbuf, sizeof mbuf, "%s", mode);
    snprintf(xbuf, sizeof xbuf, "%s", extra != NULL ? extra : "");
    char *av[4];
    int k = 0;
    av[k++] = path;
    av[k++] = mbuf;
    if (extra != NULL) {
        av[k++] = xbuf;
    }
    av[k] = NULL;
    execv(path, av);

    /* exec 失败：只有这一次机会报给 fd 5。 */
    int e = errno;
    int fl = fcntl(FD_EXEC, F_GETFD);
    if (fl >= 0) {
        (void)fcntl(FD_EXEC, F_SETFD, fl | FD_CLOEXEC);
    }
    char b[64];
    int n = snprintf(b, sizeof b, "EXECFAIL %d\n", e);
    if (n > 0) {
        (void)!write(FD_EXEC, b, (size_t)n);
    }
    _exit(127);
}

static int spawn(struct proc *p, const char *mode, const char *extra)
{
    int np[2] = { -1, -1 };
    int cp[2] = { -1, -1 };
    int ep[2] = { -1, -1 };
    memset(p, 0, sizeof *p);
    p->notify = -1;
    p->cmd = -1;
    p->execf = -1;
    /* 逐条建，任一条失败要把已建好的关掉：半途 return 会漏 fd。 */
    if (pipe(np) != 0) {
        return -1;
    }
    if (pipe(cp) != 0) {
        close(np[0]);
        close(np[1]);
        return -1;
    }
    if (pipe(ep) != 0) {
        close(np[0]);
        close(np[1]);
        close(cp[0]);
        close(cp[1]);
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(np[0]);
        close(np[1]);
        close(cp[0]);
        close(cp[1]);
        close(ep[0]);
        close(ep[1]);
        return -1;
    }
    if (pid == 0) {
        child_run(np, cp, ep, mode, extra);
    }
    close(np[1]);
    close(cp[0]);
    close(ep[1]);
    p->pid = pid;
    p->notify = np[0];
    p->cmd = cp[1];
    p->execf = ep[0];
    p->registered = 1;
    p->exec_state = 0;
    return 0;
}

/* fd 5 上出现 EOF = 到此没有 exec 失败；出现 EXECFAIL = 失败。 */
static void await_exec(struct proc *p)
{
    char buf[64];
    int r = read_line(p->execf, buf, sizeof buf);
    if (r == 0) {
        p->exec_state = 1;
        return;
    }
    if (r > 0 && strncmp(buf, "EXECFAIL", 8) == 0) {
        p->exec_state = 2;
        char *endp = NULL;
        long v = strtol(buf + 9, &endp, 10);
        p->exec_errno = (int)v;
        return;
    }
    printf("  fd5 既不是 EOF 也不是 EXECFAIL: r=%d buf=%s\n", r, buf);
    p->exec_state = 3;
}

static int await_ready(struct proc *p, long *child_pid_out)
{
    char buf[64];
    if (read_line(p->notify, buf, sizeof buf) <= 0) {
        return -1;
    }
    if (strncmp(buf, "READY ", 6) != 0) {
        printf("  期望 READY，收到: %s\n", buf);
        return -1;
    }
    if (child_pid_out != NULL) {
        *child_pid_out = strtol(buf + 6, NULL, 10);
    }
    return 0;
}

/* 显式轮询 + 统一截止时间；返回 1 = 收到，0 = 超时（意味着进程还活着），-1 = 出错。 */
static int reap(struct proc *p, long ms)
{
    long end = now_ms() + ms;
    while (now_ms() <= end) {
        int st = 0;
        pid_t r = waitpid(p->pid, &st, WNOHANG);
        if (r == p->pid) {
            p->status = st;
            p->has_status = 1;
            p->reaped_by_us = 1;
            return 1;
        }
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        struct timespec ts = { 0, 2000000L };
        (void)nanosleep(&ts, NULL);
    }
    return 0;
}

static void close_proc(struct proc *p)
{
    if (p->notify >= 0) {
        close(p->notify);
        p->notify = -1;
    }
    if (p->cmd >= 0) {
        close(p->cmd);
        p->cmd = -1;
    }
    if (p->execf >= 0) {
        close(p->execf);
        p->execf = -1;
    }
}

/* ---------- RT-06：ECHILD 三分类 ---------- */

enum echild_class {
    EC_EXPECTED = 0,   /* 已由本管理器成功收尸，再次查询 → 预期无子进程 */
    EC_ACCOUNTING = 1, /* 被别的代码提前收走 → 资源所有权账目错误 */
    EC_OWNERSHIP = 2   /* 从未创建/登记该 PID 却收尸 → 归属错误 */
};

static const char *ec_name(enum echild_class c)
{
    switch (c) {
    case EC_EXPECTED:
        return "EXPECTED_NO_CHILD";
    case EC_ACCOUNTING:
        return "ACCOUNTING_ERROR";
    case EC_OWNERSHIP:
        return "OWNERSHIP_ERROR";
    }
    return "UNKNOWN";
}

/* 顺序有讲究：账本里没有这条，就不该由我们收；哪怕内核把尸体交给我们，
 * 那也是"拿了不属于自己的东西"，先判归属，再谈是不是预期内。 */
static enum echild_class classify_echild(int registered, int reaped_by_manager,
                                        int reaped_elsewhere)
{
    if (!registered) {
        return EC_OWNERSHIP;
    }
    if (reaped_by_manager) {
        return EC_EXPECTED;
    }
    if (reaped_elsewhere) {
        return EC_ACCOUNTING;
    }
    return EC_ACCOUNTING;
}

/* RT-06 第二种情形的道具：另一个"收尸人"。 */
static volatile sig_atomic_t g_handler_reaped;
static int g_reap_pipe_w = -1;

static void on_sigchld(int sig)
{
    (void)sig;
    int st = 0;
    pid_t r = waitpid(-1, &st, WNOHANG);
    if (r > 0) {
        g_handler_reaped = 1;
        if (g_reap_pipe_w >= 0) {
            const char one = 'x';
            (void)!write(g_reap_pipe_w, &one, 1);
        }
    }
}

/* ---------- 场景 ---------- */

static void rt01_ok(void)
{
    printf("RT-01 ok：启动 → READY → 收尸 exit 0\n");
    struct proc p;
    CHECK(spawn(&p, "ok", NULL) == 0);
    await_exec(&p);
    CHECK(p.exec_state == 1);
    CHECK(await_ready(&p, NULL) == 0);

    /* 收尸之前：进程存在（活或僵尸），且我们手里没有任何退出证据。 */
    CHECK(p.has_status == 0);
    CHECK(kill(p.pid, 0) == 0 || errno == EPERM);

    CHECK(reap(&p, g_deadline) == 1);
    CHECK(WIFEXITED(p.status));
    CHECK(WEXITSTATUS(p.status) == 0);
    /* 退出码进 8..15 位：整字等于 code<<8，低 7 位是信号位且为 0。 */
    CHECK((p.status & 0xFF) == 0);
    CHECK(((p.status >> 8) & 0xFF) == 0);
    close_proc(&p);
}

static void rt02_exit_code(void)
{
    printf("RT-02 exit-code 7：退出码写进 8..15 位\n");
    struct proc p;
    CHECK(spawn(&p, "exit-code", "7") == 0);
    await_exec(&p);
    CHECK(p.exec_state == 1);
    CHECK(await_ready(&p, NULL) == 0);
    CHECK(reap(&p, g_deadline) == 1);
    CHECK(WIFEXITED(p.status));
    CHECK(WEXITSTATUS(p.status) == 7);
    CHECK(((p.status >> 8) & 0xFF) == 7);
    CHECK((p.status & 0xFF) == 0);
    close_proc(&p);
}

static void rt03_exec_fail(void)
{
    printf("RT-03 exec-fail：fd 5 报失败，不等退出码\n");
    struct proc p;
    CHECK(spawn(&p, "exec-fail", NULL) == 0);
    await_exec(&p);
    /* 关键：这一点上进程还没被收尸，失败结论只能来自 fd 5。 */
    CHECK(p.exec_state == 2);
    CHECK(p.exec_errno == ENOENT);
    CHECK(p.has_status == 0);
    CHECK(reap(&p, g_deadline) == 1);
    CHECK(WIFEXITED(p.status));
    CHECK(WEXITSTATUS(p.status) == 127);
    close_proc(&p);
}

static void rt04_term(void)
{
    printf("RT-04 sleep + SIGTERM（单 PID；整组形式留 R1-C）\n");
    struct proc p;
    CHECK(spawn(&p, "sleep", NULL) == 0);
    await_exec(&p);
    long reported = -1;
    CHECK(await_ready(&p, &reported) == 0);
    CHECK(reported == (long)p.pid);

    CHECK(reap(&p, 0) == 0); /* 此刻还没退出：收不到，说明之前没有伪造退出证据 */
    CHECK(p.has_status == 0);
    CHECK(kill(p.pid, SIGTERM) == 0);
    CHECK(reap(&p, g_deadline) == 1);
    CHECK(WIFSIGNALED(p.status));
    CHECK(WTERMSIG(p.status) == SIGTERM);
    close_proc(&p);
}

static void rt05_ignore_term(void)
{
    printf("RT-05 ignore-term + TERM 不动 → 期限后 KILL\n");
    struct proc p;
    CHECK(spawn(&p, "ignore-term", NULL) == 0);
    await_exec(&p);
    CHECK(p.exec_state == 1);
    CHECK(await_ready(&p, NULL) == 0);

    CHECK(kill(p.pid, SIGTERM) == 0);
    CHECK(reap(&p, g_deadline) == 0); /* TERM 打不动，不许提前宣称已停 */
    CHECK(p.has_status == 0);
    CHECK(kill(p.pid, 0) == 0 || errno == EPERM);
    CHECK(kill(p.pid, SIGKILL) == 0);
    CHECK(reap(&p, g_deadline) == 1);
    CHECK(WIFSIGNALED(p.status));
    CHECK(WTERMSIG(p.status) == SIGKILL);
    close_proc(&p);
}

static void rt06_echild(void)
{
    printf("RT-06 ECHILD 三分\n");

    /* ① 已由我们成功收尸，再查 → EXPECTED_NO_CHILD */
    struct proc p;
    CHECK(spawn(&p, "ok", NULL) == 0);
    await_exec(&p);
    CHECK(await_ready(&p, NULL) == 0);
    CHECK(reap(&p, g_deadline) == 1);
    int st = 0;
    errno = 0;
    pid_t again = waitpid(p.pid, &st, WNOHANG);
    CHECK(again == -1);
    CHECK(errno == ECHILD);
    enum echild_class c1 = classify_echild(p.registered, p.reaped_by_us, 0);
    printf("  ① %s\n", ec_name(c1));
    CHECK(c1 == EC_EXPECTED);
    close_proc(&p);

    /* ② 被别人提前收走 → ACCOUNTING_ERROR */
    int rp[2];
    CHECK(pipe(rp) == 0);
    g_reap_pipe_w = rp[1];
    g_handler_reaped = 0;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigchld;
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    CHECK(sigaction(SIGCHLD, &sa, NULL) == 0);

    struct proc q;
    CHECK(spawn(&q, "ok", NULL) == 0);
    await_exec(&q);
    CHECK(await_ready(&q, NULL) == 0);
    char one = 0;
    int rr = wait_readable(rp[0], g_deadline); /* 有截止时间：等不到就是这条构造没成立 */
    CHECK(rr == 1);
    if (rr == 1) {
        CHECK(read(rp[0], &one, 1) == 1); /* 别的收尸人已经动手了 */
    }
    CHECK(g_handler_reaped == 1);
    CHECK(q.has_status == 0);         /* 我们没记到任何收尸 */
    errno = 0;
    pid_t lost = waitpid(q.pid, &st, WNOHANG);
    CHECK(lost == -1);
    CHECK(errno == ECHILD);
    enum echild_class c2 = classify_echild(q.registered, q.reaped_by_us, 1);
    printf("  ② %s\n", ec_name(c2));
    CHECK(c2 == EC_ACCOUNTING);
    close_proc(&q);

    struct sigaction dfl;
    memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    CHECK(sigaction(SIGCHLD, &dfl, NULL) == 0);
    close(rp[0]);
    close(rp[1]);
    g_reap_pipe_w = -1;

    /* ③ 真实子进程、确属本进程，但账本里故意不登记 → OWNERSHIP_ERROR
     * （原来拿一个不存在的 PID 测，只能证明 waitpid 对非子进程返回 ECHILD，不说明归属问题。） */
    int xp[2];
    CHECK(pipe(xp) == 0);
    pid_t raw = fork();
    if (raw == 0) { /* 子进程：只发一个字节再退，证明"确实已退出" */
        close(xp[0]);
        char x = 'x';
        (void)!write(xp[1], &x, 1);
        _exit(0);
    }
    if (raw <= 0) { /* fork 失败：先把管道两端关掉，避免失败路径泄漏 fd */
        close(xp[0]);
        close(xp[1]);
    }
    CHECK(raw > 0); /* 断言只在父进程里做（子进程已在上面的分支 _exit） */
    if (raw <= 0) {
        return;
    }
    close(xp[1]);
    CHECK(wait_readable(xp[0], g_deadline) == 1); /* 子进程确已退出（写端已关） */
    char rb[8];
    CHECK(read(xp[0], rb, sizeof rb) >= 0);
    close(xp[0]);

    struct proc un;
    memset(&un, 0, sizeof un);
    un.pid = raw;
    un.notify = -1;
    un.cmd = -1;
    un.execf = -1;
    un.registered = 0; /* 故意不登记 */
    int got = reap(&un, g_deadline);
    CHECK(got == 1); /* 内核允许我们收这个真实子进程 */
    CHECK(WIFEXITED(un.status));
    CHECK(WEXITSTATUS(un.status) == 0);
    enum echild_class c3 = classify_echild(un.registered, un.reaped_by_us, 0);
    printf("  ③ %s（内核允许收尸，但账本没登记）\n", ec_name(c3));
    CHECK(c3 == EC_OWNERSHIP);
}

static void watchdog(int sig)
{
    (void)sig;
    const char msg[] = "WATCHDOG: real_test 卡在某一步（见上一条 RT 标题）\n";
    (void)!write(1, msg, sizeof msg - 1U);
    _exit(99);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0U);
    struct sigaction wa;
    memset(&wa, 0, sizeof wa);
    wa.sa_handler = watchdog;
    if (sigaction(SIGALRM, &wa, NULL) == 0) {
        (void)alarm(40); /* 总看门狗：任何等待都有截止时间，这里只兜底 */
    }
    if (argc < 2) {
        fprintf(stderr, "用法: real_test <svcprobe 路径>\n");
        return 2;
    }
    g_probe = argv[1];
    const char *dm = getenv("KEEL_DEADLINE_MS");
    if (dm != NULL) {
        long v = strtol(dm, NULL, 10);
        if (v >= 500 && v <= 60000) {
            g_deadline = v;
        }
    }
    printf("real_test: probe=%s deadline=%ldms\n", g_probe, g_deadline);

    rt01_ok();
    rt02_exit_code();
    rt03_exec_fail();
    rt04_term();
    rt05_ignore_term();
    rt06_echild();

    printf("real_test: %d 项断言，失败 %d 项\n", g_checks, g_fails);
    printf("口径：只覆盖单进程的创建/退出/信号/收尸；进程组排空与资源所有权未验证。\n");
    return g_fails == 0 ? 0 : 1;
}
