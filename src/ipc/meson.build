nx_ipc_lib = static_library(
  'nx-ipc',
  ['protocol.c', 'client.c', 'server.c'],
  include_directories: nx_inc,
  install: false,
)

nx_ipc_dep = declare_dependency(
  link_with: nx_ipc_lib,
  include_directories: nx_inc,
)
