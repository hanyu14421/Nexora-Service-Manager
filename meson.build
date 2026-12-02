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
    # 不通过 NDEBUG 删除断言与生产不变量检查
    'b_ndebug=false',
    # LTO 默认关闭；Release 构建通过 -Db_lto=true 启用 Full LTO
    'b_lto=false',
    'b_lto_mode=full',
    'default_library=static',
  ],
)

nx_build_type = get_option('buildtype')
nx_inc = include_directories('include')

add_project_arguments(
  [
    '-DNX_VERSION_STR="@0@"'.format(meson.project_version()),
    '-DNX_BUILD_TYPE_STR="@0@"'.format(nx_build_type),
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

# Release 必须为 Full LTO：显式拒绝 ThinLTO 作为默认目标
if nx_build_type == 'release'
  if get_option('b_lto') == false
    error('Release 构建必须启用 -Db_lto=true（Full LTO）')
  endif
  if get_option('b_lto_mode') != 'full'
    error('Release 构建必须使用 -Db_lto_mode=full，不接受 ThinLTO 作为默认目标')
  endif
endif

subdir('src/common')
subdir('src/manager')
subdir('src/ctl')
