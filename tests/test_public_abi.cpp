#include <cstddef>
#include <string.h>

#include <nx/control.h>
#include <nx/ipc.h>
#include <nx/operation.h>
#include <nx/runtime.h>
#include <nx/unit.h>
#include <nx/version.h>

static_assert(NX_ABI_VERSION == 6, "bump NX_ABI_VERSION when public layout changes");
static_assert(offsetof(nx_manager_control, activations) > offsetof(nx_manager_control, shutdown_unresolved),
              "manager scheduler fields must follow the registry");
static_assert(offsetof(nx_manager_control, operations) > offsetof(nx_manager_control, activations),
              "manager operation queue must follow the activation scheduler");
static_assert(offsetof(nx_manager_control, operation_draining) >
                  offsetof(nx_manager_control, operation_results),
              "operation result storage must precede the drain guard");
static_assert(offsetof(nx_ipc_request, request_id) > offsetof(nx_ipc_request, timeout_ms),
              "new IPC request fields must be appended");
static_assert(offsetof(nx_ipc_response, request_id) > offsetof(nx_ipc_response, payload),
              "new IPC response fields must be appended");
static_assert(offsetof(nx_service_instance, job_id) > offsetof(nx_service_instance, reload_result),
              "new instance fields must be appended");
static_assert(offsetof(nx_unit_definition, reload_timeout_ms) > offsetof(nx_unit_definition, wants_count),
              "new unit fields must be appended");
static_assert(offsetof(nx_unit_definition, part_of) > offsetof(nx_unit_definition, reload_timeout_ms),
              "PartOf fields must be appended after the reload budget");
static_assert(offsetof(nx_unit_definition, binds_to) > offsetof(nx_unit_definition, part_of_count),
              "BindsTo fields must follow PartOf");
static_assert(offsetof(nx_unit_definition, is_target) > offsetof(nx_unit_definition, binds_to_count),
              "target marker must follow BindsTo");
static_assert(offsetof(nx_unit_definition, join_want) > offsetof(nx_unit_definition, is_target),
              "Join fields must be appended after the target marker");
static_assert(offsetof(nx_unit_definition, join_want_count) > offsetof(nx_unit_definition, join_require),
              "Join counts must follow Join lists");

int main()
{
    if (strcmp(nx_abi_version_string(), "6") != 0) {
        return 1;
    }
    nx_service service{};
    nx_service_init(&service);

    nx_operation operation{};
    nx_operation_init(&operation);
    (void)nx_operation_is_terminal(&operation);

    nx_unit_registry registry{};
    nx_unit_registry_init(&registry);

    int pid = 0;
    (void)nx_runtime_read_pidfile(nullptr, &pid);
    (void)nx_ipc_op_name(NX_IPC_OP_PING);
    return 0;
}
