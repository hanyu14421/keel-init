/* header_c18.c — 公共头在 C18 下的编译验证。
 * 只用标准 C18 语法包含公共头，不做任何运行时动作；编译失败即说明
 * 有 C23 独有语法漏进了公共 API。
 */
#include "../src/keel_lifecycle.h"

#include <stddef.h>

int main(void)
{
    keel_unit u;
    keel_unit_init(&u);

    /* 只做编译期与类型层面的确认，避免"包含通过但字段类型不可用" */
    KEEL_STATIC_ASSERT(sizeof(u.st) == sizeof(int), "字段 st 宽度");
    KEEL_STATIC_ASSERT(sizeof(u.cause) == sizeof(int), "字段 cause 宽度");
    return keel_state_name(u.st) != NULL ? 0 : 1;
}
