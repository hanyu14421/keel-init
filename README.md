# keel-init

一个能当容器 PID 1 跑的服务管理器：C 写、静态链接、单进程单事件循环。
定位：**比 tini 完整，比 systemd 干净**——继承 dinit 的骨架，只在它故意留白的地方补：
可观察性、时间维度、资源边界、关机语义，外加 timer 与 socket 激活。

**当前进度：M1，能编译、能跑、能验。** 没有代码的部分不声称存在。

## 编译

```sh
meson setup build && ninja -C build
```

需要 C18（gcc ≥ 11 就行）、Meson ≥ 1.3、Ninja。构建带 `-Wall -Wextra -Werror -Wswitch-enum`；
任何文件不得超过 700 行（`./scripts/check_lines.sh`，CI 同款检查）。

产物是**真静态**：`meson.build` 显式传 `-static`，`file build/keel-init` 应显示
`statically linked`（冒烟测试会核对这一条，不只是相信配置）。

## 跑

```sh
./build/keel-init --print-env     # env=BARE_METAL / CONTAINER，is_pid1=true / false
./build/keel-init --unit-dir=./units --log-dir=./logs
```

单元文件长这样（`units/tick.service`）：

```ini
# 永远活着的服务，用来验证正常停止路径
command = "while :; do sleep 1; done"
restart = no
stop-timeout = 3s
```

M1 只认四个键：`command`（经 `/bin/sh -c` 执行，所以能写管道和循环）、`restart`（`no|always`）、
`stop-timeout`（`10s` / `500ms` / 纯数字按秒）、`description`（收下不展示）。
**未知键直接拒绝加载该单元**，不猜它的意思。

M1 不做：依赖关系、socket/timer 激活、配置重载、日志轮转、`keel-ctl`。这些排在 M2 之后。

## 你会看到什么

放一个崩溃服务和一个忽略 SIGTERM 的服务，跑 3 秒后 `Ctrl-C`（或 `kill -TERM`）：

```
=== logs/crash.log
... 已启动 pid=10422（第 5 次尝试，装配耗时 3ms）
boom
... pid=10422 结束（EXIT_FAILURE），200ms 后重启（第 5 次/10s 窗口）
... 10s 内已重启 5 次，判定 RESTART_EXHAUSTED，停止重启（视图 FAILED）

=== logs/stubborn.log
... 开始停止 pid=10416：先 SIGTERM，1000ms 后 SIGKILL
... 停止超时，发 SIGKILL（整组 10416）
... pid=10416 结束，落 STOPPED(STOP_TIMEOUT)，视图 FAILED
```

三件事在这里能看见：

1. **崩溃不会无限重启**——10 秒内 5 次就判 `RESTART_EXHAUSTED`。dinit 缺这一层，慢速崩溃循环能一直转。
2. **超时不等于干净**——靠 SIGKILL 才收掉的，终态记 `STOP_TIMEOUT`（视图 `FAILED`），不写成"正常停止"。
3. **`FAILED` 是视图不是状态**——存储只有 `STOPPED/STARTING/RUNNING/STOPPING` 四个，
   判定是 `state == STOPPED && reason ∈ 失败集`。
4. **主进程退出 ≠ 整组清空**——`command = "sleep 3 &"` 这种写法，shell 立刻退出但后台子进程还活着。
   管理器不会就此落终态，而是停在 `STOPPING` 等整组消失，日志里能看见
   `停在 STOPPING 等清空` → `进程组 N 已清空` → `落 STOPPED`。清不掉的（例如不可中断睡眠）
   SIGKILL 后再等一轮仍空不掉，就挂 `quarantined`（仍是 `STOPPING`，如实记录，不假装停干净）。

## 当 PID 1 验（不需要 docker）

用非特权 user namespace 就够：

```sh
unshare --user --map-root-user --pid --fork ./build/keel-init --unit-dir=./units --log-dir=./logs
```

单元里放 `command = "sleep 1 & exit 0"`，它拉起的后台子进程会被托付给 PID 1，
日志里应出现 `回收无主进程 pid=N（非受管单元）`。`./tests/smoke.sh` 把这两条路径都测了：

```
  ok  崩溃限流 / 停止超时
  ok  PID 1 模式 / 孤儿回收
smoke: 全部通过
```

## 坏了长什么样

| 现象 | 含义 |
|---|---|
| `keel-init: 打不开单元目录` | `--unit-dir` 路径不对，或目录里没有 `*.service` |
| 日志里 `未知键 … 拒绝加载` | 键拼错，或用了 M1 还没实现的键 |
| 退出码 127 + `通常是命令不存在` | `command` 里的程序不存在（M1 走 `/bin/sh`，所以这不算 exec 失败） |
| 退出码 1 + 日志 `关机总超时` | 有进程连 SIGKILL 都没清掉——如实报失败，不假装干净 |
| 退出码 1 + `打不开单元目录` | 配置缺失按错误处理：PID 1 不许"看起来正常退出" |

## 设计文档（先定稿，再写码；仍在收敛）

- [`docs/STATE.md`](docs/STATE.md) — 四存储态 + `FAILED` 派生视图、子阶段、代际、引用计数
- [`docs/STATE-MATRIX.md`](docs/STATE-MATRIX.md) — 事件 × 状态矩阵与注解
- [`docs/LANDING.md`](docs/LANDING.md) — 终态落点：只由一个地方写
- [`docs/PRINCIPLES.md`](docs/PRINCIPLES.md) — 可被引用的条文（编号稳定）

## 许可证

待定（不影响现在编译和跑）。
