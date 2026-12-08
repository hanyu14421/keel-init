project('keel-init', 'c',
  version: '0.1.0',
  meson_version: '>=1.3',
  default_options: [
    'c_std=c18',
    'warning_level=3',
    'werror=true',
    'default_library=static',
    'b_pie=false',
  ])

add_project_arguments(
  '-Wall', '-Wextra', '-Werror',
  '-Wswitch-enum', '-Wduplicated-cond', '-Wduplicated-branches',
  '-Wformat=2', '-Wshadow', '-Wstrict-prototypes',
  language: 'c')

cc = meson.get_compiler('c')
if cc.has_argument('-std=c23') and cc.version().version_compare('>=14')
  add_project_arguments('-std=c23', language: 'c')
endif

executable('keel-init', 'src/main.c', 'src/unit.c', 'src/proc.c', 'src/log.c', 'src/env.c', 'src/time.c',
  install: true)

