#!/bin/sh
# M1 冒烟测试：不需要 docker。PID 1 场景优先用非特权 user namespace，退化到 root namespace。
set -eu
BIN=${KEEL_BIN:-./build/keel-init}
[ -x "$BIN" ] || { echo "找不到 $BIN，先 meson setup build && ninja -C build"; exit 1; }
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT

ok() { printf '  ok  %s\n' "$1"; }
die() { printf '  FAIL %s\n' "$1"; exit 1; }

mkunit() { # mkunit <dir> <name> <key=value...>
    d=$1; n=$2; shift 2
    mkdir -p "$d"
    : > "$d/$n.service"
    for line in "$@"; do printf '%s\n' "$line" >> "$d/$n.service"; done
}

run_bg() { # run_bg <units> <logs> <secs>
    "$BIN" --unit-dir="$1" --log-dir="$2" &
    rpid=$!
    sleep "$3"
    kill -TERM "$rpid" 2>/dev/null || true
    wait "$rpid"
}

# ---------- 1) 崩溃限流 + 停止超时 ----------
mkunit "$W/a/units" crash 'command = "exit 3"' 'restart = always' 'stop-timeout = 1s'
cat > "$W/a/units/stubborn.service" <<'U'
command = "trap '' TERM; while :; do sleep 1; done"
restart = no
stop-timeout = 1s
U
run_bg "$W/a/units" "$W/a/logs" 3 || die "非零退出码"
grep -q RESTART_EXHAUSTED "$W/a/logs/crash.log" || die "缺少重启限流"
grep -q "落 STOPPED(STOP_TIMEOUT)" "$W/a/logs/stubborn.log" || die "缺少停止超时终态"
ok "崩溃限流 / 停止超时"

# ---------- 2) 主进程退出 ≠ 整组清空 ----------
mkunit "$W/b/units" bg 'command = "sleep 2 &"' 'restart = no' 'stop-timeout = 1s'
run_bg "$W/b/units" "$W/b/logs" 4 || die "非零退出码"
grep -q "停在 STOPPING 等清空" "$W/b/logs/bg.log" || die "主进程退出后没有等整组清空"
grep -q "已清空" "$W/b/logs/bg.log" || die "整组清空没有被确认"
awk '/停在 STOPPING 等清空/{w=NR} /落 STOPPED/{l=NR} END{exit !(w && l && w<l)}' \
    "$W/b/logs/bg.log" || die "落终态发生在整组清空确认之前"
ok "主进程退出 ≠ 整组清空"

# ---------- 3) 配置缺失是错误 ----------
set +e
"$BIN" --unit-dir="$W/nope" --log-dir="$W/c/logs" >/dev/null 2>&1
rc=$?
set -e
[ "$rc" -eq 1 ] || die "单元目录不存在时退出码应为 1，实际 $rc"
ok "缺配置 → 退出码 1"

# ---------- 4) 静态链接 ----------
if command -v file >/dev/null 2>&1; then
    file "$BIN" | grep -q "statically linked" || die "不是静态链接"
    ok "静态链接（file 已核对）"
else
    echo "  skip  静态链接（本机没有 file）"
fi

# ---------- 5) PID 1 模式 ----------
pid1_run() {
    if unshare --user --map-root-user --pid --fork true 2>/dev/null; then
        unshare --user --map-root-user --pid --fork "$@"
    elif sudo -n true 2>/dev/null; then
        sudo -n unshare --pid --fork --mount-proc "$@"
    else
        return 1
    fi
}
if pid1_run true 2>/dev/null; then
    mkunit "$W/d/units" orphan 'command = "sleep 1 &"' 'restart = no' 'stop-timeout = 2s'
    mkunit "$W/d/units" stopper 'command = "sleep 4; kill -TERM 1"' 'restart = no'
    pid1_run "$BIN" --unit-dir="$W/d/units" --log-dir="$W/d/logs" &
    ppid=$!
    ( sleep 30; kill -9 "$ppid" 2>/dev/null ) &
    watchdog=$!
    wait "$ppid" || die "PID1 模式退出异常"
    kill "$watchdog" 2>/dev/null || true
    grep -q "is_pid1=true" "$W/d/logs/keel-init.log" || die "没认出来自己是 PID 1"
    grep -q "回收无主进程" "$W/d/logs/keel-init.log" || die "PID 1 没有回收孤儿"
    grep -q "停在 STOPPING 等清空" "$W/d/logs/orphan.log" || die "PID1 下主进程退出后直接落了终态"
    grep -q "已清空" "$W/d/logs/orphan.log" || die "PID1 下没有确认整组清空"
    ok "PID 1 模式 / 孤儿回收 / 整组清空"
else
    echo "  skip  PID 1 模式（既不允许非特权 user namespace，也没有 sudo）"
fi

echo "smoke: 全部通过"
