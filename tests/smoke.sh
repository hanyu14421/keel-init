#!/bin/sh
# M1 冒烟测试：不依赖 docker，用 unshare 造 PID 命名空间。
set -eu
BIN=${KEEL_BIN:-./build/keel-init}
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT

ok() { printf '  ok  %s\n' "$1"; }
die() { printf '  FAIL %s\n' "$1"; exit 1; }

# 1) 普通模式：崩溃重启限流 + 停止超时（SIGTERM 被忽略 → SIGKILL 收尾）
mkdir -p "$W/a/units" "$W/a/logs"
cat > "$W/a/units/crash.service" <<'U'
command = "exit 3"
restart = always
stop-timeout = 1s
U
cat > "$W/a/units/stubborn.service" <<'U'
command = "trap '' TERM; while :; do sleep 1; done"
restart = no
stop-timeout = 1s
U
"$BIN" --unit-dir="$W/a/units" --log-dir="$W/a/logs" &
pid=$!
sleep 3
kill -TERM "$pid"
wait "$pid" || die "非零退出码"
grep -q "RESTART_EXHAUSTED" "$W/a/logs/crash.log" || die "缺少重启限流"
grep -q "落 STOPPED(STOP_TIMEOUT)" "$W/a/logs/stubborn.log" || die "缺少停止超时终态"
ok "崩溃限流 / 停止超时"

# 2) PID 1 模式：is_pid1 为真、孤儿被回收、SIGTERM 能关掉
#    需要非特权 user namespace；跑不了就显式跳过，不当成功也不当失败
if ! unshare --user --map-root-user --pid --fork true 2>/dev/null; then
  echo "  skip  PID 1 模式（本机不允许非特权 user namespace）"
  echo "smoke: 其余项通过"
  exit 0
fi
mkdir -p "$W/b/units" "$W/b/logs"
cat > "$W/b/units/orphan.service" <<'U'
command = "sleep 1 & exit 0"
restart = no
U
cat > "$W/b/units/stopper.service" <<'U'
command = "sleep 3; kill -TERM 1"
restart = no
U
timeout 20 unshare --user --map-root-user --pid --fork \
  "$BIN" --unit-dir="$W/b/units" --log-dir="$W/b/logs" || die "PID1 模式退出异常"
grep -q "is_pid1=true" "$W/b/logs/keel-init.log" || die "没认出来自己是 PID 1"
grep -q "回收无主进程" "$W/b/logs/keel-init.log" || die "PID 1 没有回收孤儿"
ok "PID 1 模式 / 孤儿回收"
echo "smoke: 全部通过"
