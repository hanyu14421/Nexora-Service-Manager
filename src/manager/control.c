#include <stdio.h>
#include <string.h>

#include <nx/control.h>
#include <nx/ipc.h>
#include <nx/service.h>
#include <nx/unit.h>
#include <nx/version.h>

void nx_manager_control_init(nx_manager_control *control)
{
    if (control == NULL) {
        return;
    }
    nx_unit_registry_init(&control->registry);
}

nx_status nx_manager_load_units(nx_manager_control *control, const char *path,
                                char *error, size_t error_cap)
{
    if (control == NULL || path == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    return nx_unit_load_path(&control->registry, path, error, error_cap);
}

static nx_ipc_response nx_ok(const char *payload)
{
    nx_ipc_response response;
    memset(&response, 0, sizeof response);
    response.code = NX_IPC_OK;
    (void)snprintf(response.payload, sizeof response.payload, "%s", payload);
    return response;
}

static nx_ipc_response nx_err(nx_ipc_code code, const char *message)
{
    nx_ipc_response response;
    memset(&response, 0, sizeof response);
    response.code = code;
    (void)snprintf(response.message, sizeof response.message, "%s", message);
    return response;
}

static void nx_status_payload(const nx_unit *unit, char *payload, size_t cap)
{
    if (unit->service.current == NX_SERVICE_FAILED) {
        (void)snprintf(payload, cap, "name=%s state=%s desired=%s stage=%s gen=%llu",
                       unit->definition.name,
                       nx_service_state_name(unit->service.current),
                       nx_service_desired_name(unit->service.desired),
                       nx_service_failure_stage_name(unit->service.failure_stage),
                       (unsigned long long)unit->instance.operation.generation);
        return;
    }
    (void)snprintf(payload, cap, "name=%s state=%s desired=%s gen=%llu",
                   unit->definition.name,
                   nx_service_state_name(unit->service.current),
                   nx_service_desired_name(unit->service.desired),
                   (unsigned long long)unit->instance.operation.generation);
}

static nx_ipc_response nx_operation_result(const nx_unit *unit, nx_status status,
                                           const char *action)
{
    if (status == NX_STATUS_OK) {
        char payload[NX_IPC_PAYLOAD_MAX];
        nx_status_payload(unit, payload, sizeof payload);
        return nx_ok(payload);
    }

    char message[NX_IPC_MESSAGE_MAX];
    const char *suffix = nx_service_status_name(status);
    switch (status) {
    case NX_ERR_TIMEOUT:
        (void)snprintf(message, sizeof message, "%s timed out", action);
        return nx_err(NX_IPC_ERR_TIMEOUT, message);
    case NX_ERR_EXEC_FAILED:
    case NX_ERR_SPAWN_FAILED:
        (void)snprintf(message, sizeof message, "%s failed: %s (code=%d)", action, suffix,
                       (int)unit->service.failure_code);
        return nx_err(NX_IPC_ERR_MANAGER, message);
    default:
        (void)snprintf(message, sizeof message, "%s rejected: %s", action, suffix);
        return nx_err(NX_IPC_ERR_MANAGER, message);
    }
}

static nx_ipc_response nx_unit_restart(nx_unit *unit);

static nx_ipc_response nx_unit_start(nx_unit *unit)
{
    switch (unit->service.current) {
    case NX_SERVICE_RUNNING:
    case NX_SERVICE_STARTING: {
        char payload[NX_IPC_PAYLOAD_MAX];
        nx_status_payload(unit, payload, sizeof payload);
        return nx_ok(payload);
    }
    case NX_SERVICE_STOPPING:
        return nx_err(NX_IPC_ERR_BUSY, "stop in progress");
    case NX_SERVICE_FAILED:
        return nx_err(NX_IPC_ERR_MANAGER, "unit failed; cleanup or reset required");
    case NX_SERVICE_STOPPED:
    default:
        break;
    }

    nx_spawn_config config;
    memset(&config, 0, sizeof config);
    config.argv = unit->definition.argv;
    config.envp = NULL;
    config.working_dir =
        unit->definition.working_dir[0] != '\0' ? unit->definition.working_dir : NULL;
    config.new_process_group = true;

    unit->busy = true;
    const nx_status status = nx_service_instance_start(&unit->instance, &config,
                                                       unit->definition.ready_timeout_ms);
    unit->busy = false;
    return nx_operation_result(unit, status, "start");
}

static nx_ipc_response nx_unit_stop(nx_unit *unit)
{
    switch (unit->service.current) {
    case NX_SERVICE_STOPPED: {
        char payload[NX_IPC_PAYLOAD_MAX];
        nx_status_payload(unit, payload, sizeof payload);
        return nx_ok(payload);
    }
    case NX_SERVICE_FAILED:
        return nx_err(NX_IPC_ERR_MANAGER, "unit failed; cleanup or reset required");
    case NX_SERVICE_RUNNING:
    case NX_SERVICE_STARTING:
        break;
    case NX_SERVICE_STOPPING:
        return nx_err(NX_IPC_ERR_BUSY, "stop already in progress");
    default:
        return nx_err(NX_IPC_ERR_MANAGER, "unexpected state");
    }

    unit->busy = true;
    const nx_status status = nx_service_instance_stop(&unit->instance,
                                                      unit->definition.stop_timeout_ms);
    unit->busy = false;
    return nx_operation_result(unit, status, "stop");
}

static nx_ipc_response nx_unit_restart(nx_unit *unit)
{
    /* RESTART = 在仲裁窗口内完成 STOP→START，不越相位、不跳状态；
     * 代次会随两次操作各推进一次（客户可用 status 的 gen 观测）。 */
    switch (unit->service.current) {
    case NX_SERVICE_STOPPED:
        return nx_unit_start(unit);
    case NX_SERVICE_FAILED:
        return nx_err(NX_IPC_ERR_MANAGER, "unit failed; cleanup or reset required");
    case NX_SERVICE_STOPPING:
        return nx_err(NX_IPC_ERR_BUSY, "stop in progress");
    case NX_SERVICE_RUNNING:
    case NX_SERVICE_STARTING:
        break;
    default:
        return nx_err(NX_IPC_ERR_MANAGER, "unexpected state");
    }

    const nx_status stopped = nx_service_instance_stop(&unit->instance,
                                                       unit->definition.stop_timeout_ms);
    if (stopped != NX_STATUS_OK) {
        return nx_operation_result(unit, stopped, "restart (stop phase)");
    }
    return nx_unit_start(unit);
}

nx_ipc_response nx_manager_handle_request(const nx_ipc_request *request, void *context)
{
    if (request == NULL) {
        return nx_err(NX_IPC_ERR_MANAGER, "null request");
    }
    nx_manager_control *control = context;

    switch (request->op) {
    case NX_IPC_OP_PING:
        return nx_ok("pong");

    case NX_IPC_OP_VERSION: {
        char payload[NX_IPC_PAYLOAD_MAX];
        (void)snprintf(payload, sizeof payload, "%s %s", nx_version_string(),
                       nx_build_type_string());
        return nx_ok(payload);
    }

    case NX_IPC_OP_STATUS: {
        if (control == NULL) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        if (request->unit[0] == '\0') {
            char payload[NX_IPC_PAYLOAD_MAX];
            (void)snprintf(payload, sizeof payload, "units=%u", control->registry.count);
            return nx_ok(payload);
        }
        nx_unit *unit = nx_unit_find(&control->registry, request->unit);
        if (unit == NULL) {
            return nx_err(NX_IPC_ERR_MANAGER, "unknown unit");
        }
        char payload[NX_IPC_PAYLOAD_MAX];
        nx_status_payload(unit, payload, sizeof payload);
        return nx_ok(payload);
    }

    case NX_IPC_OP_START:
    case NX_IPC_OP_STOP:
    case NX_IPC_OP_RESTART: {
        if (control == NULL) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        nx_unit *unit = nx_unit_find(&control->registry, request->unit);
        if (unit == NULL) {
            return nx_err(NX_IPC_ERR_MANAGER, "unknown unit");
        }
        if (unit->busy) {
            return nx_err(NX_IPC_ERR_BUSY, "operation in progress");
        }
        if (request->op == NX_IPC_OP_RESTART) {
            return nx_unit_restart(unit);
        }
        return request->op == NX_IPC_OP_START ? nx_unit_start(unit) : nx_unit_stop(unit);
    }

    default:
        return nx_err(NX_IPC_ERR_BAD_REQUEST, "unknown operation");
    }
}
