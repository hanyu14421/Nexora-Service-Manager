nx_service_lib = static_library(
  'nx-service',
  ['state_names.c', 'transitions.c', 'service.c', 'operation.c', 'phase_policy.c', 'driver.c', 'driver_start.c'],
  include_directories: nx_inc,
  install: false,
)

nx_service_dep = declare_dependency(
  link_with: nx_service_lib,
  include_directories: nx_inc,
  dependencies: [nx_runtime_dep],
)
