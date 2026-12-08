# keel-init

容器里的服务管理器（目标是 PID 1）。骨架照 dinit，只补它的留白：可观察性、时间维度、资源边界、关机语义、timer 与 socket 激活。**明确不做 systemd 的沙箱族**（namespace / seccomp / capability / `NoNewPrivileges`）。

## 现在到哪一步

- **设计冻结**：`docs/` 五份文档（`STATE.md` / `FAILED.md` / `STATE-MATRIX.md` / `LANDING.md` / `PRINCIPLES.md`），冻结清单见 `docs/FREEZE.md`。
- **M1 五态核心**：`src/keel_lifecycle.c` + `src/keel_lifecycle.h`。纯状态机：给一个单元和一个事件，算出新状态与副作用标记。**不 fork、不 kill、不碰文件描述符、不接 PID 1**。
- **测试**：`tests/lifecycle_test.c`，15 个确定性场景，事件由测试脚本喂进去，不 sleep、不看时序。

**还没做的**：真实进程与进程组管理、信号与收尸、cgroup 排空、socket / timer 激活、依赖图传播、`keel-ctl` CLI、以及作为 PID 1 的关机流程。

## 构建与测试

```sh
sh scripts/build_strict.sh     # 零警告门槛：干净重建 + 告警数必须为 0 + 全部测试
sh scripts/check_lines.sh      # 任何源文件 ≤ 700 行
```

构建只有一条路径：**C18 + meson**，目标静态链接。换 libc 就换 `CC`（gcc / musl-gcc / alpine 的 cc），构建定义不改；CI 的 `musl` job 就是这么跑的。

## 目录

```
docs/     设计文档（唯一语义来源；冲突时以 FAILED.md 与 STATE.md 为准）
src/      keel_lifecycle.h/.c   M1 五态核心
tests/    lifecycle_test.c      确定性事件驱动测试（15 个场景）
scripts/  check_lines.sh        行数上限检查
```

## 一条硬规矩

失败之后不谎报状态、不遗留失控资源、不被旧回调污染。做不到这三点的实现，宁可不上。
