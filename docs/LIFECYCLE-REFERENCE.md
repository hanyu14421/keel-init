# 生命周期行为参考：取 dinit 与 systemd 的哪些口径

本文只做一件事：把"重启策略"这一批行为逐条标出来源，以及**明确没跟**的部分。
凡是写"跟"的，都能在 dinit 源码或 systemd 手册里找到对应语句；凡是"不跟"的，
写清为什么——多数是因为与项目底线冲突，而不是不知道上游怎么做。

## 1. 取景

- **骨架取 dinit**：单进程、事件循环、无 cgroup 依赖、五态之外的语义尽量少。多实例、依赖、
  资源树按 dinit 的分层来，不按 systemd 的目标/作业模型照搬。
- **时间维度与可观察性取 systemd**：超时、重启预算、失败计数这类"要能被解释清楚"的东西，
  口径向 systemd 的手册语义靠。
- **systemd 的沙箱族不做**：命名空间、seccomp、cgroup 资源控制、凭证、动态用户一律不在范围内。

## 2. 本批已落地的行为与来源

**① 三档重启策略，不是七档**
`KEEL_RT_RESTART_NONE / ON_FAILURE / ALWAYS`。systemd 有七种 `Restart=`，dinit 有三档
（`auto_restart_mode`：NEVER / ALWAYS / ON_FAILURE，`src/includes/service-constants.h:145-152`）。
取 dinit 的三档，`on-success / on-abnormal / on-abort / on-watchdog` 不做。

**② "失败"的口径 = dinit 的 PROCESS_ERR**
非 0 退出算失败；被信号杀死时，`SIGHUP / SIGINT / SIGUSR1 / SIGUSR2 / SIGTERM` 视为干净退出，
其余信号算失败（`src/proc-service.cc:246-259` 的 `failure_conditions_t::PROC_ERR` 分支）。
systemd 的 `on-failure` 干净信号集合同样是这四个 + TERM，口径一致。

**③ 只对"运行期退出"生效，启动期失败一律不重启**
dinit 在进程退出时按状态分派：`STARTING` 分支走 `failed_to_start()`，只有
`else`（即 STARTED 且非 STOPPING）分支才 `handle_unexpected_termination()`
（`src/proc-service.cc:446-472`）；`exec_failed()` 同样只走 `failed_to_start()`
（`src/proc-service.cc:478-500`）。**这一条与 systemd 不同**：systemd 的 `Restart=on-failure`
把启动超时也算失败并重启。我们不跟 systemd，跟 dinit，也与你已定的"禁止启动失败自动重启"一致。

**④ 预算：窗口内次数**
默认 3 次 / 10 秒窗口，窗口外重置计数。来源：`src/baseproc-service.cc:301-303`
（`restart_interval.seconds()=10`、`max_restart_interval_count=3`）、判定在
`src/includes/proc-service.h:699-720`（窗口内达到上限 → 报 "restarting too quickly; stopping"、
else 分支把窗口起点重置为当前时刻）。手册口径见 `doc/manpages/dinit-service.5.m4`
（`restart-limit-interval` 默认 10 秒、`restart-limit-count` 默认 3、0 表示不限制）。
systemd 的同名机制是 `StartLimitIntervalSec=` / `StartLimitBurst=`（`systemd.unit`），
其缺省来自 manager 的 `DefaultStartLimitIntervalSec/Burst`，本骨架不采用其 burst 口径。

**⑤ 退避从"上次 spawn"起算**
默认 200ms。dinit 的 `restart_ps_process()` 先算 `tdiff = current_time - last_start_time`，
不足 `restart_delay` 就 arm 一个剩余时间的定时器（`src/baseproc-service.cc:322-346`），
默认值见 `doc/manpages/dinit-service.5.m4`（`restart-delay` 默认 0.2 秒）。
systemd 的 `RestartSec=` 默认 100ms（`systemd.service`），本骨架不跟，取 dinit 的 200ms。

**⑥ 停止请求撤销计划重启**
dinit 用 `desired_state != STARTED` 抑制自动重启（`src/service.cc:741-752`：
`if (desired_state == service_state_t::STARTED) { ... do_auto_restart = true; }`）。
本骨架在 `keel_rt_stop()` 里清掉计划重启并把 `delayed` 落地，效果等价。

**⑦ 自动重启不是"新的激活请求"**
新事件 `KEEL_EV_RESTART_REQ`，只由策略方投递；`FAILED` 里它的门槛与 `START_REQ` 相同
（必须 `SETTLED` 且 `is_settled()`），但**不增加 `refs`、不写 `pending_start`**。
理由：dinit 的自动重启不重新 acquire 引用（见 `src/includes/service.h:74-90` 对
`desired_state` 与引用计数的说明）；把自动重启记成一次新激活会让引用计数无界增长。

**⑧ 预算耗尽后保持 FAILED，不改成 STOPPED**
dinit 在这里是 `set_target_state(service_state_t::STOPPED)`（`src/includes/proc-service.h:707-711`）。
**我们不跟**：把 FAILED 洗成 STOPPED 会让"失败"这个事实消失，与你已定的
"`FAILED` 不能因为清理完成而变成 `STOPPED`"直接冲突。我们只把 `budget_ok` 置假并记一条日志，
状态、`cause`、通知档全部保持原值。

**⑨ oneshot 的正常退出不重启**
systemd 对 `Type=oneshot` 直接拒绝 `always` / `on-success`（`systemd.service` 的
`Restart=` 段末句）。本骨架只拒绝"oneshot 的正常退出"这一种组合，失败退出仍按策略走。

## 3. 明确没跟的部分（都是一次次判断过的，不是遗漏）

- **dinit 的 smooth-recovery 不做**：dinit 可以在重启过程中让服务保持 `STARTED`、对用户不可见
  （`src/includes/service.h:282` 的 `smooth_recovery`）。我们不跟，因为你定的底线是
  "旧 attempt 的资源没有真正结算，不能启动新 attempt"，所以重启过程中服务会短暂可见
  `FAILED(SETTLED)`，这是有意的代价。
- **systemd 的超时/看门狗类重启不做**：`on-abnormal` / `on-watchdog` 依赖 `WatchdogSec=` 与
  `EXTEND_TIMEOUT_USEC` 心跳协议，属于阶段 4 之后的事，现在没有心跳通道。
- **不把启动超时算作"失败退出"**：见 ③。
- **不采用 systemd 的 `StartLimitAction=` / `RestartPreventExitStatus=` / `RestartForceExitStatus=`**：
  前者要做全局动作，后两者是"按退出码白名单/黑名单"，等配置语言那一批再谈。
- **预算计数不因人工 start 重置**：systemd 是 `systemctl reset-failed` 会清计数，
  本骨架现在只有窗口滚动，人工 `keel_rt_start()` 不清计数。这一条列在待裁定里。

## 2.1 两处按评审意见修掉的实现错误（都是"接口/调度层"问题，状态机没动）

1. **退避到点不等于允许清掉重启计划。**
   原实现一到 `restart_at` 就先把 `restart_wanted` / `delayed` 清掉再投 `RESTART_REQ`；
   多进程服务里主进程已退出、后代还活着时，`RESTART_REQ` 会被状态机按"未 `SETTLED`"拒绝，
   而计划已经没了——服务从此不再起来。现在改成：到点只落 `delayed`（退避结束，不再阻塞结算），
   投 `SCAN` 尝试结算，**只有 `RESTART_REQ` 真的开了新轮才消费计划**，否则保留并下一轮再试。
   另一处同源缺口：`all_terminal()` 原来不看 `restart_wanted`，于是旧 attempt 刚结算、
   `run()` 就带着未消费的计划返回，计划同样会丢。这条也一起补上。
2. **保留计划不能靠一个过期时间戳。**
   上一版的修法把"下一次再试"托付给 `restart_at` 保持原值：投 `RESTART_REQ` 被拒后，
   `restart_at` 已经过期，`next_timeout_ms()` 仍把它当最近截止，算出 `0 ms`，
   `keel_rt_run()` 于是零等待进入下一轮、立刻再投一次——后代活多久就空转多久，占满一个 CPU 核。
   现在被拒时把 `restart_at` 推到 `now + KEEL_RT_RESTART_RETRY_MS`（50 ms）并累加
   `restart_retries`，计划继续保留、复查有明确的下一次时刻；首轮打一条日志，后续只计数，
   兑现时补一条"此前复查 N 次"。`restart_at` 的含义因此始终是"下一次要复查的时刻"，
   不再有"过期即 0"的中间态。
3. **`restart_limit_count = 0` 的三态语义。**
   头文件写着"0 表示不限制"，`keel_rt_init()` 却把 0 当"没设置"换成默认 3 次，头文件与实现矛盾。
   现在用 `restart_limit_set` 分开表达：未设置 → 默认 3；显式设置 + 0 → 不限；显式设置 + 正数 → 该数。

## 4. 仍然没解决的（本文不假装有结论）

1. 人工 `start` / `reset` 是否应清零重启预算（systemd 用 `reset-failed`，dinit 没有这个概念）。
2. 预算耗尽之后，是否提供"下一次窗口外自动恢复尝试"的显式语义（systemd 允许 interval 过后再起）。
3. 重启计数是否需要持久化（跨管理器重启是否还记账）。按 Q7 的口径，这属于 R1-D。
4. 停止超时到期后，系统上"再杀一轮"的策略：systemd 用 `FinalKillSignal`，dinit 只发一次 SIGKILL
   给进程组（`src/proc-service.cc:902-918` 的 `kill_with_fire()`）。本骨架现在同 dinit，一次 SIGKILL。
