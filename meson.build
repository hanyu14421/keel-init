project('keel-init', 'c',
  default_options : ['c_std=c18', 'warning_level=3', 'werror=true'],
  meson_version : '>= 0.60')

inc = include_directories('src')

core = static_library('keel_lifecycle',
  'src/keel_lifecycle.c',
  include_directories : inc)

lifecycle_test = executable('lifecycle_test',
  'tests/lifecycle_test.c',
  include_directories : inc,
  link_with : core)

test('lifecycle', lifecycle_test)
