project('keel-init', 'c',
  # 全项目一个标准，由 -Dc_std 统一给；默认 c2x 只是给"直接 meson setup"兜底。
  default_options : ['warning_level=3', 'werror=true', 'c_std=c2x'],
  meson_version : '>= 0.60')

message('C standard: ' + get_option('c_std'))

cc = meson.get_compiler('c')

# 零警告门槛：这套旗标里任何一条告警，配合 werror 直接编译失败。
add_project_arguments(
  '-D_GNU_SOURCE',
  '-Wpedantic',
  '-Wshadow',
  '-Wstrict-prototypes',
  '-Wmissing-prototypes',
  '-Wcast-qual',
  '-Wwrite-strings',
  '-Wundef',
  '-Wdouble-promotion',
  '-Wformat=2',
  '-Wvla',
  '-Wnull-dereference',
  '-Wconversion',
  '-Wsign-conversion',
  language : 'c')

# LTO 归档坑：binutils 的 ar 没有 lto 插件时报
# "plugin needed to handle lto object"，静态库会静默变成空壳，
# 之后链接报一堆 undefined reference。用 gcc 时改产"胖 LTO 目标"
# （同时含普通机器码与 LTO 段），ar 不认 LTO 也能归档。clang 不支持该开关。
if get_option('b_lto') and cc.get_id() == 'gcc'
  add_project_arguments('-ffat-lto-objects', language: 'c')
endif

if get_option('static_link')
  add_project_link_arguments('-static', language : 'c')
endif

inc = [include_directories('src'), include_directories('include')]
test_inc = [inc, include_directories('tests/lifecycle')]

core = static_library('keel_lifecycle',
  'src/keel_lifecycle.c',
  'src/keel_invariants.c',
  include_directories : inc)

# 一个可执行，源文件按职责拆开：harness（基础设施）+ 六个场景文件 + 注册入口。
# 拆分是为可读性，不是拆成多个二进制；meson test 仍是一条用例。
lifecycle_test = executable('lifecycle_test',
  'tests/lifecycle/test_main.c',
  'tests/lifecycle/harness.c',
  'tests/lifecycle/test_start.c',
  'tests/lifecycle/test_stop.c',
  'tests/lifecycle/test_failure.c',
  'tests/lifecycle/test_restart.c',
  'tests/lifecycle/test_events.c',
  'tests/lifecycle/test_takeover.c',
  include_directories : test_inc,
  link_with : core)

invariants_test = executable('invariants_test',
  'tests/lifecycle/test_invariants.c',
  'tests/lifecycle/inv_seed.c',
  link_with : core,
  include_directories : [inc, test_inc])

# 属性测试：随机事件序列，独立可执行，种子由命令行给（CI 固定三颗种子）。
prop_test = executable('prop_test',
  'tests/prop/prop_test.c',
  'tests/lifecycle/harness.c',
  include_directories : test_inc,
  link_with : core)

# 阶段 1：真实运行时（事件循环 + 信号 + 子进程跟踪）。与 core 分开链接：
# 状态机不该反向依赖运行时的任何东西。
keel_runtime = static_library('keel_runtime',
  'src/keel_runtime.c',
  'src/keel_rt_log.c',
  'src/keel_rt_sched.c',
  'src/keel_rt_spawn.c',
  include_directories : inc,
  link_with : core)

compat_test = executable('compat_test',
  'tests/compat_test.c',
  include_directories : inc)

# R1-B：真实单进程生命周期。svcprobe 是测试替身（只做进程与管道），判定在 real_test。
# 边界见 docs/RESOURCE-MODEL.md §7.1：不测进程组整树排空、不接状态机。
svcprobe = executable('svcprobe', 'tests/helpers/svcprobe.c', include_directories : inc)

real_test = executable('real_test',
  'tests/real/real_test.c',
  include_directories : inc)

test('lifecycle', lifecycle_test)
test('invariants', invariants_test)
test('compat', compat_test)
test('prop', prop_test)
# fork/exec 场景给足截止时间：默认 5s，CI 上由 KEEL_DEADLINE_MS 可再放宽。
test('real', real_test, args : [svcprobe], timeout : 60)

# 阶段 1 端到端：真实 fork/exec + SIGCHLD + 截止时间，一个可执行一条用例。
rt_test = executable('rt_test',
  'tests/runtime/rt_test.c',
  include_directories : inc,
  link_with : [core, keel_runtime])

test('runtime', rt_test, args : [svcprobe], timeout : 60)
