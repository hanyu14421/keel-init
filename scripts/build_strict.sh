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
setup_log=$(mktemp)
# setup 阶段也进同一份日志：只统计编译输出会漏掉 setup 阶段的告警。
# 日志固定落在 build/strict.log —— CI 的 artifact 按这个路径收证据。
if [ "${STATIC:-0}" = "1" ]; then
    meson setup build -Dc_std=$std -Dstatic_link=true > "$setup_log" 2>&1
else
    meson setup build -Dc_std=$std > "$setup_log" 2>&1
fi
cat "$setup_log"
meson compile -C build > build/strict.log 2>&1 || { cat build/strict.log; exit 1; }
cat "$setup_log" >> build/strict.log
rm -f "$setup_log"

n=$(grep -c "warning:" build/strict.log || true)
echo "warnings: $n (setup + build)"
[ "$n" = "0" ] || exit 1

if [ "${STATIC:-0}" = "1" ]; then
    file build/lifecycle_test | grep -q "statically linked" || {
        echo "NOT_STATIC"; file build/lifecycle_test; exit 1; }
    echo "static: ok"
fi

# 行为基线：与 tests/golden/lifecycle-44.trace 逐字节比对（44 个场景）。
# golden 是"行为变更记录"，不是"正确性证明"；有意改语义必须同提交更新它并写明原因。
tr=$(mktemp)
KEEL_TRACE="$tr" ./build/lifecycle_test > /dev/null || { rm -f "$tr"; exit 1; }
if ! diff -u tests/golden/lifecycle-44.trace "$tr"; then
    echo "golden trace mismatch"
    rm -f "$tr"
    exit 1
fi
rm -f "$tr"

meson test -C build --print-errorlogs
