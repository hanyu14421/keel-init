#!/bin/sh
# 任何源文件不得超过 700 行；超了就拆，不是放宽上限。
set -e
limit=700
status=0
# 显式列到二级目录：tests/ 已拆成 tests/lifecycle/、tests/helpers/、tests/real/，非递归的 tests/*.c 会漏掉它们。
for f in src/*.c src/*.h tests/*.c tests/lifecycle/*.c tests/lifecycle/*.h tests/helpers/*.c tests/real/*.c tests/runtime/*.c scripts/*.sh scripts/*.py meson.build; do
    [ -f "$f" ] || continue
    n=$(wc -l < "$f")
    if [ "$n" -gt "$limit" ]; then
        echo "TOO_LONG $f $n > $limit"
        status=1
    else
        echo "ok $f $n"
    fi
done
exit $status
