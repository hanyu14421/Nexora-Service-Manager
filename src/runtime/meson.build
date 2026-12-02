nx_runtime_lib = static_library(
  'nx-runtime',
  ['process.c'],
  include_directories: nx_inc,
  install: false,
)

nx_runtime_dep = declare_dependency(
  link_with: nx_runtime_lib,
  include_directories: nx_inc,
)
