/* compat_test.c — 兼容宏的独立测试：同一份源码分别用 C18 与 C2X 编译。
 * 只验证"宏在两种标准下都能用、且语义一致"，不测业务逻辑。
 */
#include "keel/c_compat.h"

#include <stddef.h>

/* 静态断言宏本身在两种标准下都要能展开 */
KEEL_STATIC_ASSERT(sizeof(int) >= 2, "int 至少 16 位");

int main(void)
{
    void *p = KEEL_NULLPTR;   /* 空指针常量：必须能赋给 void* */
    int *q = KEEL_NULLPTR;    /* 也必须能赋给具体指针类型 */
    if (p != NULL || q != NULL)
        return 1;             /* 断言：两者都是空 */
    return 0;
}
