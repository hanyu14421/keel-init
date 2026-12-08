/* keel-init 主循环：一个 signalfd + 一个 timerfd + 一个 epoll。
 * 刻意没有线程、没有子任务模型、没有回调链：状态由事件驱动，事件只有两个来源。 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <unistd.h>
#include "keel.h"

int g_mgr_fd = -1;

static void usage(FILE *out)
{
    fprintf(out,
            "keel-init " KEEL_VER " — 容器/PID 1 用的服务管理器（M1）\n"
            "用法：keel-init [选项]\n"
            "  --unit-dir=DIR       单元目录（默认 /etc/keel/units）\n"
            "  --log-dir=DIR        日志目录（默认 /var/log/keel）\n"
            "  --print-env          只打印环境检测结果后退出\n"
            "  --version            打印版本\n"
            "  -h, --help           本帮助\n");
}

static void arm_timer(int tfd)
{
    int64_t next = -1;
    for (int i = 0; i < g_unit_count; i++) {
        const struct unit *u = &g_units[i];
        int64_t cand = -1;
        if (u->restart_at_ms >= 0)
            cand = u->restart_at_ms;
        if (u->kill_at_ms >= 0 && (cand < 0 || u->kill_at_ms < cand))
            cand = u->kill_at_ms;
        if (cand >= 0 && (next < 0 || cand < next))
            next = cand;
    }
    if (g_closing && g_stop_deadline_ms >= 0 && (next < 0 || g_stop_deadline_ms < next))
        next = g_stop_deadline_ms;

    /* 有单元在等"进程组清空"时，清空不会产生 SIGCHLD（非 PID 1 模式下孤儿由系统 init 收尸），
     * 所以必须自己按短周期复核，否则只能等到下一个无关事件。 */
    for (int i = 0; i < g_unit_count; i++) {
        const struct unit *u = &g_units[i];
        if (u->main_gone && u->state == U_STOPPING) {
            int64_t poll = mono_ms() + 200;
            if (next < 0 || poll < next)
                next = poll;
        }
    }

    struct itimerspec its;
    memset(&its, 0, sizeof its);
    if (next >= 0) {
        int64_t now = mono_ms();
        int64_t delta = next > now ? next - now : 1;
        its.it_value.tv_sec = delta / 1000;
        its.it_value.tv_nsec = (delta % 1000) * 1000000;
    }
    timerfd_settime(tfd, 0, &its, NULL);
}

static void handle_deadlines(void)
{
    int64_t now = mono_ms();
    for (int i = 0; i < g_unit_count; i++) {
        struct unit *u = &g_units[i];

        if (u->restart_at_ms >= 0 && now >= u->restart_at_ms) {
            u->restart_at_ms = -1;
            if (u->state == U_STARTING && unit_start(u) < 0) {
                log_err(u->log_fd, "重启尝试失败，转入退避重试（限流同款）");
                unit_recover_after_start_failure(u);
            }
            continue;
        }

        if (u->kill_at_ms >= 0 && now >= u->kill_at_ms) {
            if (u->state != U_STOPPING) {
                u->kill_at_ms = -1;
                continue;
            }

            /* 主进程已退、只在等整组时：先复核是否其实已经空了（僵尸会让探测失真） */
            if (u->main_gone && !unit_group_alive(u)) {
                u->kill_at_ms = -1;
                unit_check_groups(); /* 已清空就当场落点，不再等下一个事件 */
                continue;
            }

            if (!u->kill_sent) {
                u->kill_sent = true;
                u->kill_at_ms = now + 2000;
                log_err(u->log_fd, "停止宽限期到，发 SIGKILL（整组 %d）", (int)u->pgid);
                unit_signal(u, SIGKILL);
            } else {
                /* 发过 SIGKILL 还清不掉（例如不可中断睡眠）：如实挂 quarantined */
                u->kill_at_ms = -1;
                u->quarantined = true;
                log_err(u->log_fd,
                        "SIGKILL 后进程组 %d 仍未清空：挂 quarantined（停在 STOPPING，如实记录）",
                        (int)u->pgid);
            }
        }
    }
}

static void begin_shutdown(int max_timeout_ms)
{
    g_closing = true;
    log_msg(g_mgr_fd, "收到终止信号，开始关机：%d 个单元等待停止", g_unit_count);

    for (int i = 0; i < g_unit_count; i++) {
        struct unit *u = &g_units[i];
        if (u->state == U_STOPPED)
            continue;
        if (u->state == U_STARTING)
            u->restart_at_ms = -1;
        u->reason = R_SHUTDOWN;
        unit_begin_stop(u);
    }

    /* 管理器自己的兜底：最坏情况（stop-timeout 用完还清不掉）也要有个上限 */
    g_stop_deadline_ms = mono_ms() + max_timeout_ms + 5000;
}

int main(int argc, char **argv)
{
    const char *unitdir = "/etc/keel/units";
    const char *logdir = "/var/log/keel";
    int max_timeout_ms = 0;

    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--unit-dir=", 11) == 0) {
            unitdir = argv[i] + 11;
        } else if (strncmp(argv[i], "--log-dir=", 10) == 0) {
            logdir = argv[i] + 10;
        } else if (strcmp(argv[i], "--print-env") == 0) {
            enum env_kind k = env_detect();
            printf("env=%s\nis_pid1=%s\n", env_name(k), env_is_pid1() ? "true" : "false");
            return 0;
        } else if (strcmp(argv[i], "--version") == 0) {
            printf("keel-init %s\n", KEEL_VER);
            return 0;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        } else {
            fprintf(stderr, "keel-init: 不认识的参数 %s\n", argv[i]);
            usage(stderr);
            return 2;
        }
    }

    g_mgr_fd = log_open(logdir, "keel-init");
    if (g_mgr_fd < 0) {
        fprintf(stderr, "keel-init: 打不开日志目录 %s\n", logdir);
        return 1;
    }

    enum env_kind env = env_detect();
    log_msg(g_mgr_fd, "启动 " KEEL_VER "：env=%s is_pid1=%s", env_name(env),
            env_is_pid1() ? "true" : "false");
    if (!env_is_pid1())
        log_msg(g_mgr_fd, "注意：当前不是 PID 1，孤儿进程不会被重新托付给我（能力受限，不谎报）");

    /* 先把信号拦住，之后只从 signalfd 读——不做异步 handler */
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGQUIT);
    sigaddset(&mask, SIGHUP);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0) {
        log_err(g_mgr_fd, "sigprocmask: %s", strerror(errno));
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);

    int sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    int epfd = epoll_create1(EPOLL_CLOEXEC);
    if (sfd < 0 || tfd < 0 || epfd < 0) {
        log_err(g_mgr_fd, "创建 eventfd 失败：%s", strerror(errno));
        return 1;
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof ev);
    ev.events = EPOLLIN;
    ev.data.fd = sfd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, sfd, &ev);
    ev.data.fd = tfd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, tfd, &ev);

    int loaded = units_load(unitdir, logdir);
    if (loaded < 0) {
        /* 配置缺失是错误，不是"没事可做"：不能让 PID 1 看起来正常退出 */
        log_err(g_mgr_fd, "单元目录 %s 不可用，退出码 1（缺配置不当作成功）", unitdir);
        log_close(g_mgr_fd);
        return 1;
    }
    log_msg(g_mgr_fd, "加载单元 %d 个（目录 %s）", loaded, unitdir);

    for (int i = 0; i < g_unit_count; i++) {
        struct unit *u = &g_units[i];
        if (u->stop_timeout_ms > max_timeout_ms)
            max_timeout_ms = u->stop_timeout_ms;
        if (unit_start(u) < 0) {
            log_err(g_mgr_fd, "单元 %s 首次启动失败（%s）", u->name, reason_name(u->reason));
            unit_recover_after_start_failure(u);
        }
    }

    int rc = 0;
    bool stop_reported = false;

    for (;;) {
        arm_timer(tfd);

        struct epoll_event out[8];
        int n = epoll_wait(epfd, out, 8, -1);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            log_err(g_mgr_fd, "epoll_wait: %s", strerror(errno));
            rc = 1;
            break;
        }

        for (int i = 0; i < n; i++) {
            if (out[i].data.fd == tfd) {
                uint64_t expirations;
                ssize_t r = read(tfd, &expirations, sizeof expirations);
                (void)r;
                handle_deadlines();
            } else if (out[i].data.fd == sfd) {
                struct signalfd_siginfo si;
                while (read(sfd, &si, sizeof si) == (ssize_t)sizeof si) {
                    int sig = (int)si.ssi_signo;
                    if (sig == SIGCHLD) {
                        /* 只靠 SIGCHLD 的到达触发收尸；真正的判断在 waitpid 里 */
                    } else if (sig == SIGHUP) {
                        log_msg(g_mgr_fd, "收到 SIGHUP：M1 不支持配置重载，忽略（不假装重载）");
                    } else {
                        if (!g_closing)
                            begin_shutdown(max_timeout_ms);
                    }
                }
            }
        }

        (void)reap_children();

        if (g_closing) {
            bool busy = false;
            for (int i = 0; i < g_unit_count; i++)
                if (g_units[i].state != U_STOPPED)
                    busy = true; /* quarantined 也仍是 STOPPING，所以这里自然算"没清空" */

            if (!busy) {
                if (!stop_reported) {
                    log_msg(g_mgr_fd, "全部单元已停止，退出");
                    stop_reported = true;
                }
                break;
            }
            if (g_stop_deadline_ms >= 0 && mono_ms() >= g_stop_deadline_ms) {
                log_err(g_mgr_fd, "关机总超时：仍有单元未清空，如实退出（不报干净）");
                rc = 1;
                break;
            }
        }
    }

    for (int i = 0; i < g_unit_count; i++)
        log_close(g_units[i].log_fd);
    log_close(g_mgr_fd);
    return rc;
}
