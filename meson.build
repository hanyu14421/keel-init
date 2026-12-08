project('keel-init', 'c',
  default_options : ['c_std=c18', 'warning_level=3', 'werror=true'],
  meson_version : '>= 0.60')

# 统一构建：一套源码、一个标准（C18）、一条构建路径。
# libc 不在这里分叉——换 CC（gcc / musl-gcc / alpine 的 cc）就换 libc，
# 构建脚本与目标定义不动。
c_strict = [
  '-D_GNU_SOURCE',   # signalfd/timerfd/pidfd/prctl 在 musl 下也要这个宏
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
]

inc = include_directories('src')

core = static_library('keel_lifecycle',
  'src/keel_lifecycle.c',
  include_directories : inc,
  c_args : c_strict)

lifecycle_test = executable('lifecycle_test',
  'tests/lifecycle_test.c',
  include_directories : inc,
  c_args : c_strict,
  link_with : core,
  link_args : ['-static'])   # 静态优先：容器里的 PID 1 不依赖宿主 libc

test('lifecycle', lifecycle_test)
