/* keel_rt_internal.h — 运行时内部接口（不对外发布）
 *
 * 拆文件只为可读性与行数上限：日志、spawn 各自独立，状态机与运行时的边界不变。
 * 三个实现件互相只共享这几件事：单调时钟、日志、spawn。
 */
#ifndef KEEL_RT_INTERNAL_H
#define KEEL_RT_INTERNAL_H

#include <stdint.h>
#include <time.h>

#include "keel_runtime.h"

static inline uint64_t keel_rt_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}

void keel_rt_log(keel_rt *rt, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* 状态/子阶段变化才记一条；同一帧重复投事件不会刷屏。 */
void keel_rt_log_state(keel_rt *rt, keel_rt_unit *u);

/* 装三条通道并 fork/exec。返回 0 成功，-1 失败（errno 已设，单元级错误）。 */
int keel_rt_spawn(keel_rt *rt, keel_rt_unit *u);

/* 投一条事件并执行副作用标记（spawn / 通知 / 状态日志）。
 * 返回"这一投是否开了新一轮"——调度层据此判断重启计划可否消费。 */
bool dispatch_and_act(keel_rt *rt, keel_rt_unit *u, keel_event ev, int payload);

/* 到点执行计划重启；把没有任何截止会来叫醒的失败/停止单元推一下。 */
void fire_restarts(keel_rt *rt, uint64_t now);
void scan_units(keel_rt *rt);

#endif /* KEEL_RT_INTERNAL_H */
