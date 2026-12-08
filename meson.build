project('keel-init', 'c',
  # 全项目一个标准，由 -Dc_std 统一给；默认 c2x 只是给"直接 meson setup"兜底。
  default_options : ['warning_level=3', 'werror=true', 'c_std=c2x'],
  meson_version : '>= 0.60')

message('C standard: ' + get_option('c_std'))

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

if get_option('static_link')
  add_project_link_arguments('-static', language : 'c')
endif

inc = [include_directories('src'), include_directories('include')]

core = static_library('keel_lifecycle',
  'src/keel_lifecycle.c',
  include_directories : inc)

lifecycle_test = executable('lifecycle_test',
  'tests/lifecycle_test.c',
  include_directories : inc,
  link_with : core)

compat_test = executable('compat_test',
  'tests/compat_test.c',
  include_directories : inc)

test('lifecycle', lifecycle_test)
test('compat', compat_test)
