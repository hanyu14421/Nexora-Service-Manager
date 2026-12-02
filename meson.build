project(
  'nexora-service-manager',
  ['c', 'cpp'],
  version: '0.1.0',
  meson_version: '>=1.3.0',
  default_options: [
    'c_std=c23',
    'cpp_std=c++17',
    'warning_level=3',
    'werror=true',
    'b_ndebug=false',
    'b_lto=false',
    'default_library=static',
  ],
)

nx_build_type = get_option('buildtype')
nx_inc = include_directories('include')

add_project_arguments(
  [
    '-DNX_VERSION_STR="@0@"'.format(meson.project_version()),
    '-DNX_BUILD_TYPE_STR="@0@"'.format(nx_build_type),
    '-D_POSIX_C_SOURCE=200809L',
  ],
  language: ['c', 'cpp'],
)

cc = meson.get_compiler('c')
cxx = meson.get_compiler('cpp')

foreach arg : ['-Wpedantic', '-Wshadow', '-Wstrict-prototypes', '-Wmissing-prototypes']
  if cc.has_argument(arg)
    add_project_arguments(arg, language: 'c')
  endif
endforeach

foreach arg : ['-Wpedantic', '-Wshadow']
  if cxx.has_argument(arg)
    add_project_arguments(arg, language: 'cpp')
  endif
endforeach

# Release 必须启用 LTO；Full LTO 由 -Db_lto_mode=full 显式指定（见 docs/build.md）。
if nx_build_type == 'release' and get_option('b_lto') == false
  error('Release 构建必须启用 -Db_lto=true，并使用 -Db_lto_mode=full')
endif

subdir('src/common')
subdir('src/runtime')
subdir('src/service')
subdir('src/manager')
subdir('src/ctl')
