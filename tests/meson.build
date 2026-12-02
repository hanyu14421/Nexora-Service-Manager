test_state_machine = executable(
  'test-state-machine',
  'test_state_machine.c',
  dependencies: [nx_service_dep],
)

test_ipc_protocol = executable(
  'test-ipc-protocol',
  'test_ipc_protocol.c',
  dependencies: [nx_ipc_dep],
)

test_operation = executable(
  'test-operation',
  'test_operation.c',
  dependencies: [nx_service_dep],
)

test_graph = executable(
  'test-graph',
  'test_graph.cpp',
  dependencies: [nx_units_dep],
)

test_unit_parser = executable(
  'test-unit-parser',
  'test_unit_parser.c',
  link_language: 'cpp',
  dependencies: [nx_units_dep],
)

test('state-machine', test_state_machine)
test('ipc-protocol', test_ipc_protocol)
test('unit-parser', test_unit_parser)
test('operation', test_operation)
test('graph', test_graph)
test(
  'integration',
  find_program('sh'),
  args: [files('integration.sh'), nx_manager.full_path(), nx_ctl.full_path()],
  timeout: 120,
)
