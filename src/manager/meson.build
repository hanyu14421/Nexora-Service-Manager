nx_manager = executable(
  'nx-manager',
  'main.c',
  'control.c',
  'orchestrate.c',
  'orchestrate_schedule.c',
  'supervise.c',
  'reload.c',
  'boot.c',
  link_language: 'cpp',
  dependencies: [nx_common_dep, nx_ipc_dep, nx_units_dep],
  install: true,
  install_dir: get_option('sbindir'),
)
