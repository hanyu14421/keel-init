#!/bin/sh
# 统一构建 + 零警告门槛：干净重建、告警数必须为 0、跑全部测试。
# 标准只有一个：有 -std=c23 就用 c23，没有就退到 c2x（同一语言版本的前身名）。
# STATIC=1 时整套静态链接（musl / 容器镜像用），并核对产物确实静态。
set -e
cd "$(dirname "$0")/.."

CC=${CC:-cc}
if $CC -std=c23 -fsyntax-only -x c /dev/null 2>/dev/null; then
    std=c23
else
    std=c2x
fi
echo "C standard: $std"

rm -rf build
if [ "${STATIC:-0}" = "1" ]; then
    meson setup build -Dc_std=$std -Dstatic_link=true > /dev/null
else
    meson setup build -Dc_std=$std > /dev/null
fi
meson compile -C build > build/strict.log 2>&1 || { cat build/strict.log; exit 1; }

n=$(grep -c "warning:" build/strict.log || true)
echo "warnings: $n"
[ "$n" = "0" ] || exit 1

if [ "${STATIC:-0}" = "1" ]; then
    file build/lifecycle_test | grep -q "statically linked" || {
        echo "NOT_STATIC"; file build/lifecycle_test; exit 1; }
    echo "static: ok"
fi

meson test -C build --print-errorlogs
