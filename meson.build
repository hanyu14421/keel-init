project('keel-init', 'c',
  default_options : ['c_std=c18', 'warning_level=3', 'werror=true'],
  meson_version : '>= 0.60')

# 零警告是一条门槛，不是态度：下面这套旗标里任何一条给出告警，
# 配合 werror 就直接编译失败。
c_strict = [
  '-D_GNU_SOURCE',   # signalfd/timerfd/pidfd/prctl 等 Linux 接口在 musl 下也要这个宏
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

inc = [include_directories('src'), include_directories('include')]

# 核心与测试用 c2x（gcc 11 对 C23 的实现档位；-std=c23 尚未被接受）。
# 公共头与兼容层必须保持 C18 可编译，见 header_c18 目标。
core_opts = ['c_std=c2x']

core = static_library('keel_lifecycle',
  'src/keel_lifecycle.c',
  include_directories : inc,
  c_args : c_strict,
  override_options : core_opts)

lifecycle_test = executable('lifecycle_test',
  'tests/lifecycle_test.c',
  include_directories : inc,
  c_args : c_strict,
  override_options : core_opts,
  link_with : core)

header_c18 = executable('header_c18',
  'tests/header_c18.c',
  include_directories : inc,
  c_args : c_strict,
  override_options : ['c_std=c18'],
  link_with : core)

# 兼容宏必须独立测试：同一份源码，两种标准各编一次
compat_c18 = executable('compat_c18', 'tests/compat_test.c',
  include_directories : inc, c_args : c_strict,
  override_options : ['c_std=c18'])
compat_c2x = executable('compat_c2x', 'tests/compat_test.c',
  include_directories : inc, c_args : c_strict,
  override_options : core_opts)

test('lifecycle', lifecycle_test)
test('header-c18', header_c18)
test('compat-c18', compat_c18)
test('compat-c2x', compat_c2x)
