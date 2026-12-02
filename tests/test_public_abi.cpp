#include <nx/ipc.h>
#include <nx/operation.h>
#include <nx/runtime.h>
#include <nx/unit.h>

int main()
{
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
