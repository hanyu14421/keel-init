/* keel_rt_sched.c — 调度类动作：到点执行计划重启、周期性扫描
 *
 * 与 keel_runtime.c 的分界：这两件事都是"该在什么时候推一下"，不是事件源。
 * 它们只通过 dispatch_and_act 投事件，状态判断全部在状态机里。
 */
#include "keel_rt_internal.h"

/* 到点的计划重启：先把 delayed 落下让本轮能结算，再投 RESTART_REQ。
 * 顺序不能倒：RESTART_REQ 的门槛是 SETTLED，靠 SCAN 这一投去完成结算。 */
void fire_restarts(keel_rt *rt, uint64_t now)
{
    for (size_t i = 0; i < rt->n; i++) {
        keel_rt_unit *u = &rt->units[i];
        if (!u->restart_wanted || u->restart_at == 0 || now < u->restart_at)
            continue;
        u->restart_wanted = false;
        u->restart_at = 0;
        u->sm.delayed = false;
        dispatch_and_act(rt, u, KEEL_EV_SCAN, 0);
        dispatch_and_act(rt, u, KEEL_EV_RESTART_REQ, 0);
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

