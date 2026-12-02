nx_runtime_lib = static_library(
  'nx-runtime',
  ['process.c', 'exec.c', 'cgroup.c', 'capability.c'],
  include_directories: nx_inc,
  install: false,
)

nx_runtime_dep = declare_dependency(
  link_with: nx_runtime_lib,
  include_directories: nx_inc,
)
