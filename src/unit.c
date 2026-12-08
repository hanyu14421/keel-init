/* 单元加载：只认 *.service，键集合在 M1 里刻意很小。
 * 未知键按"硬失败"处理——宁可拒绝加载，也不猜它的意思。 */
#define _GNU_SOURCE
#include <ctype.h>
#include <limits.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "keel.h"

struct unit g_units[MAX_UNITS];
int g_unit_count;
bool g_closing;
int64_t g_stop_deadline_ms;

const char *state_name(enum unit_state s)
{
    switch (s) {
    case U_STOPPED:  return "STOPPED";
    case U_STARTING: return "STARTING";
    case U_RUNNING:  return "RUNNING";
    case U_STOPPING: return "STOPPING";
    }
    return "?";
}

const char *reason_name(enum stop_reason r)
{
    switch (r) {
    case R_NONE:         return "-";
    case R_EXIT_SUCCESS: return "EXIT_SUCCESS";
    case R_EXIT_FAILURE: return "EXIT_FAILURE";
    case R_SIGNAL:       return "SIGNAL";
    case R_EXEC_FAILED:  return "EXEC_FAILED";
    case R_START_FAILED: return "START_FAILED";
    case R_STOP_TIMEOUT: return "STOP_TIMEOUT";
    case R_RESTART_EXHAUSTED: return "RESTART_EXHAUSTED";
    case R_USER_STOP:    return "USER_STOP";
    case R_SHUTDOWN:     return "SHUTDOWN";
    case R_REASON_MAX:   break;
    }
    return "?";
}

bool unit_is_failed(const struct unit *u)
{
    if (u->state != U_STOPPED)
        return false;
    switch (u->reason) {
    /* 失败集：state==STOPPED 且 reason 落在其中 → FAILED 视图为真 */
    case R_EXIT_FAILURE:
    case R_SIGNAL:
    case R_EXEC_FAILED:
    case R_START_FAILED:
    case R_STOP_TIMEOUT:
    case R_RESTART_EXHAUSTED:
        return true;
    case R_NONE:
    case R_EXIT_SUCCESS:
    case R_USER_STOP:
    case R_SHUTDOWN:
    case R_REASON_MAX:
        return false;
    }
    return false;
}

struct unit *unit_by_pid(pid_t pid)
{
    for (int i = 0; i < g_unit_count; i++)
        if (g_units[i].pid == pid)
            return &g_units[i];
    return NULL;
}

struct unit *unit_by_name(const char *name)
{
    for (int i = 0; i < g_unit_count; i++)
        if (strcmp(g_units[i].name, name) == 0)
            return &g_units[i];
    return NULL;
}

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s))
        s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        end--;
    *end = '\0';
    return s;
}

static void strip_quotes(char *s)
{
    size_t n = strlen(s);
    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') {
        memmove(s, s + 1, n - 2);
        s[n - 2] = '\0';
    }
}

/* "10s" / "500ms" / "10"（秒） → 毫秒。范围先行，再乘，避免有符号溢出。 */
static bool parse_timeout_ms(const char *v, int *out)
{
    errno = 0;
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (end == v || errno == ERANGE || n < 0)
        return false;

    long ms;
    if (strcmp(end, "ms") == 0)
        ms = n;
    else if (*end == '\0' || strcmp(end, "s") == 0) {
        if (n > (long)(INT_MAX / 1000))
            return false;
        ms = n * 1000;
    } else
        return false;

    if (ms > INT_MAX)
        return false;
    *out = (int)ms;
    return true;
}

static int load_one(const char *path, const char *name, const char *logdir, int mgr_fd)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        log_err(mgr_fd, "open %s: %s", path, strerror(errno));
        return -1;
    }

    struct unit u;
    memset(&u, 0, sizeof u);
    snprintf(u.name, sizeof u.name, "%s", name);
    u.restart = RESTART_NO;
    u.stop_timeout_ms = 10000;
    u.state = U_STOPPED;
    u.restart_at_ms = -1;
    u.kill_at_ms = -1;
    u.reason = R_NONE;
    bool have_command = false;

    char line[1024];
    int lineno = 0;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        char *s = trim(line);
        if (*s == '\0' || *s == '#' || *s == ';')
            continue;

        char *eq = strchr(s, '=');
        if (!eq) {
            log_err(mgr_fd, "%s:%d 不是 key=value，拒绝加载", name, lineno);
            fclose(f);
            return -1;
        }
        *eq = '\0';
        char *key = trim(s);
        char *val = trim(eq + 1);
        strip_quotes(val);

        if (strcmp(key, "command") == 0) {
            snprintf(u.command, sizeof u.command, "%s", val);
            have_command = true;
        } else if (strcmp(key, "description") == 0) {
            /* M1 只收下不展示 */
        } else if (strcmp(key, "restart") == 0) {
            if (strcmp(val, "no") == 0)
                u.restart = RESTART_NO;
            else if (strcmp(val, "always") == 0)
                u.restart = RESTART_ALWAYS;
            else {
                log_err(mgr_fd, "%s:%d restart 只认 no|always，收到 %s", name, lineno, val);
                fclose(f);
                return -1;
            }
        } else if (strcmp(key, "stop-timeout") == 0) {
            if (!parse_timeout_ms(val, &u.stop_timeout_ms)) {
                log_err(mgr_fd, "%s:%d stop-timeout 解析失败: %s", name, lineno, val);
                fclose(f);
                return -1;
            }
        } else {
            log_err(mgr_fd, "%s:%d 未知键 %s，拒绝加载（不猜它的意思）", name, lineno, key);
            fclose(f);
            return -1;
        }
    }
    fclose(f);

    if (!have_command) {
        log_err(mgr_fd, "%s 缺少 command，拒绝加载", name);
        return -1;
    }

    u.log_fd = log_open(logdir, name);
    if (u.log_fd < 0) {
        log_err(mgr_fd, "%s 无法打开日志，拒绝加载", name);
        return -1;
    }

    g_units[g_unit_count++] = u;
    return 0;
}

int units_load(const char *dir, const char *logdir)
{
    DIR *d = opendir(dir);
    if (!d) {
        fprintf(stderr, "keel-init: 打不开单元目录 %s: %s\n", dir, strerror(errno));
        return -1;
    }

    struct dirent *de;
    int loaded = 0;
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        if (n <= 8 || strcmp(de->d_name + n - 8, ".service") != 0)
            continue;
        if (g_unit_count >= MAX_UNITS) {
            fprintf(stderr, "keel-init: 单元数超过 %d，忽略 %s\n", MAX_UNITS, de->d_name);
            continue;
        }
        char path[UNIT_PATH_MAX + UNIT_NAME_MAX];
        snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
        char name[UNIT_NAME_MAX];
        snprintf(name, sizeof name, "%.*s", (int)(n - 8), de->d_name);
        if (load_one(path, name, logdir, 2) == 0)
            loaded++;
    }
    closedir(d);
    return loaded;
}
