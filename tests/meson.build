test_state_machine = executable(
  'test-state-machine',
  'test_state_machine.c',
  dependencies: [nx_service_dep],
)

test_state_machine_properties = executable(
  'test-state-machine-properties',
  'test_state_machine_properties.c',
  dependencies: [nx_service_dep],
)

test_ctl_request_id = executable(
  'test-ctl-request-id',
  ['test_ctl_request_id.c', '../src/ctl/request_id.c'],
  dependencies: [],
)

test_ctl_clock = executable(
  'test-ctl-clock',
  ['test_ctl_clock.c', '../src/ctl/clock.c'],
  link_args: ['-Wl,--wrap=clock_gettime'],
  dependencies: [],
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

test_graph_adversarial = executable(
  'test-graph-adversarial',
  'test_graph_adversarial.cpp',
  dependencies: [nx_units_dep],
)

test_graph_contracts = executable(
  'test-graph-contracts',
  'test_graph_contracts.cpp',
  dependencies: [nx_units_dep],
)

test_public_abi = executable(
  'test-public-abi',
  'test_public_abi.cpp',
  dependencies: [nx_common_dep, nx_service_dep, nx_units_dep, nx_runtime_dep, nx_ipc_dep],
)

test_runtime_process = executable(
  'test-runtime-process',
  'test_runtime_process.c',
  dependencies: [nx_runtime_dep],
)

test_cgroup = executable(
  'test-cgroup',
  'test_cgroup.c',
  dependencies: [nx_runtime_dep],
)

test_notify = executable(
  'test-notify',
  'test_notify.c',
  dependencies: [nx_runtime_dep],
)

ipc_server_wrap_args = ['-Wl,--wrap=fcntl', '-Wl,--wrap=chmod']
if cc.has_function('fcntl64')
  ipc_server_wrap_args += '-Wl,--wrap=fcntl64'
endif

test_ipc_server = executable(
  'test-ipc-server',
  'test_ipc_server.c',
  dependencies: [nx_ipc_dep],
  link_args: ipc_server_wrap_args,
)

test_ipc_lifecycle = executable(
  'test-ipc-lifecycle',
  'test_ipc_lifecycle.c',
  dependencies: [nx_ipc_dep],
)

test_service_driver = executable(
  'test-service-driver',
  'test_service_driver.c',
  dependencies: [nx_service_dep],
)

test_service_driver_deterministic = executable(
  'test-service-driver-deterministic',
  ['test_service_driver_deterministic.c', 'support/fake_runtime.c'],
  dependencies: [nx_service_dep],
)

test_operation_queue = executable(
  'test-operation-queue',
  'test_operation_queue.c',
  dependencies: [nx_common_dep],
)

test_activation = executable(
  'test-activation',
  'test_activation.c',
  dependencies: [nx_common_dep],
)

test_phase_policy = executable(
  'test-phase-policy',
  'test_phase_policy.c',
  dependencies: [nx_service_dep],
)

test_job_identity = executable(
  'test-job-identity',
  ['test_job_identity.c', 'support/fake_runtime.c'],
  dependencies: [nx_service_dep],
)

test_service_stale_recovery = executable(
  'test-service-stale-recovery',
  ['test_service_stale_recovery.c', 'support/fake_runtime.c'],
  dependencies: [nx_service_dep],
)

test_transition_actions = executable(
  'test-transition-actions',
  'test_transition_actions.c',
  dependencies: [nx_service_dep],
)

test_hook_ownership = executable(
  'test-hook-ownership',
  ['test_hook_ownership.c', 'support/fake_runtime.c'],
  dependencies: [nx_service_dep],
)

test_manager_arbitration = executable(
  'test-manager-arbitration',
  ['test_manager_arbitration.c', '../src/manager/orchestrate.c', '../src/manager/orchestrate_schedule.c', '../src/manager/supervise.c', '../src/manager/control.c', '../src/manager/reload.c', '../src/manager/boot.c', 'support/fake_runtime.c'],
  link_language: 'cpp',
  dependencies: [nx_common_dep, nx_ipc_dep, nx_units_dep],
)

test_manager_clock = executable(
  'test-manager-clock',
  ['test_manager_clock.c', '../src/manager/orchestrate.c', '../src/manager/orchestrate_schedule.c', '../src/manager/supervise.c', '../src/manager/control.c', '../src/manager/reload.c', '../src/manager/boot.c', 'support/fake_runtime.c'],
  link_language: 'cpp',
  link_args: ['-Wl,--wrap=clock_gettime'],
  dependencies: [nx_common_dep, nx_ipc_dep, nx_units_dep],
)


test_manager_dependency = executable(
  'test-manager-dependency',
  ['test_manager_arbitration_dependency.c', '../src/manager/orchestrate.c', '../src/manager/orchestrate_schedule.c', '../src/manager/supervise.c', '../src/manager/control.c', '../src/manager/reload.c', '../src/manager/boot.c', 'support/fake_runtime.c'],
  link_language: 'cpp',
  dependencies: [nx_common_dep, nx_ipc_dep, nx_units_dep],
)

test_manager_wants_receipt = executable(
  'test-manager-wants-receipt',
  ['test_manager_wants_receipt.c', '../src/manager/orchestrate.c', '../src/manager/orchestrate_schedule.c', '../src/manager/supervise.c', '../src/manager/control.c', '../src/manager/reload.c', '../src/manager/boot.c', 'support/fake_runtime.c'],
  link_language: 'cpp',
  dependencies: [nx_common_dep, nx_ipc_dep, nx_units_dep],
)

test_manager_generation_budget = executable(
  'test-manager-generation-budget',
  ['test_manager_generation_budget.c', '../src/manager/orchestrate.c', '../src/manager/orchestrate_schedule.c', '../src/manager/supervise.c', '../src/manager/control.c', '../src/manager/reload.c', '../src/manager/boot.c', 'support/fake_runtime.c'],
  link_language: 'cpp',
  dependencies: [nx_common_dep, nx_ipc_dep, nx_units_dep],
)

test_manager_stop_plan = executable(
  'test-manager-stop-plan',
  ['test_manager_stop_plan.c', '../src/manager/orchestrate.c', '../src/manager/orchestrate_schedule.c', '../src/manager/supervise.c', '../src/manager/control.c', '../src/manager/reload.c', '../src/manager/boot.c', 'support/fake_runtime.c'],
  link_language: 'cpp',
  dependencies: [nx_common_dep, nx_ipc_dep, nx_units_dep],
)

test_manager_resource_ownership = executable(
  'test-manager-resource-ownership',
  ['test_manager_resource_ownership.c', '../src/manager/orchestrate.c', '../src/manager/orchestrate_schedule.c', '../src/manager/supervise.c', '../src/manager/control.c', '../src/manager/reload.c', '../src/manager/boot.c', 'support/fake_runtime.c'],
  link_language: 'cpp',
  dependencies: [nx_common_dep, nx_ipc_dep, nx_units_dep],
)

test_service_driver_contracts = executable(
  'test-service-driver-contracts',
  'test_service_driver_contracts.c',
  dependencies: [nx_service_dep],
)

test_unit_parser = executable(
  'test-unit-parser',
  'test_unit_parser.c',
  link_language: 'cpp',
  dependencies: [nx_units_dep],
)

test_registry = executable(
  'test-registry',
  'test_registry.c',
  link_language: 'cpp',
  dependencies: [nx_units_dep],
)

test_registry_contracts = executable(
  'test-registry-contracts',
  'test_registry_contracts.c',
  link_language: 'cpp',
  dependencies: [nx_units_dep],
)

test_registry_shape_contracts = executable(
  'test-registry-shape-contracts',
  'test_registry_shape_contracts.c',
  link_language: 'cpp',
  dependencies: [nx_units_dep],
)

test('state-machine', test_state_machine)
test('ctl-clock', test_ctl_clock)
test('ctl-request-id', test_ctl_request_id)
test('state-machine-properties', test_state_machine_properties, timeout: 15)
test('ipc-protocol', test_ipc_protocol)
test('unit-parser', test_unit_parser)
test('registry', test_registry)
test('registry-contracts', test_registry_contracts)
test('registry-shape-contracts', test_registry_shape_contracts)
test('operation', test_operation)
test('graph', test_graph)
test('graph-adversarial', test_graph_adversarial)
test('graph-contracts', test_graph_contracts)
test('public-abi', test_public_abi)
test('runtime-process', test_runtime_process, timeout: 10)
test('runtime-process-pidfd-fallback', test_runtime_process,
     env: {'NX_PIDFD': 'off'}, timeout: 10)
test('cgroup', test_cgroup, timeout: 10)
test('notify', test_notify, timeout: 10)
test('ipc-server', test_ipc_server, timeout: 10)
test('ipc-lifecycle', test_ipc_lifecycle, timeout: 10)
test('service-driver', test_service_driver, timeout: 15)
test('service-driver-deterministic', test_service_driver_deterministic, timeout: 10)
test('job-identity', test_job_identity, timeout: 10)
test('phase-policy', test_phase_policy, timeout: 10)
test('activation', test_activation, timeout: 10)
test('operation-queue', test_operation_queue, timeout: 10)
test('service-stale-recovery', test_service_stale_recovery, timeout: 10)
test('transition-actions', test_transition_actions, timeout: 10)
test('hook-ownership', test_hook_ownership, timeout: 10)
test('service-driver-contracts', test_service_driver_contracts, timeout: 10)
test('manager-arbitration', test_manager_arbitration, timeout: 10)
test('manager-clock', test_manager_clock, timeout: 10)
test('manager-generation-budget', test_manager_generation_budget, timeout: 10)
test('manager-wants-receipt', test_manager_wants_receipt, timeout: 10)
test('manager-dependency', test_manager_dependency, timeout: 10)
test('manager-stop-plan', test_manager_stop_plan, timeout: 10)
test('manager-resource-ownership', test_manager_resource_ownership, timeout: 10)
test(
  'integration',
  find_program('sh'),
  args: [files('integration.sh'), nx_manager.full_path(), nx_ctl.full_path()],
  timeout: 120,
)
test(
  'integration-scenarios',
  find_program('sh'),
  args: [
    files('integration/runner.sh'),
    nx_manager.full_path(),
    nx_ctl.full_path(),
    join_paths(meson.current_source_dir(), 'integration', 'scenarios'),
  ],
  timeout: 120,
)
