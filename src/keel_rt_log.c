/* keel_rt_log.c — 运行时轨迹输出。只做格式化，不做判断：
 * 记什么由调用点决定，这里不改任何状态与事实。
 */
#include "keel_rt_internal.h"

#include <stdarg.h>
#include <stdio.h>

static const char *phase_str(keel_phase p)
{
    switch (p) {
    case KEEL_PHASE_NONE: return "-";
    case KEEL_PHASE_WAIT_DEPS: return "WAIT_DEPS";
    case KEEL_PHASE_EXEC: return "EXEC";
    case KEEL_PHASE_WAIT_READY: return "WAIT_READY";
    case KEEL_PHASE_WAIT_RESTART: return "WAIT_RESTART";
    }
    return "?";
}

void keel_rt_log(keel_rt *rt, const char *fmt, ...)
{
    if (rt == NULL || rt->log == NULL)
        return;
    va_list ap;
    va_start(ap, fmt);
    (void)vfprintf(rt->log, fmt, ap);
    va_end(ap);
    (void)fputc('\n', rt->log);
    (void)fflush(rt->log);
}

void keel_rt_log_state(keel_rt *rt, keel_rt_unit *u)
{
    if (u->sm.st == u->logged_st && u->sm.phase == u->logged_phase &&
        u->sm.attempt_gen == u->logged_gen)
        return;
    u->logged_st = u->sm.st;
    u->logged_phase = u->sm.phase;
    u->logged_gen = u->sm.attempt_gen;
    rt->transitions++;
    keel_rt_log(rt, "[%s] %s(%s) gen=%u cause=%s clear=%s sub=%s", u->name,
                keel_state_name(u->sm.st), phase_str(u->sm.phase),
                u->sm.attempt_gen, keel_cause_name(u->sm.cause),
                keel_clear_name(u->sm.clear), keel_sub_name(u->sm.sub));
}
