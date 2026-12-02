#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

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
    if (strlen(path) >= sizeof control->unit_source) {
        (void)snprintf(error, error_cap, "unit source path too long");
        return NX_ERR_INVALID_ARGUMENT;
    }
    struct stat info;
    if (stat(path, &info) != 0) {
        (void)snprintf(error, error_cap, "cannot stat %s", path);
        return NX_ERR_INVALID_ARGUMENT;
    }
    (void)snprintf(control->unit_source, sizeof control->unit_source, "%s", path);
    control->unit_source_is_dir = S_ISDIR(info.st_mode);
    const nx_status status = nx_unit_load_path(&control->registry, path, error, error_cap);
    if (status != NX_STATUS_OK) {
        return status;
    }
    return nx_unit_registry_validate_deps(&control->registry, error, error_cap);
}

static const char *nx_restart_policy_name(nx_restart_policy policy)
{
    switch (policy) {
    case NX_RESTART_ON_FAILURE:
        return "on-failure";
    case NX_RESTART_ALWAYS:
        return "always";
    case NX_RESTART_NONE:
    default:
        return "none";
    }
}

static const char *nx_type_name(nx_service_type type)
{
    switch (type) {
    case NX_SVC_TYPE_EXEC:
        return "exec";
    case NX_SVC_TYPE_ONESHOT:
        return "oneshot";
    case NX_SVC_TYPE_FORKING:
        return "forking";
    case NX_SVC_TYPE_NOTIFY:
        return "notify";
    case NX_SVC_TYPE_SIMPLE:
    default:
        return "simple";
    }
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
        (void)snprintf(payload, cap,
                       "name=%s state=%s desired=%s stage=%s gen=%llu type=%s policy=%s restarts=%u",
                       unit->definition.name,
                       nx_service_state_name(unit->service.current),
                       nx_service_desired_name(unit->service.desired),
                       nx_service_failure_stage_name(unit->service.failure_stage),
                       (unsigned long long)unit->instance.operation.generation,
                       nx_type_name(unit->definition.type),
                       nx_restart_policy_name(unit->definition.restart_policy),
                       unit->auto_restarts);
        return;
    }
    (void)snprintf(payload, cap,
                   "name=%s state=%s desired=%s gen=%llu type=%s policy=%s restarts=%u",
                   unit->definition.name,
                   nx_service_state_name(unit->service.current),
                   nx_service_desired_name(unit->service.desired),
                   (unsigned long long)unit->instance.operation.generation,
                   nx_type_name(unit->definition.type),
                   nx_restart_policy_name(unit->definition.restart_policy),
                   unit->auto_restarts);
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
    case NX_ERR_UNSUPPORTED:
        (void)snprintf(message, sizeof message, "%s unsupported: %s", action, suffix);
        return nx_err(NX_IPC_ERR_UNSUPPORTED, message);
    case NX_ERR_ILLEGAL_TRANSITION:
        (void)snprintf(message, sizeof message, "%s rejected in state %s: %s", action,
                       nx_service_state_name(unit->service.current), suffix);
        return nx_err(NX_IPC_ERR_MANAGER, message);
    default:
        (void)snprintf(message, sizeof message, "%s rejected: %s", action, suffix);
        return nx_err(NX_IPC_ERR_MANAGER, message);
    }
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

    case NX_IPC_OP_LIST: {
        if (control == NULL) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        char payload[NX_IPC_PAYLOAD_MAX];
        size_t used = 0;
        payload[0] = '\0';
        for (unsigned i = 0; i < control->registry.count; ++i) {
            const int written = snprintf(payload + used, sizeof payload - used, i == 0 ? "%s" : ",%s",
                                         control->registry.units[i].definition.name);
            if (written < 0 || (size_t)written >= sizeof payload - used) {
                return nx_err(NX_IPC_ERR_MANAGER, "unit list too long");
            }
            used += (size_t)written;
        }
        return nx_ok(payload);
    }

    case NX_IPC_OP_DAEMON_RELOAD: {
        if (control == NULL) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        char summary[NX_IPC_PAYLOAD_MAX];
        char detail[NX_IPC_MESSAGE_MAX];
        summary[0] = '\0';
        detail[0] = '\0';
        const nx_status status = nx_manager_daemon_reload(control, summary, sizeof summary, detail,
                                                          sizeof detail);
        if (status == NX_STATUS_OK) {
            return nx_ok(summary);
        }
        char message[NX_IPC_MESSAGE_MAX];
        const nx_ipc_code code = status == NX_ERR_UNSUPPORTED ? NX_IPC_ERR_UNSUPPORTED
                                                              : NX_IPC_ERR_MANAGER;
        (void)snprintf(message, sizeof message, "daemon-reload rejected: %s",
                       detail[0] != '\0' ? detail : nx_service_status_name(status));
        return nx_err(code, message);
    }

    case NX_IPC_OP_START:
    case NX_IPC_OP_STOP:
    case NX_IPC_OP_RESTART:
    case NX_IPC_OP_RELOAD:
    case NX_IPC_OP_RESET: {
        if (control == NULL) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        if (request->unit[0] == '\0') {
            return nx_err(NX_IPC_ERR_BAD_REQUEST, "unit name is required");
        }
        nx_unit *unit = nx_unit_find(&control->registry, request->unit);
        if (unit == NULL) {
            return nx_err(NX_IPC_ERR_MANAGER, "unknown unit");
        }
        if (unit->busy) {
            return nx_err(NX_IPC_ERR_BUSY, "operation in progress");
        }

        nx_status status = NX_STATUS_OK;
        const char *action = "start";
        switch (request->op) {
        case NX_IPC_OP_START:
            status = nx_manager_start_unit(control, unit);
            action = "start";
            break;
        case NX_IPC_OP_STOP:
            status = nx_manager_stop_unit(control, unit);
            action = "stop";
            break;
        case NX_IPC_OP_RESTART:
            status = nx_manager_restart_unit(control, unit);
            action = "restart";
            break;
        case NX_IPC_OP_RELOAD:
            status = nx_manager_reload_unit(control, unit);
            action = "reload";
            break;
        case NX_IPC_OP_RESET:
        default:
            status = nx_manager_reset_failed(control, unit);
            action = "reset-failed";
            break;
        }
        return nx_operation_result(unit, status, action);
    }

    default:
        return nx_err(NX_IPC_ERR_BAD_REQUEST, "unknown operation");
    }
}
