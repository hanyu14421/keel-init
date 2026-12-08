/*
 * rt_test —— 阶段 1 真实运行时的端到端用例。
 *
 * 它验证的是"链"：真实事件源（SIGCHLD / 子进程 fd / 截止时间 / 外部请求）
 * → `keel_dispatch` → 状态与副作用标记 → 真实信号与 spawn。判定全部在测试侧，
 * 运行时只负责按事实投事件，不替测试下结论。
 *
 * 边界（本阶段不证明的事）：
 *   - 不证明进程组整树已排空（无 cgroup、无 subreaper）；
 *   - 不证明后代逃逸可被追到；
 *   - 不证明重启策略与依赖图（阶段 2）。
 *
 * 用法：rt_test <svcprobe 路径>
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "keel_runtime.h"

static int g_pass;
static int g_fail;

/* 运行时轨迹：用内存流接住，测试靠"轨迹里出现过什么"判链路，不靠轮询撞帧。
 * 单次 run 可能在一瞬间跑完多步，靠外部 read 状态会漏掉中间帧。 */
static FILE *g_log;
static char *g_buf;
static size_t g_len;

static void log_open(void)
{
    g_log = open_memstream(&g_buf, &g_len);
    if (g_log == NULL) {
        (void)fprintf(stderr, "open_memstream 失败\n");
        exit(2);
    }
}

static size_t log_mark(void)
{
    (void)fflush(g_log);
    return g_len;
}

/* 从 mark 之后找过 pattern 没有。 */
static bool log_has(size_t mark, const char *pattern)
{
    (void)fflush(g_log);
    if (g_len <= mark)
        return false;
    return strstr(g_buf + mark, pattern) != NULL;
}

/* 轨迹断言失败时把这一段原样打到 stderr：
 * "为什么没出现这一帧"必须看真轨迹，不能猜。 */
static void dump_since(size_t mark)
{
    (void)fflush(g_log);
    if (g_len <= mark)
        return;
    (void)fprintf(stderr, "--- trace since mark ---\n%.*s\n", (int)(g_len - mark),
                  g_buf + mark);
}

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (cond) {                                                            \
            g_pass++;                                                          \
        } else {                                                               \
            g_fail++;                                                          \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,      \
                          #cond);                                              \
        }                                                                      \
    } while (0)

static uint64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}

static const keel_rt_unit *unit(const keel_rt *rt, const char *name)
{
    int i = keel_rt_find(rt, name);
    return i < 0 ? NULL : &rt->units[i];
}

static bool is_settled_or_stopped(const keel_rt_unit *u)
{
    return u->sm.st == KEEL_STOPPED ||
           (u->sm.st == KEEL_FAILED && u->sm.sub == KEEL_SETTLED);
}

/* ---------- 场景 ---------- */

/* RT-11：oneshot 正常退出 → RUNNING → STOPPED（READY 真的走了 notify 通道）。 */
static void rt11(char *probe)
{
    char mode[] = "ok";
    char *argv[] = { probe, mode, NULL };
    keel_rt_spec sp[] = { { .name = "a", .argv = argv, .oneshot = true } };
    keel_rt rt;
    size_t mark = log_mark();
    CHECK(keel_rt_init(&rt, sp, 1, g_log) == 0);
    CHECK(keel_rt_start(&rt, "a") == 0);

    const keel_rt_unit *u = unit(&rt, "a");
    CHECK(u != NULL);
    if (u == NULL) {
        keel_rt_close(&rt);
        return;
    }
    uint64_t end = now_ms() + 3000;
    while (now_ms() < end && !is_settled_or_stopped(u))
        (void)keel_rt_run(&rt, 20);
    /* 轨迹必须能看出整条链：EXEC 握手成功 → WAIT_READY → RUNNING → 退出 */
    if (!log_has(mark, "STARTING(WAIT_READY)"))
        dump_since(mark);
    CHECK(log_has(mark, "STARTING(WAIT_READY)"));
    CHECK(log_has(mark, "RUNNING(-)"));
    CHECK(u->ready_seen);
    CHECK(u->sm.st == KEEL_STOPPED);
    CHECK(u->sm.cause == KEEL_CAUSE_EXIT_SUCCESS); /* oneshot 正常终局 */
    CHECK(u->had_procs);
    keel_rt_close(&rt);
}

/* RT-12：非 0 退出 → FAILED(EXIT_FAILURE, SETTLED)，check 码 3。 */
static void rt12(char *probe)
{
    char m1[] = "exit-code";
    char m2[] = "3";
    char *argv[] = { probe, m1, m2, NULL };
    keel_rt_spec sp[] = { { .name = "b", .argv = argv } };
    keel_rt rt;
    CHECK(keel_rt_init(&rt, sp, 1, g_log) == 0);
    CHECK(keel_rt_run(&rt, 0) == 0); /* 还没启动：全部已经是终态 */
    CHECK(keel_rt_start(&rt, "b") == 0);
    const keel_rt_unit *u = unit(&rt, "b");
    CHECK(u != NULL);
    if (u == NULL) {
        keel_rt_close(&rt);
        return;
    }
    uint64_t end = now_ms() + 3000;
    while (now_ms() < end && !is_settled_or_stopped(u))
        (void)keel_rt_run(&rt, 20);

    CHECK(u->sm.st == KEEL_FAILED);
    CHECK(u->sm.sub == KEEL_SETTLED);
    CHECK(u->sm.cause == KEEL_CAUSE_EXIT_FAILURE);
    CHECK(u->sm.has_exit_status);
    CHECK(((u->sm.exit_status >> 8) & 0xff) == 3);
    CHECK(keel_check_code(&u->sm) == 3);
    keel_rt_close(&rt);
}

/* RT-13：exec 失败 → 从未有进程，FAILED(EXEC_FAILED, SETTLED)。
 * 注意：这里必须让 argv[0] 本身不存在。svcprobe 的 exec-fail 模式是"被直接 exec 的探针
 * 自己再 exec 一个坏路径"，走运行时这条路时第一次 exec 是成功的，语义上属于
 * "服务起来了、随后以 127 退出"，不构成 exec 失败。 */
static void rt13(char *probe)
{
    (void)probe;
    char bad[] = "/nonexistent/keel-rt-probe";
    char *argv[] = { bad, NULL };
    keel_rt_spec sp[] = { { .name = "c", .argv = argv } };
    keel_rt rt;
    CHECK(keel_rt_init(&rt, sp, 1, g_log) == 0);
    CHECK(keel_rt_start(&rt, "c") == 0);
    const keel_rt_unit *u = unit(&rt, "c");
    CHECK(u != NULL);
    if (u == NULL) {
        keel_rt_close(&rt);
        return;
    }
    uint64_t end = now_ms() + 3000;
    while (now_ms() < end && !is_settled_or_stopped(u))
        (void)keel_rt_run(&rt, 20);

    CHECK(u->sm.st == KEEL_FAILED);
    CHECK(u->sm.sub == KEEL_SETTLED);
    CHECK(u->sm.cause == KEEL_CAUSE_EXEC_FAILED);
    CHECK(u->sm.clear == KEEL_CLEAR_OK);
    CHECK(!u->had_procs); /* 从未成功 exec：不许产生 PROCS_GONE 的依据 */
    CHECK(u->pid == 0);
    keel_rt_close(&rt);
}

/* RT-14：运行中收到停止请求 → TERM → 正常退出 → STOPPED(USER_STOP)。 */
static void rt14(char *probe)
{
    char mode[] = "sleep";
    char *argv[] = { probe, mode, NULL };
    keel_rt_spec sp[] = { { .name = "d", .argv = argv, .stop_grace_ms = 500U } };
    keel_rt rt;
    CHECK(keel_rt_init(&rt, sp, 1, g_log) == 0);
    CHECK(keel_rt_start(&rt, "d") == 0);
    const keel_rt_unit *u = unit(&rt, "d");
    CHECK(u != NULL);
    if (u == NULL) {
        keel_rt_close(&rt);
        return;
    }

    uint64_t end = now_ms() + 3000;
    while (now_ms() < end && u->sm.st != KEEL_RUNNING)
        (void)keel_rt_run(&rt, 20);
    CHECK(u->sm.st == KEEL_RUNNING);

    CHECK(keel_rt_stop(&rt, "d") == 0);
    CHECK(u->sm.st == KEEL_STOPPING);
    end = now_ms() + 3000;
    while (now_ms() < end && !is_settled_or_stopped(u))
        (void)keel_rt_run(&rt, 20);

    CHECK(u->sm.st == KEEL_STOPPED);
    CHECK(u->sm.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u->sm.clear == KEEL_CLEAR_OK);
    CHECK(u->term_sent);
    keel_rt_close(&rt);
}

/* RT-15：错误隔离——一个单元 exec 失败，另一个照常跑完，管理器不退出。 */
static void rt15(char *probe)
{
    char badpath[] = "/nonexistent/keel-rt-probe";
    char mgood[] = "ok";
    char *bad[] = { badpath, NULL };
    char *good[] = { probe, mgood, NULL };
    keel_rt_spec sp[] = { { .name = "bad", .argv = bad },
                          { .name = "good", .argv = good, .oneshot = true } };
    keel_rt rt;
    CHECK(keel_rt_init(&rt, sp, 2, g_log) == 0);
    CHECK(keel_rt_start(&rt, "bad") == 0);
    CHECK(keel_rt_start(&rt, "good") == 0);
    int r = keel_rt_run(&rt, 4000);

    CHECK(r == 0); /* 0 = 全部终结（管理端没有被单元的错误带走） */
    const keel_rt_unit *b = unit(&rt, "bad");
    const keel_rt_unit *g = unit(&rt, "good");
    CHECK(b != NULL);
    CHECK(g != NULL);
    if (b == NULL || g == NULL) {
        keel_rt_close(&rt);
        return;
    }
    CHECK(b->sm.st == KEEL_FAILED && b->sm.sub == KEEL_SETTLED);
    CHECK(b->sm.cause == KEEL_CAUSE_EXEC_FAILED);
    CHECK(g->sm.st == KEEL_STOPPED);
    keel_rt_close(&rt);
}

/* RT-16：启动超时——进程起来了但从没报 READY，超时进 FAILED 并收尾。 */
static void rt16(void)
{
    char path[] = "/bin/sleep";
    char arg[] = "1";
    char *argv[] = { path, arg, NULL };
    keel_rt_spec sp[] = { { .name = "slow", .argv = argv,
                            .start_timeout_ms = 300U, .stop_grace_ms = 300U } };
    keel_rt rt;
    CHECK(access("/bin/sleep", X_OK) == 0);
    CHECK(keel_rt_init(&rt, sp, 1, g_log) == 0);
    CHECK(keel_rt_start(&rt, "slow") == 0);
    const keel_rt_unit *u = unit(&rt, "slow");
    CHECK(u != NULL);
    if (u == NULL) {
        keel_rt_close(&rt);
        return;
    }

    uint64_t end = now_ms() + 4000;
    while (now_ms() < end && !is_settled_or_stopped(u))
        (void)keel_rt_run(&rt, 20);

    CHECK(u->sm.st == KEEL_FAILED);
    CHECK(u->sm.sub == KEEL_SETTLED);
    CHECK(u->sm.cause == KEEL_CAUSE_START_TIMEOUT);
    CHECK(u->sm.proc_exists == false);
    CHECK(u->sm.group_empty);
    CHECK(!u->ready_seen);
    keel_rt_close(&rt);
}

/* RT-17：忽略 TERM 的进程 → 宽限到点 KILL → 仍要收到 PROCS_GONE 才落 STOPPED。 */
static void rt17(char *probe)
{
    char mode[] = "ignore-term";
    char *argv[] = { probe, mode, NULL };
    keel_rt_spec sp[] = { { .name = "stubborn", .argv = argv,
                            .stop_grace_ms = 200U, .kill_wait_ms = 2000U } };
    keel_rt rt;
    CHECK(keel_rt_init(&rt, sp, 1, g_log) == 0);
    CHECK(keel_rt_start(&rt, "stubborn") == 0);
    const keel_rt_unit *u = unit(&rt, "stubborn");
    CHECK(u != NULL);
    if (u == NULL) {
        keel_rt_close(&rt);
        return;
    }

    uint64_t end = now_ms() + 3000;
    while (now_ms() < end && u->sm.st != KEEL_RUNNING)
        (void)keel_rt_run(&rt, 20);
    CHECK(u->sm.st == KEEL_RUNNING);

    CHECK(keel_rt_stop(&rt, "stubborn") == 0);
    end = now_ms() + 4000;
    while (now_ms() < end && !is_settled_or_stopped(u))
        (void)keel_rt_run(&rt, 20);

    CHECK(u->term_sent);
    CHECK(u->kill_sent);
    CHECK(u->sm.st == KEEL_STOPPED);
    CHECK(u->sm.cause == KEEL_CAUSE_USER_STOP);
    CHECK(u->sm.clear == KEEL_CLEAR_OK);
    keel_rt_close(&rt);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        (void)fprintf(stderr, "用法: rt_test <svcprobe 路径>\n");
        return 2;
    }
    char *probe = argv[1];

    log_open();
    rt11(probe);
    rt12(probe);
    rt13(probe);
    rt14(probe);
    rt15(probe);
    rt16();
    rt17(probe);

    (void)fflush(g_log);
    (void)printf("rt_test: 通过 %d 项，失败 %d 项\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
