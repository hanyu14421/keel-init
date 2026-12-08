/* keel-init — 共享定义。只放类型与跨模块接口，不放实现。 */
#ifndef KEEL_H
#define KEEL_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#define KEEL_VER "0.1.0-m1"

#define UNIT_NAME_MAX 64
#define UNIT_CMD_MAX 512
#define UNIT_PATH_MAX 256
#define MAX_UNITS 64

enum restart_mode { RESTART_NO = 0, RESTART_ALWAYS = 1 };

/* 存储四态：STOPPED / STARTING / RUNNING / STOPPING。
 * FAILED 是 STOPPED 的派生视图，不占枚举值（docs/STATE.md 第 1 节）。 */
enum unit_state { U_STOPPED = 0, U_STARTING = 1, U_RUNNING = 2, U_STOPPING = 3 };

enum stop_reason {
    R_NONE = 0,          /* 还没停过 */
    R_EXIT_SUCCESS,      /* 退出码 0 */
    R_EXIT_FAILURE,      /* 非 0 退出码 */
    R_SIGNAL,            /* 被信号杀死 */
    R_EXEC_FAILED,       /* exec 失败（exec 系统调用本身失败） */
    R_START_FAILED,      /* fork/pipe 等创建失败，进程根本没起来 */
    R_STOP_TIMEOUT,      /* 停止超时后才消失 */
    R_RESTART_EXHAUSTED, /* 重启次数超限，不再自动重启 */
    R_USER_STOP,         /* 管理器收到了终止信号 */
    R_SHUTDOWN,          /* 关机序列里被停 */
    R_REASON_MAX
};

struct unit {
    char name[UNIT_NAME_MAX];
    char command[UNIT_CMD_MAX];
    enum restart_mode restart;
    int stop_timeout_ms;

    enum unit_state state;
    pid_t pid;                 /* 主进程；0 表示主进程已不在 */
    pid_t pgid;                /* 本轮的服务进程组 = 首个子进程自己 setsid 后的 pid */
    bool main_gone;            /* 主进程已退出，但进程组可能还有成员 */
    bool quarantined;          /* 整组清不掉，挂在 STOPPING 上（不是第六态） */
    int log_fd;
    int64_t restart_at_ms;     /* STARTING(WAIT_RESTART) 的到期时刻，-1 表示无 */
    int64_t kill_at_ms;        /* STOPPING 里 SIGKILL 的到期时刻，-1 表示无 */
    bool kill_sent;            /* 本轮是否已经发过 SIGKILL（决定终态成因为 STOP_TIMEOUT） */
    unsigned attempts;         /* 本次运行已启动过的次数 */
    int64_t window_start_ms;   /* 重启限流窗口起点 */
    unsigned window_attempts;  /* 窗口内已重启次数 */
    enum stop_reason reason;   /* 上一次落终态的成因 */
    bool has_exit_status;
    int last_exit_status;      /* 真实 wait 状态里的退出码 */
    int last_signal;           /* 真实 wait 状态里的信号 */
    int last_exec_error;       /* exec 系统调用失败时的 errno（未经真实退出，故与上面两项分开） */
};

extern struct unit g_units[MAX_UNITS];
extern int g_unit_count;
extern bool g_closing;
extern int64_t g_stop_deadline_ms;
extern int g_mgr_fd;

/* time.c */
int64_t mono_ms(void);
int64_t now_ms(void);

/* log.c */
int log_open(const char *dir, const char *name);
void log_close(int fd);
void log_msg(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void log_err(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* env.c */
enum env_kind { ENV_BARE_METAL = 0, ENV_CONTAINER = 1 };
enum env_kind env_detect(void);
const char *env_name(enum env_kind k);
bool env_is_pid1(void);

/* unit.c */
int units_load(const char *dir, const char *logdir);
struct unit *unit_by_pid(pid_t pid);
struct unit *unit_by_name(const char *name);
const char *state_name(enum unit_state s);
const char *reason_name(enum stop_reason r);
bool unit_is_failed(const struct unit *u);
bool unit_group_alive(const struct unit *u);

/* proc.c */
int unit_start(struct unit *u);
void unit_signal(struct unit *u, int sig);
void unit_begin_stop(struct unit *u);
void unit_on_exit(struct unit *u, int wstatus);
int reap_children(void);
void unit_check_groups(void);
void unit_recover_after_start_failure(struct unit *u);

#endif /* KEEL_H */
