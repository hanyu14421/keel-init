/* keel_rt_sched.c — 调度类动作：到点执行计划重启、周期性扫描
 *
 * 与 keel_runtime.c 的分界：这两件事都是"该在什么时候推一下"，不是事件源。
 * 它们只通过 dispatch_and_act 投事件，状态判断全部在状态机里。
 */
#include <limits.h>

#include "keel_rt_internal.h"

/* 到点的计划重启。
 *
 * 关键纪律（多进程场景就是在这里出问题的）：**"到点"只代表可以尝试重启，
 * 不代表可以清掉计划**。旧 attempt 的进程组里可能还有后代活着（例如主进程已退出、
 * 孙进程还在跑），这时 SCAN 只会发现"没结算"，RESTART_REQ 会被状态机拒绝。
 * 若这里先把 restart_wanted/delayed 清掉，重启计划就永久丢了——服务再也不起来。
 *
 * 所以顺序是：先落 delayed（退避已经结束，不该继续阻塞结算）→ 投 SCAN 尝试结算
 * → 投 RESTART_REQ；**只有它真的开了新轮才消费计划**，否则保留计划下一轮再试。 */
void fire_restarts(keel_rt *rt, uint64_t now)
{
    for (size_t i = 0; i < rt->n; i++) {
        keel_rt_unit *u = &rt->units[i];
        if (!u->restart_wanted || u->restart_at == 0 || now < u->restart_at)
            continue;
        if (u->sm.delayed)
            u->sm.delayed = false; /* 退避已结束；delayed 不能再挡住结算 */
        (void)dispatch_and_act(rt, u, KEEL_EV_SCAN, 0);
        if (dispatch_and_act(rt, u, KEEL_EV_RESTART_REQ, 0)) {
            u->restart_wanted = false;
            u->restart_at = 0;
            if (u->restart_retries != 0U)
                keel_rt_log(rt, "[%s] 计划重启兑现（此前复查 %u 次）", u->name,
                            u->restart_retries);
            /* 计数留着（观测/断言用）；下一次排计划时在 maybe_schedule_restart 里清零 */
        } else {
            /* 旧 attempt 还没结算：计划保留，且**必须把下一次复查排到未来**。
             * 过期时间戳留在 restart_at 上会让 next_timeout_ms() 返回 0，
             * 事件循环变成零等待忙等——后代活多久就烧多久的 CPU。 */
            /* 饱和计数：只防观测计数回绕，不给重试次数设上限，
             * 也不因为计数到顶就偷偷改生命周期语义。 */
            if (u->restart_retries < UINT_MAX)
                u->restart_retries++;
            u->restart_at = keel_rt_now_ms() + KEEL_RT_RESTART_RETRY_MS;
            if (u->restart_retries == 1U)
                keel_rt_log(rt, "[%s] 重启到期但旧 attempt 未结算：计划保留，%u ms 后复查",
                            u->name, KEEL_RT_RESTART_RETRY_MS);
        }
    }
}

/* 周期性扫描：把"状态已经该收敛、但没有任何截止时间会来叫醒它"的单元推一下。
 * 只投 SCAN（状态机里 SCAN 与 PROCS_GONE 走同一判决、且幂等），不制造事实。 */
void scan_units(keel_rt *rt)
{
    for (size_t i = 0; i < rt->n; i++) {
        keel_rt_unit *u = &rt->units[i];
        if ((u->sm.st == KEEL_FAILED && u->sm.sub == KEEL_TERMINATING) ||
            u->sm.st == KEEL_STOPPING)
            dispatch_and_act(rt, u, KEEL_EV_SCAN, 0);
    }
}

