/* inv_seed.h — 只给检查器自测用的取数点。
 * 越界枚举必须由"分析器算不出来的值"构造，所以取数放另一个 TU：
 * 常量字面量会被 clang-analyzer 的 EnumCastOutOfRange 判死，volatile 局部也会被折叠。 */
#ifndef KEEL_INV_SEED_H
#define KEEL_INV_SEED_H

int keel_test_seed(int v);

#endif
