nx_units_lib = static_library(
  'nx-units',
  ['registry.c', 'service_file.c', 'service_file_helpers.c', 'loader.c', 'graph.cpp'],
  include_directories: nx_inc,
  install: false,
)

nx_units_dep = declare_dependency(
  link_with: nx_units_lib,
  include_directories: nx_inc,
  dependencies: [nx_service_dep],
)
