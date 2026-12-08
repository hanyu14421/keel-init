#!/bin/sh
# musl 验证：编得过、静态链得上、跑得过。
# 在 Alpine（musl）里直接跑；或 CC=musl-gcc 跑。
set -e
cd "$(dirname "$0")/.."

CC=${CC:-cc}
out=build-musl
rm -rf "$out"
mkdir -p "$out"

echo "== libc =="
$CC --version | head -1
if [ -e /lib/ld-musl-x86_64.so.1 ] || [ -e /lib/libc.musl-x86_64.so.1 ]; then
    echo "musl: present"
else
    echo "musl: not detected on this host (expect Alpine or musl-gcc)"
fi

echo "== c18 静态链接 =="
$CC -std=c18 -O2 -static -Wall -Wextra -Werror -Isrc -Iinclude \
    src/keel_lifecycle.c tests/lifecycle_test.c -o "$out/lifecycle_test_c18"
file "$out/lifecycle_test_c18"
"$out/lifecycle_test_c18"

echo "== c2x 静态链接 =="
$CC -std=c2x -O2 -static -Wall -Wextra -Werror -Isrc -Iinclude \
    src/keel_lifecycle.c tests/lifecycle_test.c -o "$out/lifecycle_test_c2x"
file "$out/lifecycle_test_c2x"
"$out/lifecycle_test_c2x"

echo "== 兼容层在 c18 下 =="
$CC -std=c18 -O2 -static -Wall -Wextra -Wpedantic -Werror -Isrc -Iinclude \
    tests/compat_test.c -o "$out/compat_c18"
"$out/compat_c18"

echo "musl: ok"
