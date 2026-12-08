#!/bin/sh
# 覆盖率：独立构建目录 + 跑全部测试可执行 + gcov 文本报告。
# 纪律：只记录实际结果，不设阈值、不改测试去凑数字。
# 本地只有 gcc/gcov（无 gcovr/lcov），所以直接读 gcov 的汇总行。
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
bd=build-cov

rm -rf "$root/$bd"
meson setup "$root/$bd" -Dc_args=--coverage -Dc_link_args=--coverage >/dev/null
ninja -C "$root/$bd" >/dev/null

cd "$root/$bd"
./lifecycle_test >/dev/null
./invariants_test >/dev/null
./prop_test >/dev/null

echo "== 覆盖率（gcov 原始汇总行）=="
cd "$root" || exit 1
n=0
for gcno in build-cov/libkeel_lifecycle.a.p/*.gcno; do
    out=$(gcov -b -c "$gcno" 2>/dev/null \
        | grep -E "^File '|Lines executed|Branches executed|Taken at least once|Calls executed" \
        | awk '!seen[$0]++')
    [ -n "$out" ] || { echo "gcov 没有产出汇总行: $gcno"; exit 1; }
    echo "$out"
    n=$((n + 1))
done
rm -f ./*.gcov
# 空报告不能当证据：走到这里必须至少有两个源文件的汇总。
[ "$n" -ge 2 ] || { echo "覆盖率只覆盖了 $n 个源文件，缺数据"; exit 1; }
echo "coverage: $n 个源文件的 gcov 汇总（仅记录，不设阈值）"
