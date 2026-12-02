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

test_operation = executable(\n  'test-operation',\n  'test_operation.c',\n  dependencies: [nx_service_dep],\n)\n\ntest_unit_parser = executable(
  'test-unit-parser',
  'test_unit_parser.c',
  link_language: 'cpp',
  dependencies: [nx_units_dep],
)

test('state-machine', test_state_machine)
test('ipc-protocol', test_ipc_protocol)
test('unit-parser', test_unit_parser)\ntest('operation', test_operation)
test(
  'integration',
  find_program('sh'),
  args: [files('integration.sh'), nx_manager.full_path(), nx_ctl.full_path()],
  timeout: 120,
)
