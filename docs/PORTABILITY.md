# 可移植性：musl 与 glibc

目标：**同一个源码在 musl 与 glibc 下都编得过、跑得过，优先静态链接**（容器里的 PID 1 不该依赖宿主 libc 版本）。

## 已经在做的验证

- **同一份 meson 构建，只换 `CC`**：glibc 侧跑 `sh scripts/build_strict.sh`，musl 侧在 `alpine:3.20` 容器里跑 `STATIC=1 sh scripts/build_strict.sh`。一套脚本、一套旗标、一套标准，没有独立的 musl 脚本，也没有 `build-musl` 目录。
- `STATIC=1` 时整套构建 `-static`，脚本会核对 `file` 输出必须含 `statically linked`。
- 两个 libc 都比较过的结论才算数；只在一个 libc 上绿不算可移植。

## 编码约束（写代码时就守住，不靠事后补丁）

1. **只用 C 标准头 + POSIX/Linux 头**，不引 glibc 私有头（`<error.h>`、`<execinfo.h>`、`<malloc.h>`、`<sys/syscall.h>` 之外的裁剪头）。
2. **不写 `#ifdef __GLIBC__` 分支**。要区分 libc，用能力探测，不用宏身份。真的做不到就说清代价，再决定。
3. **标准只有一个：C23**（老编译器退 `c2x`，同一语言版本的前身名）。跨环境要靠的是 `include/keel/c_compat.h` 里的三个兼容宏，而不是"再编一遍 C18"。
4. **`-D_GNU_SOURCE` 由构建统一给**（`signalfd` / `timerfd` / `pidfd` / `prctl` 在 musl 下也要这个宏才可见）。
5. **不用 glibc 扩展**：`%m`、`strverscmp`、`canonicalize_file_name`、`error()`、`backtrace()`、`program_invocation_short_name`。
6. **不用宽字符与 locale**：服务名、日志一律按 UTF-8 原样字节处理，`wcwidth` 这类排版能力不引入。

## musl 上真会咬人的几处（写实现前先记住）

- **线程栈默认 128KB 且没有 guard page**。glibc 是 8MB。定时器/socket 激活线程必须显式 `pthread_attr_setstacksize`（≥256KB），否则栈溢出表现为静默踩内存，不是段错误。
- **静态链接下 `dlopen`/NSS 不可用**（musl 明确不支持）。我们不用 NSS、不用 dlopen，但**别在日志或配置里留"以后支持插件"的口子**。
- **`gettid` 在 musl 1.2.3 才有**。统一走 `syscall(SYS_gettid)`，不赌版本。
- **`/proc/<pid>/stat` 是内核格式，与 libc 无关**；但 `FILE*` 的锁语义不同，多线程读 `/proc` 必须用我们自己的锁，不靠 stdio 的线程安全。
- **`printf` 家族**：musl 1.2+ 浮点格式完整，但日志里不用浮点，避免无意义的差异面。
- **信号语义一致**（`sigaction`/`SA_RESTART`/`signalfd` 都按内核走），这里不需要为 musl 写特例。

## 与设计的关系

这不是新的设计层：状态机、`is_settled()`、通知码、落点规则与 libc 无关。可移植性只约束**实现层的用词**：能用标准接口就用标准接口，用不了就写清代价。

## 证据追溯（本地不可复现时靠这个）

本地这台机器只有 gcc 11.4（只认 `c2x`），没有 clang、没有 docker、没有 `musl-gcc`。所以：

- **本地只能验** gcc 11.4 的兼容档编译路径，以及纯逻辑测试。
- **clang / musl / 各发行版的结果**只能来自远端 CI，本地复现不了，不声称本地跑过。
- CI 每个 job 都上传 artifact，按 commit 可追溯：`strict-<compiler>-<arch>`（含 `build/strict.log` 与 `build/meson-logs/`，日志里记了编译器版本、Meson 版本、`C standard`、`warnings` 计数、测试 `Ok/Fail`）、`distro-<distro>-<arch>`（含 `environment.txt`、`install.log`、每个编译器 debug 与 release 的 `strict.log`）。
- 发布说明里写结论时，必须带上这些证据的 commit 与 run id；没有证据就不写"已验证"。
