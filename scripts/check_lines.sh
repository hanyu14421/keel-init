#!/bin/sh
# 任何源文件不得超过 700 行；超了就拆，不是放宽上限。
set -e
limit=700
status=0
for f in src/*.c src/*.h tests/*.c scripts/*.sh meson.build; do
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
