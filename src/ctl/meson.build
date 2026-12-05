nx_ctl = executable(
  'nx-ctl',
  'main.c',
  'clock.c',
  'request_id.c',
  dependencies: [nx_common_dep, nx_ipc_dep],
  install: true,
  install_dir: get_option('bindir'),
)
