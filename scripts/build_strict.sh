#!/bin/sh
# 零警告门槛：干净重建 + 全测试，并统计编译告警条数。任何一条非 0 即失败。
set -e
cd "$(dirname "$0")/.."
rm -rf build
meson setup build > /dev/null
meson compile -C build > build/strict.log 2>&1 || { cat build/strict.log; exit 1; }
n=$(grep -c "warning:" build/strict.log || true)
echo "warnings: $n"
[ "$n" = "0" ] || exit 1
meson test -C build --print-errorlogs
