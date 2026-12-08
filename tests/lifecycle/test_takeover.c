/* test_takeover.c */
#include "harness.h"
#include "scenarios.h"

/* 12. reset：TERM 拒绝，SETTLED 放行 */
/* covers: F(term)+RESET, F(settled)+RESET */
void t_reset_gate(void)
{
    keel_unit u = fresh();
    keel_outcome o;

    step(&u, ev(KEEL_EV_START_REQ));
    step(&u, ev(KEEL_EV_PROC_CREATED));
    step(&u, ev(KEEL_EV_READY));
    step(&u, ev(KEEL_EV_PROC_EXIT_FAIL));

    o = step(&u, ev(KEEL_EV_RESET));
    CHECK(o.reset_rejected);
    CHECK(u.st == KEEL_FAILED);

    step(&u, ev(KEEL_EV_PROCS_GONE));
    o = step(&u, ev(KEEL_EV_RESET));
    CHECK(!o.reset_rejected);
    CHECK(u.st == KEEL_STOPPED);
    CHECK(u.cause == KEEL_CAUSE_CLEARED);
    CHECK(u.has_exit_status); /* 证据保留 */
    CHECK(keel_check_code(&u) == 2);
}
