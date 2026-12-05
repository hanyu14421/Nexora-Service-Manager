#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <nx/activation.h>
#include <nx/capability.h>
#include <nx/control.h>
#include <nx/ipc.h>
#include <nx/phase_policy.h>
#include <nx/service.h>
#include <nx/operation.h>
#include <nx/unit.h>
#include <nx/version.h>

#include "orchestrate_internal.h"

void nx_manager_control_init(nx_manager_control *control)
{
    if (control == nullptr) {
        return;
    }
    memset(control, 0, sizeof *control);
    nx_unit_registry_init(&control->registry);
    nx_activation_scheduler_init(&control->activations);
    nx_operation_queue_init(&control->operations);
}

bool nx_manager_self_check(void)
{
    return nx_service_transition_table_valid() && nx_phase_policy_table_valid();
}

static nx_status nx_activation_status(nx_activation_decision decision)
{
    switch (decision) {
    case NX_ACTIVATION_READY:
    case NX_ACTIVATION_COALESCED:
        return NX_STATUS_OK;
    case NX_ACTIVATION_INVALID:
        return NX_ERR_INVALID_ARGUMENT;
    case NX_ACTIVATION_EXHAUSTED:
    case NX_ACTIVATION_FULL:
        return NX_ERR_UNSUPPORTED;
    case NX_ACTIVATION_NONE:
    default:
        return NX_ERR_ILLEGAL_TRANSITION;
    }
}

nx_status nx_manager_activation_offer(nx_manager_control *control, nx_unit *unit,
                                     nx_activation_source source, uint64_t trigger_id,
                                     uint64_t deadline_ms)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_activation_request request = {
        .source = source,
        .trigger_id = trigger_id,
        .deadline_ms = deadline_ms,
        .parent_generation = source == NX_ACTIVATION_DEPENDENCY ? trigger_id : 0,
    };
    const int written = snprintf(request.unit, sizeof request.unit, "%s",
                                 unit->definition.name);
    if (written < 0 || (size_t)written >= sizeof request.unit) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    uint64_t token = 0;
    return nx_activation_status(nx_activation_submit(&control->activations, &request, &token));
}

nx_status nx_manager_activate(nx_manager_control *control, nx_unit *unit,
                              nx_activation_source source, uint64_t trigger_id,
                              uint64_t deadline_ms)
{
    const nx_status status =
        nx_manager_activation_offer(control, unit, source, trigger_id, deadline_ms);
    if (status == NX_STATUS_OK) {
        nx_manager_activation_drain(control);
    }
    return status;
}

void nx_manager_activation_drain(nx_manager_control *control)
{
    if (control == nullptr || control->operation_draining) {
        /* The operation lane owns execution. Leaving trigger slots queued until
         * it unwinds avoids a re-entrant start/activation loop. */
        return;
    }
    nx_activation_request request;
    uint64_t token = 0;
    while (nx_activation_take(&control->activations, nx_orch_now_ms(), &request, &token) ==
           NX_ACTIVATION_READY) {
        nx_unit *unit = nx_unit_find(&control->registry, request.unit);
        if (unit == nullptr) {
            continue;
        }
        if (unit->service.current == NX_SERVICE_RUNNING ||
            unit->service.current == NX_SERVICE_STARTING) {
            /* Another lane already made the unit active; the trigger is stale. */
            continue;
        }
        const nx_status status =
            nx_manager_operation_submit(control, unit, NX_OPERATION_COMMAND_START);
        if (request.repeat_ms != 0 && status == NX_STATUS_OK) {
            request.deadline_ms = nx_orch_now_ms() + request.repeat_ms;
            (void)nx_activation_submit(&control->activations, &request, &token);
        }
    }
}

nx_status nx_manager_load_units(nx_manager_control *control, const char *path,
                                char *error, size_t error_cap)
{
    if (control == nullptr || path == nullptr) {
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
    case NX_SVC_TYPE_TARGET:
    case NX_SVC_TYPE_NOTIFY:
        return type == NX_SVC_TYPE_TARGET ? "target" : "notify";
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

static const char *nx_active_view(const nx_unit *unit)
{
    switch (unit->service.current) {
    case NX_SERVICE_STARTING:
        return "activating";
    case NX_SERVICE_RUNNING:
        return "active";
    case NX_SERVICE_STOPPING:
        return "deactivating";
    case NX_SERVICE_FAILED:
        return "failed";
    case NX_SERVICE_STOPPED:
    default:
        return "inactive";
    }
}

static const char *nx_sub_view(const nx_unit *unit)
{
    switch (unit->service.current) {
    case NX_SERVICE_STARTING:
        if (nx_service_instance_start_post_active(&unit->instance)) {
            return "start-post";
        }
        switch (unit->instance.operation.phase) {
        case NX_PHASE_EXEC_START:
            return "start";
        case NX_PHASE_START_COMPLETE:
            return "start-post";
        default:
            return "start-pre";
        }
    case NX_SERVICE_RUNNING:
        return unit->instance.has_process ? "running" : "exited";
    case NX_SERVICE_STOPPING:
        switch (unit->instance.operation.phase) {
        case NX_PHASE_SEND_TERM:
        case NX_PHASE_WAIT_EXIT:
            return "stop-sigterm";
        case NX_PHASE_SEND_KILL:
        case NX_PHASE_REAP:
            return "stop-sigkill";
        case NX_PHASE_RELEASE:
        case NX_PHASE_STOP_COMPLETE:
            return "final-sigterm";
        default:
            return "stop";
        }
    case NX_SERVICE_FAILED:
        return "failed";
    case NX_SERVICE_STOPPED:
    default:
        return "dead";
    }
}

static const char *nx_result_view(const nx_unit *unit)
{
    switch (unit->service.failure_stage) {
    case NX_FAILURE_START:
        return "start";
    case NX_FAILURE_RUNTIME:
        return "exit";
    case NX_FAILURE_DEPENDENCY:
        return "dependency";
    case NX_FAILURE_STOP_CLEANUP:
        return "cleanup";
    case NX_FAILURE_NONE:
    default:
        return "success";
    }
}

static const char *nx_degraded_view(const nx_unit *unit)
{
    if (unit->degrade[0] != '\0') {
        return unit->degrade;
    }
    if (unit->notify_path[0] == '@') {
        return "notify-abstract";
    }
    return "none";
}

static const char *nx_reload_view(const nx_unit *unit)
{
    switch (unit->instance.reload_result) {
    case 1:
        return "running";
    case 2:
        return "ok";
    case 3:
        return "failed";
    default:
        return "none";
    }
}

static const char *nx_pending_view(const nx_unit *unit)
{
    if (unit->restart_intent) {
        return "restart";
    }
    if (unit->start_intent) {
        return "start";
    }
    if (unit->stop_intent) {
        return "stop";
    }
    if (!nx_operation_is_terminal(&unit->instance.operation)) {
        if (unit->instance.operation.kind == NX_OP_KIND_STOP) {
            return "stop";
        }
        return unit->instance.operation.kind == NX_OP_KIND_RELOAD ? "reload" : "start";
    }
    return "none";
}

static const char *nx_wants_failed_view(const nx_unit *unit)
{
    return unit->wants_failed[0] != '\0' ? unit->wants_failed : "-";
}

static void nx_status_payload(const nx_unit *unit, char *payload, size_t cap)
{
    if (unit->service.current == NX_SERVICE_FAILED) {
        (void)snprintf(payload, cap,
                       "name=%s state=%s desired=%s stage=%s gen=%llu type=%s policy=%s restarts=%u"
                       " active=%s sub=%s result=%s pending=%s reload=%s degraded=%s wants_failed=%s",
                       unit->definition.name,
                       nx_service_state_name(unit->service.current),
                       nx_service_desired_name(unit->service.desired),
                       nx_service_failure_stage_name(unit->service.failure_stage),
                       (unsigned long long)unit->instance.operation.generation,
                       nx_type_name(unit->definition.type),
                       nx_restart_policy_name(unit->definition.restart_policy),
                       unit->auto_restarts,
                       nx_active_view(unit), nx_sub_view(unit), nx_result_view(unit),
                       nx_pending_view(unit), nx_reload_view(unit), nx_degraded_view(unit),
                       nx_wants_failed_view(unit));
        return;
    }
    (void)snprintf(payload, cap,
                   "name=%s state=%s desired=%s gen=%llu type=%s policy=%s restarts=%u"
                   " active=%s sub=%s result=%s pending=%s reload=%s degraded=%s wants_failed=%s",
                   unit->definition.name,
                   nx_service_state_name(unit->service.current),
                   nx_service_desired_name(unit->service.desired),
                   (unsigned long long)unit->instance.operation.generation,
                   nx_type_name(unit->definition.type),
                   nx_restart_policy_name(unit->definition.restart_policy),
                   unit->auto_restarts,
                   nx_active_view(unit), nx_sub_view(unit), nx_result_view(unit),
                   nx_pending_view(unit), nx_reload_view(unit), nx_degraded_view(unit),
                       nx_wants_failed_view(unit));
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
    const char *state = nx_service_state_name(unit->service.current);
    switch (status) {
    case NX_ERR_TIMEOUT:
        (void)snprintf(message, sizeof message, "%s timed out (state=%s)", action, state);
        return nx_err(NX_IPC_ERR_TIMEOUT, message);
    case NX_ERR_EXEC_FAILED:
    case NX_ERR_SPAWN_FAILED:
        (void)snprintf(message, sizeof message, "%s failed: %s (code=%d, state=%s)", action,
                       suffix, (int)unit->service.failure_code, state);
        return nx_err(NX_IPC_ERR_MANAGER, message);
    case NX_ERR_UNSUPPORTED:
        (void)snprintf(message, sizeof message, "%s unsupported: %s (state=%s)", action, suffix,
                       state);
        return nx_err(NX_IPC_ERR_UNSUPPORTED, message);
    case NX_ERR_ILLEGAL_TRANSITION:
        (void)snprintf(message, sizeof message, "%s rejected in state %s: %s", action, state,
                       suffix);
        return nx_err(NX_IPC_ERR_MANAGER, message);
    default:
        (void)snprintf(message, sizeof message, "%s rejected: %s (state=%s)", action, suffix,
                       state);
        return nx_err(NX_IPC_ERR_MANAGER, message);
    }
}

static nx_status nx_dependency_group(char (*items)[NX_UNIT_NAME_MAX], int count,
                                    const char *label, char *payload, size_t cap, size_t *used)
{
    int written = snprintf(payload + *used, cap - *used, "%s%s=%s", *used == 0 ? "" : " ",
                           label, count == 0 ? "-" : "");
    if (written < 0 || (size_t)written >= cap - *used) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *used += (size_t)written;
    for (int i = 0; i < count; ++i) {
        written = snprintf(payload + *used, cap - *used, "%s%s", i == 0 ? "" : ",", items[i]);
        if (written < 0 || (size_t)written >= cap - *used) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        *used += (size_t)written;
    }
    return NX_STATUS_OK;
}

static nx_status nx_dependency_payload(nx_unit *unit, char *payload, size_t cap, size_t *used)
{
    nx_unit_definition *definition = &unit->definition;
    if (nx_dependency_group(definition->requires_names, definition->requires_count, "requires",
                            payload, cap, used) != NX_STATUS_OK ||
        nx_dependency_group(definition->wants, definition->wants_count, "wants", payload, cap, used) !=
            NX_STATUS_OK ||
        nx_dependency_group(definition->part_of, definition->part_of_count, "part-of", payload,
                            cap, used) != NX_STATUS_OK ||
        nx_dependency_group(definition->after, definition->after_count, "after", payload, cap,
                            used) != NX_STATUS_OK ||
        nx_dependency_group(definition->before, definition->before_count, "before", payload,
                            cap, used) != NX_STATUS_OK) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    return NX_STATUS_OK;
}

nx_ipc_response nx_manager_handle_request(const nx_ipc_request *request, void *context)
{
    if (request == nullptr) {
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

    case NX_IPC_OP_CAPABILITIES: {
        const nx_capabilities *caps = nx_capabilities_get();
        char payload[NX_IPC_PAYLOAD_MAX];
        (void)snprintf(payload, sizeof payload,
                       "cgroup=%s cgroup_attach=%s cgroup_kill=%s notify=%s proc=%s pidfd=%s peercred=%s",
                       nx_capabilities_cgroup_level(),
                       caps->cgroup_v2 && caps->cgroup_writable ? "yes" : "no",
                       caps->cgroup_kill ? "yes" : "no",
                       caps->notify_dir != nullptr ? caps->notify_dir : "abstract",
                       caps->proc_starttime ? "starttime" : "pid-only",
                       caps->pidfd ? "yes" : "no",
                       caps->peer_credentials ? "yes" : "no");
        return nx_ok(payload);
    }

    case NX_IPC_OP_STATUS: {
        if (control == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        if (request->unit[0] == '\0') {
            char payload[NX_IPC_PAYLOAD_MAX];
            (void)snprintf(payload, sizeof payload, "units=%u queued_ops=%zu activations=%zu",
                           control->registry.count, nx_operation_queue_pending(&control->operations),
                           nx_activation_pending(&control->activations));
            return nx_ok(payload);
        }
        nx_unit *unit = nx_unit_find(&control->registry, request->unit);
        if (unit == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "unknown unit");
        }
        char payload[NX_IPC_PAYLOAD_MAX];
        nx_status_payload(unit, payload, sizeof payload);
        return nx_ok(payload);
    }

    case NX_IPC_OP_DEPENDENCIES: {
        if (control == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        if (request->unit[0] == '\0') {
            return nx_err(NX_IPC_ERR_BAD_REQUEST, "unit name is required");
        }
        nx_unit *unit = nx_unit_find(&control->registry, request->unit);
        if (unit == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "unknown unit");
        }
        char payload[NX_IPC_PAYLOAD_MAX];
        size_t used = 0;
        payload[0] = '\0';
        const nx_status build = nx_dependency_payload(unit, payload, sizeof payload, &used);
        if (build != NX_STATUS_OK) {
            return nx_err(NX_IPC_ERR_MANAGER, "dependency list too long");
        }
        return nx_ok(payload);
    }

    case NX_IPC_OP_ENABLE:
    case NX_IPC_OP_DISABLE: {
        if (control == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        if (request->unit[0] == '\0') {
            return nx_err(NX_IPC_ERR_BAD_REQUEST, "unit name is required");
        }
        nx_unit *unit = nx_unit_find(&control->registry, request->unit);
        if (unit == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "unknown unit");
        }
        const bool enable = request->op == NX_IPC_OP_ENABLE;
        char detail[NX_IPC_MESSAGE_MAX];
        detail[0] = '\0';
        const nx_status status = nx_manager_set_enabled(control, unit, enable, detail,
                                                        sizeof detail);
        if (status != NX_STATUS_OK) {
            char message[NX_IPC_MESSAGE_MAX];
            (void)snprintf(message, sizeof message, "%s failed: %.96s",
                           enable ? "enable" : "disable",
                           detail[0] != '\0' ? detail : nx_service_status_name(status));
            return nx_err(NX_IPC_ERR_MANAGER, message);
        }
        return nx_ok(enable ? "enabled" : "disabled");
    }

    case NX_IPC_OP_IS_ENABLED: {
        if (control == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        nx_unit *unit = nx_unit_find(&control->registry, request->unit);
        if (unit == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "unknown unit");
        }
        return nx_ok(nx_manager_is_enabled(unit) ? "enabled" : "disabled");
    }

    case NX_IPC_OP_INSPECT: {
        if (control == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        if (request->unit[0] == '\0') {
            return nx_err(NX_IPC_ERR_BAD_REQUEST, "unit name is required");
        }
        nx_unit *unit = nx_unit_find(&control->registry, request->unit);
        if (unit == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "unknown unit");
        }
        char payload[NX_IPC_PAYLOAD_MAX];
        (void)snprintf(payload, sizeof payload,
                       "name=%s state=%s desired=%s gen=%llu job=%llu job_id=%llu "
                       "op=%s phase=%s type=%s "
                       "policy=%s restarts=%u/%d pid=%d pgid=%d hasproc=%d "
                       "cleanup=%d queued=%s stage=%s code=%d cgroup=%s notify=%s active=%s sub=%s "
                       "result=%s reload=%s degraded=%s wants_failed=%s",
                       unit->definition.name, nx_service_state_name(unit->service.current),
                       nx_service_desired_name(unit->service.desired),
                       (unsigned long long)unit->instance.operation.generation,
                       (unsigned long long)(nx_service_instance_job_pending(&unit->instance)
                                                ? unit->instance.job_generation
                                                : 0),
                       (unsigned long long)unit->instance.job_id,
                       nx_operation_kind_name(unit->instance.operation.kind),
                       nx_operation_phase_name(unit->instance.operation.phase),
                       nx_type_name(unit->definition.type),
                       nx_restart_policy_name(unit->definition.restart_policy),
                       unit->auto_restarts, unit->definition.start_limit_burst,
                       unit->instance.has_process ? (int)unit->instance.process.pid : 0,
                       unit->instance.pgid, unit->instance.has_process ? 1 : 0,
                       unit->service.cleanup_pending ? 1 : 0,
                       unit->service.start_after_cleanup ? "start" : "-",
                       nx_service_failure_stage_name(unit->service.failure_stage),
                       (int)unit->service.failure_code,
                       unit->cgroup_path[0] != '\0' ? unit->cgroup_path : "-",
                       unit->notify_path[0] != '\0' ? unit->notify_path : "-",
                       nx_active_view(unit), nx_sub_view(unit), nx_result_view(unit),
                       nx_reload_view(unit), nx_degraded_view(unit),
                       nx_wants_failed_view(unit));
        return nx_ok(payload);
    }

    case NX_IPC_OP_FAILURES: {
        if (control == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        char payload[NX_IPC_PAYLOAD_MAX];
        size_t used = 0;
        unsigned failed = 0;
        payload[0] = '\0';
        for (unsigned i = 0; i < control->registry.count; ++i) {
            const nx_unit *unit = &control->registry.units[i];
            if (unit->service.current != NX_SERVICE_FAILED) {
                continue;
            }
            const int written = snprintf(payload + used, sizeof payload - used,
                                         "%s%s(%s/%d/gen=%llu)", failed == 0 ? "failed=" : ",",
                                         unit->definition.name,
                                         nx_service_failure_stage_name(unit->service.failure_stage),
                                         (int)unit->service.failure_code,
                                         (unsigned long long)unit->instance.operation.generation);
            if (written < 0 || (size_t)written >= sizeof payload - used) {
                return nx_err(NX_IPC_ERR_MANAGER, "failure list too long");
            }
            used += (size_t)written;
            failed += 1;
        }
        if (failed == 0) {
            return nx_ok("failed=0");
        }
        return nx_ok(payload);
    }

    case NX_IPC_OP_LIST: {
        if (control == nullptr) {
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
        if (control == nullptr) {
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
        (void)snprintf(message, sizeof message, "daemon-reload rejected: %.96s",
                       detail[0] != '\0' ? detail : nx_service_status_name(status));
        return nx_err(code, message);
    }

    case NX_IPC_OP_START:
    case NX_IPC_OP_STOP:
    case NX_IPC_OP_RESTART:
    case NX_IPC_OP_RELOAD:
    case NX_IPC_OP_RESET:
    case NX_IPC_OP_TRY_RESTART: {
        if (control == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "no control context");
        }
        if (request->unit[0] == '\0') {
            return nx_err(NX_IPC_ERR_BAD_REQUEST, "unit name is required");
        }
        nx_unit *unit = nx_unit_find(&control->registry, request->unit);
        if (unit == nullptr) {
            return nx_err(NX_IPC_ERR_MANAGER, "unknown unit");
        }

        nx_status status = NX_STATUS_OK;
        const char *action;
        switch (request->op) {
        case NX_IPC_OP_START:
            /* Manual START enters activation policy before operation execution. */
            status = nx_manager_activate(control, unit, NX_ACTIVATION_MANUAL, 0, 0);
            if (status == NX_STATUS_OK) {
                /* Bounded synchronous probe: a start that is still STARTING
                 * after this window must be reported as a timeout (exit 3),
                 * even though nx-ctl keeps polling the final state. */
                status = nx_manager_wait_start_closure(control, unit, 250);
            }
            action = "start";
            break;
        case NX_IPC_OP_STOP:
            status = nx_manager_operation_submit(control, unit, NX_OPERATION_COMMAND_STOP);
            action = "stop";
            break;
        case NX_IPC_OP_RESTART:
            status = nx_manager_operation_submit(control, unit, NX_OPERATION_COMMAND_RESTART);
            action = "restart";
            break;
        case NX_IPC_OP_RELOAD:
            status = nx_manager_operation_submit(control, unit, NX_OPERATION_COMMAND_RELOAD);
            action = "reload";
            break;
        case NX_IPC_OP_RESET:
            status = nx_manager_operation_submit(control, unit, NX_OPERATION_COMMAND_RESET);
            action = "reset-failed";
            break;
        case NX_IPC_OP_TRY_RESTART:
        default:
            status = nx_manager_operation_submit(control, unit, NX_OPERATION_COMMAND_TRY_RESTART);
            action = "try-restart";
            break;
        }
        return nx_operation_result(unit, status, action);
    }

    default:
        return nx_err(NX_IPC_ERR_BAD_REQUEST, "unknown operation");
    }
}
