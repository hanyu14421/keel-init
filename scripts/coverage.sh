#!/bin/sh
# 覆盖率：独立构建目录 + 跑全部测试可执行 + gcov 汇总 + 未覆盖清单。
# 纪律：只记录实际结果，不设阈值（不设 90%/95% 硬门槛）、不改测试去凑数字。
# 前提：gcov 必须在 build-cov 里跑，notes 里的源路径是相对该目录的（../src/...）。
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
n=0
: > uncovered.txt
for gcno in libkeel_lifecycle.a.p/*.gcno; do
    out=$(gcov -b -c "$gcno" 2>/dev/null \
        | grep -E "^File '|Lines executed|Branches executed|Taken at least once|Calls executed" \
        | awk '!seen[$0]++')
    [ -n "$out" ] || { echo "gcov 没有产出汇总行: $gcno"; exit 1; }
    echo "$out"
    n=$((n + 1))

    # 未覆盖清单：gcov 的 ##### 行、never executed 分支、executed-but-taken-0% 分支
    src=$(basename "$gcno" .gcno)
    src=${src#src_}
    awk -F: '
      NF >= 3 && $1 ~ /^ *[-#0-9]+$/ { cur = $2; gsub(/ /, "", cur) }
      /#####:/ { un[++nu] = cur }
      /never executed/ { ne[++nn] = cur }
      /taken 0%/ { zt[++nz] = cur }
      END {
        printf "%s 未覆盖行 %d 条:", FILENAME, nu
        for (i = 1; i <= nu && i <= 60; i++) printf " %s", un[i]
        if (nu > 60) print " ..."; else print ""
        printf "%s 未执行分支 %d 条:", FILENAME, nn
        for (i = 1; i <= nn && i <= 60; i++) printf " %s", ne[i]
        if (nn > 60) print " ..."; else print ""
        printf "%s 执行到但从未走通的分支 %d 条:", FILENAME, nz
        for (i = 1; i <= nz && i <= 60; i++) printf " %s", zt[i]
        if (nz > 60) print " ..."; else print ""
      }' "$src.gcov" >> uncovered.txt
done

echo "== 未覆盖清单（逐源文件，build-cov/uncovered.txt）=="
cat uncovered.txt
rm -f ./*.gcov

# 空报告不能当证据：走到这里必须至少有两个源文件的汇总。
[ "$n" -ge 2 ] || { echo "覆盖率只覆盖了 $n 个源文件，缺数据"; exit 1; }
echo "coverage: $n 个源文件的 gcov 汇总 + 未覆盖清单（仅记录，不设阈值）"
