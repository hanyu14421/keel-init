/* 日志：每个单元一份纯文本、行式追加。轮转与限流留到 M2（见 docs/ 里日志那一节）。 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "keel.h"

static void write_line(int fd, const char *level, const char *fmt, va_list ap)
{
    if (fd < 0)
        return;

    char body[1024];
    vsnprintf(body, sizeof body, fmt, ap);

    char line[1200];
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    localtime_r(&ts.tv_sec, &tm);
    int n = snprintf(line, sizeof line, "%04d-%02d-%02dT%02d:%02d:%02d.%03ld keel[%s] %s\n",
                     tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                     tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000,
                     level, body);
    if (n < 0)
        return;
    if (n >= (int)sizeof line)
        n = (int)sizeof line - 1;
    ssize_t w = write(fd, line, (size_t)n);
    (void)w; /* 日志写失败不作为控制流：不让"日志满了"把服务管理器带崩 */
}

void log_msg(int fd, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    write_line(fd, "info", fmt, ap);
    va_end(ap);
}

void log_err(int fd, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    write_line(fd, "error", fmt, ap);
    va_end(ap);
}

int log_open(const char *dir, const char *name)
{
    char path[UNIT_PATH_MAX];
    snprintf(path, sizeof path, "%s", dir);
    /* 只在第一层需要建目录，M1 不做递归 */
    if (mkdir(path, 0755) < 0 && errno != EEXIST)
        return -1;

    snprintf(path, sizeof path, "%s/%s.log", dir, name);
    return open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
}

void log_close(int fd)
{
    if (fd >= 0)
        close(fd);
}
