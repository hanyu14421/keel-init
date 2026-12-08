/* c_compat.h — C18 兼容层：只包实际用到的标准特性，不做语言模拟层。
 *
 * 硬要求：本文件必须能在 `-std=c18 -Wpedantic -Werror` 下编译通过。
 * C23 独有语法一律不得出现在公共头文件里（否则 C18 模块无法包含）。
 */
#ifndef KEEL_C_COMPAT_H
#define KEEL_C_COMPAT_H

/* 静态断言：C23 用 static_assert（可省消息），C18 用 _Static_assert。
 * 两者都要求 C11+，本项目最低标准就是 C18，所以不做更古老的退化分支。 */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
#  define KEEL_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#else
#  define KEEL_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

/* 空指针常量：nullptr 是 C23 特性；C18 下用 (void*)0。
 * 注意这只用于"空指针常量"场合，不当成所有指针类型的通用初始化宏。 */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L
#  define KEEL_NULLPTR nullptr
#else
#  define KEEL_NULLPTR ((void *)0)
#endif

/* [[nodiscard]]：能用标准属性就用标准属性，不能就用编译器属性；
 * 都没有就退化为空——不冒充。
 *
 * 注意：`__has_c_attribute` 在 C18 模式下也可能存在，但 `[[]]` 语法在 C2X
 * 之前是 -Wpedantic 的硬错误。所以这里必须同时看标准版本号，不能只看
 * `__has_c_attribute`——否则公共头就不再 C18 可编译。 */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202000L && defined(__has_c_attribute)
#  if __has_c_attribute(nodiscard)
#    define KEEL_NODISCARD [[nodiscard]]
#  endif
#endif

#ifndef KEEL_NODISCARD
#  if defined(__GNUC__) || defined(__clang__)
#    define KEEL_NODISCARD __attribute__((warn_unused_result))
#  else
#    define KEEL_NODISCARD
#  endif
#endif

#endif /* KEEL_C_COMPAT_H */
