#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <nx/capability.h>
#include <nx/cgroup.h>
#include <nx/control.h>
#include <nx/graph.h>
#include <nx/instance.h>
#include <nx/runtime.h>
#include <nx/service.h>

#include "orchestrate_internal.h"

bool nx_orch_dep_active(const nx_unit *unit)
{
    return unit->service.current == NX_SERVICE_RUNNING ||
           unit->service.current == NX_SERVICE_STARTING ||
           unit->service.current == NX_SERVICE_STOPPING;
}

nx_status nx_orch_mark_start_closure(nx_manager_control *control, nx_unit *unit)
{
    const char *ordered[NX_GRAPH_MAX_DEPS];
    bool required[NX_GRAPH_MAX_DEPS];
    unsigned count = 0;
    char error[128];
    const nx_status status = nx_graph_order_deps(&control->registry, unit, ordered, required,
                                                 &count, error, sizeof error);
    if (status != NX_STATUS_OK) {
        fprintf(stderr, "nx-manager: %s: dependency order rejected: %s\n",
                unit->definition.name, error[0] != '\0' ? error : "invalid");
        (void)fflush(stderr);
        return status;
    }
    /* A new start closure gets a fresh optional-dependency receipt. Do this
     * only after the graph accepted the request, so a rejected closure leaves
     * the previous receipt untouched. */
    unit->wants_failed[0] = '\0';
    (void)required;
    for (unsigned i = 0; i < count; ++i) {
        nx_unit *dep = nx_unit_find(&control->registry, ordered[i]);
        if (dep != nullptr && dep->service.current != NX_SERVICE_RUNNING) {
            dep->start_intent = true;
            dep->stop_intent = false;
            dep->restart_intent = false;
            if (dep->service.current == NX_SERVICE_STOPPED) {
                /* The intent still marks the dependency for cancellation and
                 * failure checks; the activation request is what admits it. */
                (void)nx_manager_activation_offer(control, dep, NX_ACTIVATION_DEPENDENCY,
                                                  unit->instance.generation_counter, 0);
            }
        }
    }
    unit->start_intent = true;
    unit->stop_intent = false;
    if (unit->service.current == NX_SERVICE_STOPPING) {
        unit->restart_intent = true;
    }
    nx_manager_activation_drain(control);
    return NX_STATUS_OK;
}

/* A request accepted while the unit is up or stopping must be reflected in the
 * state machine's desired state immediately; the scheduling intents alone are
 * an implementation detail and must not be the only record of the request. */
static bool nx_wants_receipt_contains(const nx_unit *unit, const char *name)
{
    const size_t len = strlen(name);
    const char *cursor = unit->wants_failed;
    while (*cursor != '\0') {
        const char *end = strchr(cursor, ',');
        const size_t part = end != nullptr ? (size_t)(end - cursor) : strlen(cursor);
        if (part == len && memcmp(cursor, name, len) == 0) {
            return true;
        }
        if (end == nullptr) {
            break;
        }
        cursor = end + 1;
    }
    return false;
}

static void nx_wants_receipt_add(nx_unit *unit, const char *name)
{
    if (nx_wants_receipt_contains(unit, name)) {
        return;
    }
    const size_t used = strlen(unit->wants_failed);
    const size_t len = strlen(name);
    const size_t sep = used == 0 ? 0 : 1;
    if (used + sep + len >= sizeof unit->wants_failed) {
        return;
    }
    if (sep != 0) {
        unit->wants_failed[used] = ',';
    }
    memcpy(unit->wants_failed + used + sep, name, len + 1);
}

void nx_orch_refresh_wants_receipts(nx_manager_control *control)
{
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        if (unit->service.current != NX_SERVICE_STARTING &&
            unit->service.current != NX_SERVICE_RUNNING &&
            unit->service.current != NX_SERVICE_STOPPING) {
            continue;
        }
        for (int w = 0; w < unit->definition.wants_count; ++w) {
            const nx_unit *dep =
                nx_unit_find(&control->registry, unit->definition.wants[w]);
            if (dep != nullptr && dep->service.current == NX_SERVICE_FAILED) {
                nx_wants_receipt_add(unit, dep->definition.name);
            }
        }
    }
}

nx_status nx_orch_note_start_request(nx_unit *unit)
{
    if (unit->service.current == NX_SERVICE_STOPPED ||
        unit->service.current == NX_SERVICE_FAILED) {
        return NX_STATUS_OK;
    }
    return nx_service_apply(&unit->service, NX_EVENT_START_REQUESTED, 0);
}

static nx_status nx_build_stop_plan_node(nx_manager_control *control, nx_unit *unit,
                                         unsigned depth, nx_unit *origin,
                                         nx_stop_plan *plan)
{
    if (depth > NX_DEPS_DEPTH_MAX || plan->count >= NX_UNIT_MAX) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    const unsigned index = (unsigned)(unit - control->registry.units);
    if (index >= control->registry.count) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (plan->visited[index]) {
        return NX_STATUS_OK;
    }
    plan->visited[index] = true;
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *other = &control->registry.units[i];
        if (other == unit) {
            continue;
        }
        const bool pending = other->reconnect_after[0] != '\0' ||
                             other->restart_intent || other->start_intent;
        if (!nx_orch_dep_active(other) && (plan->reconnect || !pending)) {
            continue;
        }
        bool depends = false;
        for (int r = 0; r < other->definition.requires_count && !depends; ++r) {
            depends = strcmp(other->definition.requires_names[r], unit->definition.name) == 0;
        }
        for (int p = 0; p < other->definition.part_of_count && !depends; ++p) {
            depends = strcmp(other->definition.part_of[p], unit->definition.name) == 0;
        }
        if (depends) {
            const nx_status status =
                nx_build_stop_plan_node(control, other, depth + 1, unit, plan);
            if (status != NX_STATUS_OK) {
                return status;
            }
        }
    }
    if (plan->count >= NX_UNIT_MAX) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    nx_stop_plan_entry *entry = &plan->entries[plan->count++];
    entry->unit = unit;
    entry->reconnect = plan->reconnect && unit->service.current == NX_SERVICE_RUNNING;
    entry->reconnect_origin = entry->reconnect ? origin : nullptr;
    return NX_STATUS_OK;
}


nx_status nx_orch_build_stop_plan(nx_manager_control *control, nx_unit *unit,
                                    bool reconnect, nx_stop_plan *plan)
{
    memset(plan, 0, sizeof *plan);
    plan->reconnect = reconnect;
    nx_status status = nx_build_stop_plan_node(control, unit, 0, nullptr, plan);
    if (status != NX_STATUS_OK) {
        return status;
    }
    /* A target owns its members for group stop/restart. Normal upward reverse
     * Requires only stops dependents, never the target's own member set. */
    if (unit->definition.is_target) {
        for (int i = 0; i < unit->definition.requires_count; ++i) {
            nx_unit *member = nx_unit_find(&control->registry, unit->definition.requires_names[i]);
            if (member != nullptr) {
                status = nx_build_stop_plan_node(control, member, 1, unit, plan);
                if (status != NX_STATUS_OK) {
                    return status;
                }
            }
        }
        for (int i = 0; i < unit->definition.wants_count; ++i) {
            nx_unit *member = nx_unit_find(&control->registry, unit->definition.wants[i]);
            if (member != nullptr) {
                status = nx_build_stop_plan_node(control, member, 1, unit, plan);
                if (status != NX_STATUS_OK) {
                    return status;
                }
            }
        }
    }

    /* Validate every operation the plan can schedule before publishing any
     * intent. A dependent can exhaust its own generation budget even when the
     * requested root still has ample room. Reconnected RUNNING units need both
     * the STOP and subsequent START generations. */
    for (unsigned i = 0; i < plan->count; ++i) {
        const nx_stop_plan_entry *entry = &plan->entries[i];
        const nx_unit *candidate = entry->unit;
        uint64_t needed = 0;
        if (entry->reconnect) {
            needed = 2;
        } else if (reconnect && candidate->service.current == NX_SERVICE_STOPPING &&
                   candidate->restart_intent) {
            /* An already-stopping dependent may have a queued START after its
             * current STOP. Preserve that request only if its final generation
             * is available. */
            needed = 1;
        } else if (candidate->service.current == NX_SERVICE_RUNNING ||
                   candidate->service.current == NX_SERVICE_STARTING ||
                   (candidate->service.current == NX_SERVICE_STOPPING &&
                    (candidate->instance.operation.kind != NX_OP_KIND_STOP ||
                     nx_operation_is_terminal(&candidate->instance.operation)))) {
            needed = 1;
        }
        if (needed != 0 && !nx_orch_generation_budget_at_least(candidate, needed)) {
            return NX_ERR_ILLEGAL_TRANSITION;
        }
    }
    return NX_STATUS_OK;
}

void nx_orch_apply_stop_plan(nx_stop_plan *plan, bool reconnect)
{
    for (unsigned i = 0; i < plan->count; ++i) {
        nx_stop_plan_entry *entry = &plan->entries[i];
        nx_unit *unit = entry->unit;
        unit->stop_intent = true;
        unit->start_intent = false;
        if (reconnect) {
            if (entry->reconnect) {
                unit->restart_intent = true;
                if (entry->reconnect_origin != nullptr) {
                    (void)snprintf(unit->reconnect_after, sizeof unit->reconnect_after,
                                   "%s", entry->reconnect_origin->definition.name);
                    unit->reconnect_generation =
                        entry->reconnect_origin->instance.generation_counter + 1;
                }
            }
            continue;
        }
        unit->restart_intent = false;
        unit->reconnect_after[0] = '\0';
        unit->reconnect_generation = 0;
        if (unit->service.current == NX_SERVICE_STOPPED &&
            unit->service.desired == NX_DESIRED_RUNNING) {
            (void)nx_service_apply(&unit->service, NX_EVENT_STOP_REQUESTED, 0);
        }
    }
}

static bool nx_required_deps_running(nx_manager_control *control, nx_unit *unit, bool *failed)
{
    *failed = false;
    bool all_running = true;
    nx_unit_definition *definition = &unit->definition;
    for (int i = 0; i < definition->requires_count; ++i) {
        nx_unit *dep = nx_unit_find(&control->registry, definition->requires_names[i]);
        /* Inspect the whole Requires set before deciding: an earlier dependency
         * that is merely STARTING must not hide a later one that already
         * FAILED, or the dependent would wait forever. */
        if (dep == nullptr) {
            *failed = true;
            return false;
        }
        if (dep->service.current == NX_SERVICE_FAILED) {
            *failed = true;
            return false;
        }
        if (dep->service.current == NX_SERVICE_STOPPED && !dep->start_intent) {
            *failed = true;
            return false;
        }
        if (dep->service.current != NX_SERVICE_RUNNING) {
            all_running = false;
        }
    }
    return all_running;
}

static void nx_dependency_failed(nx_unit *unit)
{
    if (nx_service_apply(&unit->service, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK) {
        (void)nx_service_apply(&unit->service, NX_EVENT_DEPENDENCY_FAILED, 0);
        (void)nx_manager_cleanup_if_idle(unit);
    }
    fprintf(stderr, "nx-manager: %s: dependency failed\n", unit->definition.name);
    (void)fflush(stderr);
}

static void nx_schedule_starts(nx_manager_control *control)
{
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        if (!unit->start_intent) {
            continue;
        }
        switch (unit->service.current) {
        case NX_SERVICE_RUNNING:
        case NX_SERVICE_STARTING:
            unit->start_intent = false;
            break;
        case NX_SERVICE_FAILED:
            if (!unit->service.start_after_cleanup) {
                unit->start_intent = false;
            }
            break;
        case NX_SERVICE_STOPPING:
            break;
        case NX_SERVICE_STOPPED:
        default: {
            if (unit->reconnect_after[0] != '\0') {
                nx_unit *origin = nx_unit_find(&control->registry, unit->reconnect_after);
                if (origin == nullptr || origin->service.current == NX_SERVICE_FAILED) {
                    /* The dependency we are waiting for will not come back on
                     * its own. Do not leave the dependent parked with a stale
                     * reconnect marker: report the dependency failure. */
                    unit->reconnect_after[0] = '\0';
                    unit->reconnect_generation = 0;
                    unit->start_intent = false;
                    nx_dependency_failed(unit);
                    break;
                }
                if (origin->service.current != NX_SERVICE_RUNNING ||
                    origin->instance.generation_counter < unit->reconnect_generation) {
                    break;
                }
                unit->reconnect_after[0] = '\0';
                unit->reconnect_generation = 0;
            }
            bool failed = false;
            if (!nx_required_deps_running(control, unit, &failed)) {
                if (failed) {
                    unit->start_intent = false;
                    nx_dependency_failed(unit);
                }
                break;
            }
            const nx_status begin = nx_orch_begin_start(unit);
            if (begin != NX_STATUS_OK) {
                unit->start_intent = false;
            }
            unit->start_intent = false;
            break;
        }
        }
    }
}

static bool nx_has_active_dependents(nx_manager_control *control, nx_unit *unit)
{
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *other = &control->registry.units[i];
        if (other == unit || !nx_orch_dep_active(other)) {
            continue;
        }
        /* A dependent that has merely been marked for stop/restart is not gone
         * yet. Skipping it here would let the dependency enter STOPPING while
         * its dependent is still alive, violating the reverse-Requires order.
         * Only a unit that has actually left the active states stops pinning
         * its dependency. */
        for (int r = 0; r < other->definition.requires_count; ++r) {
            if (strcmp(other->definition.requires_names[r], unit->definition.name) == 0) {
                return true;
            }
        }
    }
    return false;
}

static void nx_schedule_stops(nx_manager_control *control)
{
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        if (!unit->stop_intent || unit->start_intent) {
            continue;
        }
        if (nx_has_active_dependents(control, unit)) {
            continue;
        }
        switch (unit->service.current) {
        case NX_SERVICE_STOPPED:
            if (unit->instance.operation.kind == NX_OP_KIND_START &&
                !nx_operation_is_terminal(&unit->instance.operation)) {
                nx_service_instance_cancel_start(&unit->instance);
            }
            unit->stop_intent = false;
            break;
        case NX_SERVICE_FAILED:
            if (nx_manager_cleanup_if_idle(unit) == NX_STATUS_OK) {
                (void)nx_service_apply(&unit->service, NX_EVENT_RESET_REQUESTED, 0);
                unit->stop_intent = false;
            }
            break;
        case NX_SERVICE_RUNNING:
        case NX_SERVICE_STARTING:
            if (nx_orch_begin_stop(unit) != NX_STATUS_OK) {
                unit->stop_intent = false;
            }
            unit->stop_intent = false;
            break;
        case NX_SERVICE_STOPPING:
            if (unit->instance.operation.kind != NX_OP_KIND_STOP ||
                nx_operation_is_terminal(&unit->instance.operation)) {
                if (nx_orch_begin_stop(unit) != NX_STATUS_OK) {
                    unit->stop_intent = false;
                }
            }
            unit->stop_intent = false;
            break;
        default:
            break;
        }
    }
}

static void nx_step_jobs(nx_manager_control *control)
{
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        nx_service_instance *instance = &unit->instance;
        if (nx_operation_is_terminal(&instance->operation) &&
            !nx_service_instance_job_pending(instance)) {
            /* A failed operation can leave owned resources behind; the cleanup
             * must keep progressing without any job to step. */
            if (unit->service.current == NX_SERVICE_RUNNING &&
                nx_service_instance_owns_resources(instance)) {
                /* A running unit owns its process on purpose; only an orphan
                 * hook (e.g. from a failed reload) may be collected here. */
                (void)nx_service_instance_hook_cleanup_step(instance);
            }
            if (unit->service.cleanup_pending ||
                (unit->service.current != NX_SERVICE_RUNNING &&
                 (nx_service_instance_owns_resources(instance) ||
                  !nx_orch_cgroup_idle(unit)))) {
                (void)nx_manager_cleanup_if_idle(unit);
            }
            continue;
        }
        if (instance->operation.kind == NX_OP_KIND_START) {
            (void)nx_service_instance_start_step(instance);
        } else if (instance->operation.kind == NX_OP_KIND_STOP) {
            (void)nx_service_instance_stop_step(instance);
        } else if (instance->operation.kind == NX_OP_KIND_RELOAD) {
            (void)nx_service_instance_reload_step(instance);
        }
        nx_orch_cgroup_track(unit);
        if (nx_operation_is_terminal(&instance->operation) &&
            !nx_service_instance_job_pending(instance)) {
            nx_orch_notify_release_idle(unit);
            if (unit->service.current == NX_SERVICE_FAILED) {
                (void)nx_manager_cleanup_if_idle(unit);
            }
            if (unit->restart_intent && unit->service.current == NX_SERVICE_STOPPED) {
                unit->restart_intent = false;
                unit->start_intent = true;
            }
            if (unit->service.current == NX_SERVICE_FAILED &&
                !nx_orch_cgroup_idle(unit)) {
                (void)nx_cgroup_kill_once(unit->cgroup_path);
            }
        }
    }
}


void nx_orch_run_jobs(nx_manager_control *control)
{
    nx_step_jobs(control);
    nx_schedule_starts(control);
    nx_schedule_stops(control);
    nx_step_jobs(control);

    /* Reverse-Requires shutdown is wave-based. A dependent that finishes
     * synchronously (no process left) unblocks its dependency in the same
     * pump; without re-running the scheduler here the second wave would wait
     * for an unrelated external tick. Bounded by unit count, and a still-active
     * dependent simply leaves the next wave queued. */
    for (unsigned pass = 0; pass < control->registry.count; ++pass) {
        nx_schedule_stops(control);
        nx_step_jobs(control);
    }
    nx_orch_refresh_wants_receipts(control);
}


static nx_status nx_operation_queue_status(nx_operation_queue_decision decision)
{
    switch (decision) {
    case NX_OPERATION_QUEUE_READY:
    case NX_OPERATION_QUEUE_COALESCED:
        return NX_STATUS_OK;
    case NX_OPERATION_QUEUE_INVALID:
        return NX_ERR_INVALID_ARGUMENT;
    case NX_OPERATION_QUEUE_FULL:
    case NX_OPERATION_QUEUE_EXHAUSTED:
        return NX_ERR_UNSUPPORTED;
    case NX_OPERATION_QUEUE_NONE:
    default:
        return NX_ERR_ILLEGAL_TRANSITION;
    }
}

static void nx_operation_result_store(nx_manager_control *control, uint64_t token,
                                      nx_status status)
{
    const size_t slot = (size_t)(token % NX_OPERATION_QUEUE_CAP);
    control->operation_result_tokens[slot] = token;
    control->operation_results[slot] = status;
}

static bool nx_operation_result_find(const nx_manager_control *control, uint64_t token,
                                     nx_status *out)
{
    const size_t slot = (size_t)(token % NX_OPERATION_QUEUE_CAP);
    if (control->operation_result_tokens[slot] != token) {
        return false;
    }
    *out = control->operation_results[slot];
    return true;
}

static nx_status nx_operation_execute(nx_manager_control *control, nx_unit *unit,
                                     nx_operation_command command)
{
    switch (command) {
    case NX_OPERATION_COMMAND_START:
        return nx_manager_start_unit(control, unit);
    case NX_OPERATION_COMMAND_STOP:
        return nx_manager_stop_unit(control, unit);
    case NX_OPERATION_COMMAND_RESTART:
        return nx_manager_restart_unit(control, unit);
    case NX_OPERATION_COMMAND_RELOAD:
        return nx_manager_reload_unit(control, unit);
    case NX_OPERATION_COMMAND_RESET:
        return nx_manager_reset_failed(control, unit);
    case NX_OPERATION_COMMAND_TRY_RESTART:
        return unit->service.current == NX_SERVICE_RUNNING
                   ? nx_manager_restart_unit(control, unit)
                   : NX_STATUS_OK;
    case NX_OPERATION_COMMAND_COUNT:
    default:
        return NX_ERR_INVALID_ARGUMENT;
    }
}

nx_status nx_manager_operation_offer(nx_manager_control *control, nx_unit *unit,
                                    nx_operation_command command)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_operation_request request = {.command = command};
    const int written = snprintf(request.unit, sizeof request.unit, "%s",
                                 unit->definition.name);
    if (written < 0 || (size_t)written >= sizeof request.unit) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    uint64_t token = 0;
    return nx_operation_queue_status(
        nx_operation_queue_push(&control->operations, &request, &token));
}

void nx_manager_operation_drain(nx_manager_control *control)
{
    if (control == nullptr || control->operation_draining) {
        return;
    }
    control->operation_draining = true;
    nx_operation_request request;
    uint64_t token = 0;
    while (nx_operation_queue_take(&control->operations, &request, &token) ==
           NX_OPERATION_QUEUE_READY) {
        nx_unit *unit = nx_unit_find(&control->registry, request.unit);
        const nx_status status = unit != nullptr
                                     ? nx_operation_execute(control, unit, request.command)
                                     : NX_ERR_INVALID_ARGUMENT;
        nx_operation_result_store(control, token, status);
    }
    control->operation_draining = false;
}

nx_status nx_manager_operation_submit(nx_manager_control *control, nx_unit *unit,
                                     nx_operation_command command)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_operation_request request = {.command = command};
    const int written = snprintf(request.unit, sizeof request.unit, "%s",
                                 unit->definition.name);
    if (written < 0 || (size_t)written >= sizeof request.unit) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    uint64_t token = 0;
    const nx_status status = nx_operation_queue_status(
        nx_operation_queue_push(&control->operations, &request, &token));
    if (status != NX_STATUS_OK) {
        return status;
    }
    if (!control->operation_draining) {
        nx_manager_operation_drain(control);
    }
    nx_status result = NX_STATUS_OK;
    return nx_operation_result_find(control, token, &result) ? result : NX_STATUS_OK;
}

/* Runtime BindsTo: an explicit stop already propagates through the mirrored
 * Requires edge, but a dependency that failed on its own has no stop plan.
 * One dependent per pump keeps this pass re-entrant and bounded. */
void nx_orch_enforce_binds(nx_manager_control *control)
{
    if (control == nullptr) {
        return;
    }
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *bound = &control->registry.units[i];
        if (bound->service.current != NX_SERVICE_FAILED) {
            continue;
        }
        for (unsigned j = 0; j < control->registry.count; ++j) {
            nx_unit *dependent = &control->registry.units[j];
            if (dependent == bound || dependent->stop_intent ||
                (dependent->service.current != NX_SERVICE_RUNNING &&
                 dependent->service.current != NX_SERVICE_STARTING)) {
                continue;
            }
            for (int b = 0; b < dependent->definition.binds_to_count; ++b) {
                if (strcmp(dependent->definition.binds_to[b], bound->definition.name) == 0) {
                    (void)nx_manager_stop_unit(control, dependent);
                    return;
                }
            }
        }
    }
}
