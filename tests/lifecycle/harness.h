/* harness.h — 测试基础设施：事件构造、唯一推进入口、断言与场景运行。
 * 不含任何场景；不做 fixture 链、不做参数化生成器。
 */
#ifndef KEEL_TEST_HARNESS_H
#define KEEL_TEST_HARNESS_H

#include <stdio.h>

#include "keel_invariants.h"
#include "keel_lifecycle.h"

/* 场景运行期共享状态（定义在 harness.c） */
extern int fails;          /* 累计失败断言数 */
extern unsigned asserts_run; /* 本场景已执行断言数 */
extern unsigned step_no;     /* 本场景事件序号 */
extern unsigned sc_total;    /* 已运行场景数 */
extern FILE *trace;          /* 非空时写快照 */

#define CHECK(cond)                                                          \
    do {                                                                     \
        asserts_run++;                                                       \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);           \
            fails++;                                                         \
        }                                                                    \
    } while (0)

static inline keel_input ev(keel_event e)
{
    keel_input i = { e, 0, 0 };
    return i;
}

static inline keel_input evp(keel_event e, int payload)
{
    keel_input i = { e, 0, payload };
    return i;
}

static inline keel_input evg(keel_event e, unsigned g)
{
    keel_input i = { e, g, 0 };
    return i;
}

/* 唯一推进入口：分发一次事件，记一行快照，检查一次不变量，返回 outcome。
 * 场景里禁止直接调 keel_dispatch()：绕过 step() 就绕过了不变量检查。 */
keel_outcome step(keel_unit *u, keel_input in);

/* 初始化一个单元，并检查初始帧的不变量。 */
keel_unit fresh(void);

void scenario_begin(const char *name, unsigned no);
void scenario_end(void);
int harness_open_trace(const char *path);
void harness_close_trace(void);

#endif
