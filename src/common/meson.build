nx_common_lib = static_library(
  'nx-common',
  'version.c',
  'activation.c',
  'operation_queue.c',
  include_directories: nx_inc,
  install: false,
)

nx_common_dep = declare_dependency(
  link_with: nx_common_lib,
  include_directories: nx_inc,
)
