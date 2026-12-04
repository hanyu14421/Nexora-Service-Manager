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
#include <nx/unit.h>

#define NX_DEPS_DEPTH_MAX 8
#define NX_RELOAD_TIMEOUT_MS 30000
#define NX_SHUTDOWN_TIMEOUT_MS 65000
#define NX_SHUTDOWN_COLLECT_MS 2000

static uint64_t nx_now_ms(void)
{
    struct timespec now;
    (void)clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)(now.tv_nsec / 1000000);
}

static void nx_cgroup_release(nx_unit *unit, const char *reason)
{
    if (unit->cgroup_path[0] != '\0') {
        (void)nx_cgroup_kill(unit->cgroup_path);
        nx_cgroup_destroy(unit->cgroup_path);
        unit->cgroup_path[0] = '\0';
    }
    unit->cgroup_attached = false;
    if (reason != nullptr && unit->degrade[0] == '\0') {
        (void)snprintf(unit->degrade, sizeof unit->degrade, "%s", reason);
    }
}

static void nx_cgroup_track(nx_unit *unit)
{
    if (unit->cgroup_path[0] == '\0') {
        if (!nx_cgroup_available()) {
            if (unit->degrade[0] == '\0') {
                (void)snprintf(unit->degrade, sizeof unit->degrade, "cgroup-off");
            }
            return;
        }
        if (nx_cgroup_create(unit->definition.name, unit->cgroup_path,
                             sizeof unit->cgroup_path) != NX_STATUS_OK) {
            unit->cgroup_path[0] = '\0';
            if (unit->degrade[0] == '\0') {
                (void)snprintf(unit->degrade, sizeof unit->degrade, "cgroup-create");
            }
            return;
        }
        unit->degrade[0] = '\0';
        unit->cgroup_attached = false;
    }
    if (!unit->instance.has_process || unit->cgroup_attached) {
        return;
    }
    if (nx_cgroup_attach(unit->cgroup_path, unit->instance.process.pid) != NX_STATUS_OK) {
        nx_cgroup_release(unit, "cgroup-attach");
        return;
    }
    unit->cgroup_attached = true;
}

static void nx_fill_config(const nx_unit_command *command, const nx_unit_definition *definition,
                           nx_spawn_config *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->argv = command->argv;
    cfg->envp = definition->envc > 0 ? definition->envp : nullptr;
    cfg->working_dir = definition->working_dir[0] != '\0' ? definition->working_dir : nullptr;
    cfg->new_process_group = true;
    cfg->target_uid = definition->target_uid;
    cfg->target_gid = definition->target_gid;
    cfg->target_user = definition->user[0] != '\0' ? definition->user : nullptr;
}

/* Drive the resources the instance still owns towards a confirmed end: the
 * driver escalates and reaps, the manager handles the cgroup. Returns OK only
 * when every resource is confirmed gone, NX_ERR_CLEANUP_PENDING while work
 * remains. */
static nx_status nx_manager_collect_resources(nx_unit *unit)
{
    if (nx_service_instance_cleanup_step(&unit->instance) != NX_STATUS_OK) {
        return NX_ERR_CLEANUP_PENDING;
    }
    if (unit->cgroup_path[0] != '\0' && !nx_cgroup_empty(unit->cgroup_path)) {
        (void)nx_cgroup_kill(unit->cgroup_path);
        return NX_ERR_CLEANUP_PENDING;
    }
    return NX_STATUS_OK;
}

nx_status nx_manager_cleanup_if_idle(nx_unit *unit)
{
    if (unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    /* Only a stopped or failed service may have orphaned resources collected;
     * a running or starting unit owns its process on purpose. */
    if (unit->service.current != NX_SERVICE_FAILED &&
        unit->service.current != NX_SERVICE_STOPPED) {
        return NX_STATUS_OK;
    }
    if (!unit->service.cleanup_pending &&
        !nx_service_instance_owns_resources(&unit->instance)) {
        return NX_STATUS_OK;
    }
    const nx_status collect = nx_manager_collect_resources(unit);
    if (collect != NX_STATUS_OK) {
        return collect;
    }
    if (!unit->service.cleanup_pending) {
        /* Ownership is gone and the service never recorded a cleanup debt:
         * nothing left to reconcile. */
        return NX_STATUS_OK;
    }
    return nx_service_apply(&unit->service, NX_EVENT_CLEANUP_COMPLETED, 0);
}

static nx_status nx_notify_ensure(nx_unit *unit)
{
    if (unit->definition.type != NX_SVC_TYPE_NOTIFY) {
        return NX_STATUS_OK;
    }
    if (unit->notify_fd >= 0) {
        return NX_STATUS_OK;
    }
    if (unit->notify_path[0] == '\0') {
        const nx_capabilities *caps = nx_capabilities_get();
        int written = -1;
        if (caps->notify_dir != nullptr) {
            written = snprintf(unit->notify_path, sizeof unit->notify_path,
                               "%s/%s.sock", caps->notify_dir, unit->definition.name);
        } else {
            written = snprintf(unit->notify_path, sizeof unit->notify_path,
                               "@nx-notify-%d-%s", (int)getpid(), unit->definition.name);
        }
        if (written < 0 || (size_t)written >= sizeof unit->notify_path) {
            unit->notify_path[0] = '\0';
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    unit->notify_fd = nx_notify_open(unit->notify_path);
    if (unit->notify_fd < 0) {
        return NX_ERR_SIGNAL_FAILED;
    }
    return NX_STATUS_OK;
}

static void nx_prepare_start_cfgs(nx_unit *unit)
{
    nx_unit_definition *definition = &unit->definition;
    nx_fill_config(&definition->exec_start, definition, &unit->start_cfg);
    if (definition->exec_start_pre.argc > 0) {
        nx_fill_config(&definition->exec_start_pre, definition, &unit->pre_cfg);
    }
    if (definition->exec_start_post.argc > 0) {
        nx_fill_config(&definition->exec_start_post, definition, &unit->post_cfg);
    }
    if (definition->exec_stop.argc > 0) {
        nx_fill_config(&definition->exec_stop, definition, &unit->stop_cfg);
    }
    if (definition->exec_stop_post.argc > 0) {
        nx_fill_config(&definition->exec_stop_post, definition, &unit->stop_post_cfg);
    }

    if (definition->type == NX_SVC_TYPE_NOTIFY && unit->notify_path[0] != '\0') {
        int n = 0;
        for (; n < definition->envc; ++n) {
            unit->start_envp[n] = definition->env[n];
        }
        const int written = snprintf(unit->notify_env, sizeof unit->notify_env,
                                     "NOTIFY_SOCKET=%s", unit->notify_path);
        if (written > 0 && (size_t)written < sizeof unit->notify_env) {
            unit->start_envp[n] = unit->notify_env;
            n += 1;
        }
        unit->start_envp[n] = nullptr;
        unit->start_cfg.envp = unit->start_envp;
    }
}

static nx_status nx_begin_start(nx_unit *unit)
{
    if (unit->service.current != NX_SERVICE_STOPPED) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    const nx_status notify = nx_notify_ensure(unit);
    if (notify != NX_STATUS_OK) {
        return notify;
    }
    nx_prepare_start_cfgs(unit);

    nx_start_params params;
    memset(&params, 0, sizeof params);
    params.type = unit->definition.type;
    params.remain_after_exit = unit->definition.remain_after_exit;
    params.exec_start = &unit->start_cfg;
    params.exec_start_pre = unit->definition.exec_start_pre.argc > 0 ? &unit->pre_cfg : nullptr;
    params.exec_start_post = unit->definition.exec_start_post.argc > 0 ? &unit->post_cfg : nullptr;
    params.pid_file = unit->definition.pid_file[0] != '\0' ? unit->definition.pid_file : nullptr;
    params.kill_mode = unit->definition.kill_mode;
    params.notify_fd = unit->notify_fd;
    params.ready_timeout_ms = unit->definition.ready_timeout_ms;

    const nx_status status = nx_service_instance_start_begin(&unit->instance, &params);
    if (status != NX_STATUS_OK) {
        return status;
    }
    unit->run_since_ms = nx_now_ms();
    nx_cgroup_track(unit);
    return NX_STATUS_OK;
}

static nx_status nx_begin_stop(nx_unit *unit)
{
    nx_prepare_start_cfgs(unit);
    nx_stop_params params;
    memset(&params, 0, sizeof params);
    params.stop_timeout_ms = unit->definition.stop_timeout_ms;
    params.kill_signal = unit->definition.kill_signal;
    params.kill_mode = unit->definition.kill_mode;
    params.exec_stop = unit->definition.exec_stop.argc > 0 ? &unit->stop_cfg : nullptr;
    params.exec_stop_post =
        unit->definition.exec_stop_post.argc > 0 ? &unit->stop_post_cfg : nullptr;
    return nx_service_instance_stop_begin(&unit->instance, &params);
}

static bool nx_dep_active(const nx_unit *unit)
{
    return unit->service.current == NX_SERVICE_RUNNING ||
           unit->service.current == NX_SERVICE_STARTING ||
           unit->service.current == NX_SERVICE_STOPPING;
}

static nx_status nx_mark_start_closure(nx_manager_control *control, nx_unit *unit)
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
    (void)required;
    for (unsigned i = 0; i < count; ++i) {
        nx_unit *dep = nx_unit_find(&control->registry, ordered[i]);
        if (dep != nullptr && dep->service.current != NX_SERVICE_RUNNING) {
            dep->start_intent = true;
            dep->stop_intent = false;
            dep->restart_intent = false;
        }
    }
    unit->start_intent = true;
    unit->stop_intent = false;
    if (unit->service.current == NX_SERVICE_STOPPING) {
        unit->restart_intent = true;
    }
    return NX_STATUS_OK;
}

/* A request accepted while the unit is up or stopping must be reflected in the
 * state machine's desired state immediately; the scheduling intents alone are
 * an implementation detail and must not be the only record of the request. */
static nx_status nx_note_start_request(nx_unit *unit)
{
    if (unit->service.current == NX_SERVICE_STOPPED ||
        unit->service.current == NX_SERVICE_FAILED) {
        return NX_STATUS_OK;
    }
    return nx_service_apply(&unit->service, NX_EVENT_START_REQUESTED, 0);
}

typedef struct {
    nx_unit *unit;
    nx_unit *reconnect_origin;
    bool reconnect;
} nx_stop_plan_entry;

typedef struct {
    nx_stop_plan_entry entries[NX_UNIT_MAX];
    bool visited[NX_UNIT_MAX];
    unsigned count;
    bool reconnect;
} nx_stop_plan;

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
        if (!nx_dep_active(other) && (plan->reconnect || !pending)) {
            continue;
        }
        for (int r = 0; r < other->definition.requires_count; ++r) {
            if (strcmp(other->definition.requires_names[r], unit->definition.name) == 0) {
                const nx_status status =
                    nx_build_stop_plan_node(control, other, depth + 1, unit, plan);
                if (status != NX_STATUS_OK) {
                    return status;
                }
                break;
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

static bool nx_generation_budget_at_least(const nx_unit *unit, uint64_t needed);

static nx_status nx_build_stop_plan(nx_manager_control *control, nx_unit *unit,
                                    bool reconnect, nx_stop_plan *plan)
{
    memset(plan, 0, sizeof *plan);
    plan->reconnect = reconnect;
    nx_status status = nx_build_stop_plan_node(control, unit, 0, nullptr, plan);
    if (status != NX_STATUS_OK) {
        return status;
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
        if (needed != 0 && !nx_generation_budget_at_least(candidate, needed)) {
            return NX_ERR_ILLEGAL_TRANSITION;
        }
    }
    return NX_STATUS_OK;
}

static void nx_apply_stop_plan(nx_stop_plan *plan, bool reconnect)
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
            unit->start_intent = false;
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
            const nx_status begin = nx_begin_start(unit);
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
        if (other == unit || !nx_dep_active(other)) {
            continue;
        }
        /* Dependents that are already going down (and will come back after
         * this unit restarted) must not pin the unit's stop forever. */
        if (other->stop_intent || other->restart_intent) {
            continue;
        }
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
            if (nx_begin_stop(unit) != NX_STATUS_OK) {
                unit->stop_intent = false;
            }
            unit->stop_intent = false;
            break;
        case NX_SERVICE_STOPPING:
            if (unit->instance.operation.kind != NX_OP_KIND_STOP ||
                nx_operation_is_terminal(&unit->instance.operation)) {
                if (nx_begin_stop(unit) != NX_STATUS_OK) {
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
                 nx_service_instance_owns_resources(instance))) {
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
        nx_cgroup_track(unit);
        if (nx_operation_is_terminal(&instance->operation) &&
            !nx_service_instance_job_pending(instance)) {
            if (unit->service.current == NX_SERVICE_FAILED) {
                (void)nx_manager_cleanup_if_idle(unit);
            }
            if (unit->restart_intent && unit->service.current == NX_SERVICE_STOPPED) {
                unit->restart_intent = false;
                unit->start_intent = true;
            }
            if (unit->cgroup_path[0] != '\0' && unit->service.current == NX_SERVICE_FAILED) {
                (void)nx_cgroup_kill(unit->cgroup_path);
            }
        }
    }
}

static void nx_detect_exit(nx_unit *unit);

static void nx_run_jobs(nx_manager_control *control)
{
    nx_step_jobs(control);
    nx_schedule_starts(control);
    nx_schedule_stops(control);
    nx_step_jobs(control);
}

static bool nx_unit_reloading(const nx_unit *unit)
{
    return unit->instance.operation.kind == NX_OP_KIND_RELOAD &&
           !nx_operation_is_terminal(&unit->instance.operation);
}

/* A lifecycle operation consumes one generation (RELOAD does not). A request
 * that cannot allocate every generation it will need must be refused before
 * any intent or state changes. */
static bool nx_generation_budget_at_least(const nx_unit *unit, uint64_t needed)
{
    return unit->instance.generation_counter <= UINT64_MAX - needed;
}

static nx_status nx_preflight_start_closure(nx_manager_control *control, nx_unit *unit)
{
    const char *ordered[NX_GRAPH_MAX_DEPS];
    bool required[NX_GRAPH_MAX_DEPS];
    unsigned count = 0;
    char error[128] = {0};
    const nx_status status = nx_graph_order_deps(&control->registry, unit, ordered, required,
                                                 &count, error, sizeof error);
    if (status != NX_STATUS_OK) {
        return status;
    }
    for (unsigned i = 0; i < count; ++i) {
        /* Wants are best-effort: their inability to start must not reject the
         * consumer. FAILED dependencies are not reset or restarted by
         * nx_schedule_starts(); required consumers converge through the
         * dependency-failure path instead. Only required dependencies that
         * can actually receive a START need a reserved generation here. */
        if (!required[i]) {
            continue;
        }
        nx_unit *dependency = nx_unit_find(&control->registry, ordered[i]);
        if (dependency == nullptr) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        if ((dependency->service.current == NX_SERVICE_STOPPED ||
             dependency->service.current == NX_SERVICE_STOPPING) &&
            !nx_generation_budget_at_least(dependency, 1)) {
            return NX_ERR_ILLEGAL_TRANSITION;
        }
    }
    return NX_STATUS_OK;
}

nx_status nx_manager_start_unit(nx_manager_control *control, nx_unit *unit)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (nx_unit_reloading(unit)) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    if ((unit->service.current == NX_SERVICE_STOPPED ||
         unit->service.current == NX_SERVICE_FAILED ||
         unit->service.current == NX_SERVICE_STOPPING) &&
        !nx_generation_budget_at_least(unit, 1)) {
        /* An explicit start still has to allocate a START generation, either
         * now or after the in-flight stop finishes. */
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    const nx_status budget = nx_preflight_start_closure(control, unit);
    if (budget != NX_STATUS_OK) {
        return budget;
    }
    if (unit->service.current == NX_SERVICE_FAILED) {
        /* Explicit start on a failed unit is a retry request: it is accepted
         * only after the failed instance released every resource, and it still
         * goes through the start-limit budget. */
        const nx_status reset = nx_manager_reset_failed(control, unit);
        if (reset != NX_STATUS_OK) {
            return reset;
        }
        if (unit->service.current == NX_SERVICE_FAILED) {
            return NX_ERR_CLEANUP_PENDING;
        }
    }
    const nx_status noted = nx_note_start_request(unit);
    if (noted != NX_STATUS_OK) {
        return noted;
    }
    const nx_status status = nx_mark_start_closure(control, unit);
    if (status != NX_STATUS_OK) {
        return status;
    }
    nx_run_jobs(control);
    return NX_STATUS_OK;
}

void nx_manager_pump(nx_manager_control *control)
{
    if (control == nullptr) {
        return;
    }
    nx_run_jobs(control);
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_detect_exit(&control->registry.units[i]);
    }
}

/* Wait for a start while still driving every unit in the manager: sibling
 * dependencies of the same wave must be allowed to progress in parallel
 * instead of freezing behind the caller's single-unit wait. */
nx_status nx_manager_wait_start_closure(nx_manager_control *control, nx_unit *unit,
                                        int timeout_ms)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (unit->service.current != NX_SERVICE_STARTING &&
        unit->service.current != NX_SERVICE_RUNNING) {
        return unit->service.current == NX_SERVICE_FAILED ? NX_ERR_EXEC_FAILED : NX_STATUS_OK;
    }
    const int64_t deadline = (int64_t)nx_now_ms() + (timeout_ms > 0 ? timeout_ms : 1);
    bool observed_running = false;
    int64_t running_at = 0;
    while ((int64_t)nx_now_ms() <= deadline) {
        nx_manager_pump(control);
        if (unit->service.current == NX_SERVICE_FAILED) {
            return NX_ERR_EXEC_FAILED;
        }
        if (unit->service.current == NX_SERVICE_RUNNING && unit->instance.has_process) {
            if (!observed_running) {
                observed_running = true;
                running_at = nx_now_ms();
            } else if (nx_now_ms() - running_at >= 30) {
                return NX_STATUS_OK;
            }
        }
        const struct timespec pause = {0, 2 * 1000000L};
        (void)nanosleep(&pause, nullptr);
    }
    if (unit->service.current == NX_SERVICE_FAILED) {
        return NX_ERR_EXEC_FAILED;
    }
    return unit->service.current == NX_SERVICE_STARTING ? NX_ERR_TIMEOUT : NX_STATUS_OK;
}

nx_status nx_manager_wait_start_unit(nx_unit *unit, int timeout_ms)
{
    if (unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (unit->service.current != NX_SERVICE_STARTING &&
        unit->service.current != NX_SERVICE_RUNNING) {
        return unit->service.current == NX_SERVICE_FAILED ? NX_ERR_EXEC_FAILED : NX_STATUS_OK;
    }

    const int64_t deadline = (int64_t)nx_now_ms() + (timeout_ms > 0 ? timeout_ms : 1);
    bool observed_running = false;
    int64_t running_at = 0;
    while ((int64_t)nx_now_ms() <= deadline) {
        /* Waiting for readiness must not depend on the caller's tick cadence:
         * drive the start job here so a unit with a probe window can settle. */
        if (unit->instance.operation.kind == NX_OP_KIND_START &&
            !nx_operation_is_terminal(&unit->instance.operation)) {
            (void)nx_service_instance_start_step(&unit->instance);
        }
        nx_detect_exit(unit);
        if (unit->service.current == NX_SERVICE_FAILED) {
            return NX_ERR_EXEC_FAILED;
        }
        if (unit->service.current == NX_SERVICE_RUNNING && unit->instance.has_process) {
            if (!observed_running) {
                observed_running = true;
                running_at = nx_now_ms();
            } else if (nx_now_ms() - running_at >= 30) {
                return NX_STATUS_OK;
            }
        }
        const struct timespec pause = {0, 5 * 1000000L};
        (void)nanosleep(&pause, nullptr);
    }
    if (unit->service.current == NX_SERVICE_FAILED) {
        return NX_ERR_EXEC_FAILED;
    }
    return unit->service.current == NX_SERVICE_STARTING ? NX_ERR_TIMEOUT : NX_STATUS_OK;
}

nx_status nx_manager_stop_unit(nx_manager_control *control, nx_unit *unit)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (nx_unit_reloading(unit)) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    if ((unit->service.current == NX_SERVICE_RUNNING ||
         unit->service.current == NX_SERVICE_STARTING) &&
        !nx_generation_budget_at_least(unit, 1)) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    nx_stop_plan plan;
    const nx_status planned = nx_build_stop_plan(control, unit, false, &plan);
    if (planned != NX_STATUS_OK) {
        return planned;
    }
    if (unit->service.current == NX_SERVICE_RUNNING ||
        unit->service.current == NX_SERVICE_STARTING) {
        /* Validate the entire closure before publishing desired=STOPPED. */
        const nx_status noted = nx_service_apply(&unit->service, NX_EVENT_STOP_REQUESTED, 0);
        if (noted != NX_STATUS_OK) {
            return noted;
        }
    }
    if (unit->service.current == NX_SERVICE_STOPPED &&
        unit->service.desired == NX_DESIRED_RUNNING) {
        /* Clean exit under Restart=always leaves STOPPED with desired=RUNNING;
         * an explicit stop must cancel that, not just clear the intent flag. */
        const nx_status noted = nx_service_apply(&unit->service, NX_EVENT_STOP_REQUESTED, 0);
        if (noted != NX_STATUS_OK) {
            return noted;
        }
    }
    if (unit->service.current == NX_SERVICE_STOPPING) {
        /* Cancel a restart that was queued while the stop was still running:
         * desired must flip back to STOPPED now that a stop was re-requested.
         * RUNNING/STARTING stops still go through stop_begin, which requires
         * those states and raises STOP_REQUESTED itself. */
        const nx_status noted = nx_service_apply(&unit->service, NX_EVENT_STOP_REQUESTED, 0);
        if (noted != NX_STATUS_OK) {
            return noted;
        }
    }
    nx_apply_stop_plan(&plan, false);
    nx_run_jobs(control);
    return NX_STATUS_OK;
}

nx_status nx_manager_restart_unit(nx_manager_control *control, nx_unit *unit)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    switch (unit->service.current) {
    case NX_SERVICE_STOPPED:
    case NX_SERVICE_FAILED:
        return nx_manager_start_unit(control, unit);
    case NX_SERVICE_STOPPING:
        /* The in-flight stop already owns its generation; the queued restart
         * still needs one START generation after it. */
        if (!nx_generation_budget_at_least(unit, 1)) {
            return NX_ERR_ILLEGAL_TRANSITION;
        }
        /* The stop in flight must finish first; the restart is merged into it
         * instead of being rejected or interrupting the cleanup. The state
         * machine records the desired state, not just the intent flag. */
        const nx_status noted = nx_note_start_request(unit);
        if (noted != NX_STATUS_OK) {
            return noted;
        }
        unit->restart_intent = true;
        unit->start_intent = false;
        return NX_STATUS_OK;
    case NX_SERVICE_RUNNING:
    case NX_SERVICE_STARTING:
    default:
        break;
    }
    if (!nx_generation_budget_at_least(unit, 2)) {
        /* A RUNNING/STARTING restart is a STOP+START transaction: both legs
         * need their own generation. Refuse before tearing anything down. */
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    nx_stop_plan plan;
    const nx_status planned = nx_build_stop_plan(control, unit, true, &plan);
    if (planned != NX_STATUS_OK) {
        return planned;
    }
    unit->restart_intent = true;
    unit->start_intent = false;
    nx_apply_stop_plan(&plan, true);
    nx_run_jobs(control);
    return NX_STATUS_OK;
}

nx_status nx_manager_reload_unit(nx_manager_control *control, nx_unit *unit)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (unit->definition.exec_reload.argc <= 0) {
        return NX_ERR_UNSUPPORTED;
    }
    if (unit->service.current != NX_SERVICE_RUNNING) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    nx_spawn_config cfg;
    nx_fill_config(&unit->definition.exec_reload, &unit->definition, &cfg);
    nx_reload_params params = {&cfg, NX_RELOAD_TIMEOUT_MS};
    const nx_status status = nx_service_instance_reload_begin(&unit->instance, &params);
    if (status == NX_STATUS_OK) {
        nx_run_jobs(control);
    }
    return status;
}

void nx_unit_supervise(nx_unit *unit, uint64_t now_ms)
{
    if (unit == nullptr) {
        return;
    }
    if (unit->service.current == NX_SERVICE_RUNNING) {
        unit->restart_at_ms = 0;
        return;
    }
    const bool resumable = unit->service.current == NX_SERVICE_FAILED ||
                           (unit->service.current == NX_SERVICE_STOPPED &&
                            unit->service.desired == NX_DESIRED_RUNNING);
    if (!resumable) {
        unit->restart_at_ms = 0;
        return;
    }
    if (unit->definition.restart_policy == NX_RESTART_NONE ||
        unit->service.desired != NX_DESIRED_RUNNING) {
        unit->restart_at_ms = 0;
        return;
    }
    if (unit->definition.start_limit_interval_ms > 0) {
        if (unit->limit_window_start_ms == 0 ||
            now_ms - unit->limit_window_start_ms >=
                (uint64_t)unit->definition.start_limit_interval_ms) {
            unit->limit_window_start_ms = now_ms;
            unit->auto_restarts = 0;
        }
    }
    if (unit->definition.start_limit_interval_ms > 0 &&
        unit->auto_restarts >= (unsigned)unit->definition.start_limit_burst) {
        unit->service.desired = NX_DESIRED_STOPPED;
        unit->restart_at_ms = 0;
        fprintf(stderr, "nx-manager: %s: start limit reached after %u restarts (stage=%s)\n",
                unit->definition.name, unit->auto_restarts,
                nx_service_failure_stage_name(unit->service.failure_stage));
        (void)fflush(stderr);
        return;
    }

    if (unit->restart_at_ms == 0) {
        unit->restart_at_ms = now_ms + (uint64_t)unit->definition.restart_delay_ms;
        return;
    }
    if (now_ms < unit->restart_at_ms) {
        return;
    }
    unit->restart_at_ms = 0;

    if (nx_manager_cleanup_if_idle(unit) != NX_STATUS_OK) {
        return;
    }

    if (unit->service.current == NX_SERVICE_FAILED &&
        nx_service_apply(&unit->service, NX_EVENT_RESET_REQUESTED, 0) != NX_STATUS_OK) {
        fprintf(stderr, "nx-manager: %s: auto restart rejected by state machine\n",
                unit->definition.name);
        (void)fflush(stderr);
        return;
    }

    unit->auto_restarts += 1;
    const nx_status started = nx_begin_start(unit);
    if (started == NX_STATUS_OK) {
        fprintf(stderr, "nx-manager: %s: auto restarted (%u/%u, gen=%llu)\n",
                unit->definition.name, unit->auto_restarts, unit->definition.start_limit_burst,
                (unsigned long long)unit->instance.operation.generation);
    } else {
        fprintf(stderr, "nx-manager: %s: auto restart failed: %s (%u/%u)\n",
                unit->definition.name, nx_service_status_name(started),
                unit->auto_restarts, unit->definition.start_limit_burst);
    }
    (void)fflush(stderr);
}

static void nx_detect_exit(nx_unit *unit)
{
    if (unit->service.current != NX_SERVICE_RUNNING &&
        unit->service.current != NX_SERVICE_STARTING) {
        return;
    }

    nx_reap_result result = NX_REAP_RUNNING;
    int32_t code = 0;
    if (!unit->instance.has_process ||
        !nx_service_instance_poll_exit(&unit->instance, &result, &code)) {
        return;
    }

    if ((unit->definition.kill_mode == NX_KILL_CONTROL_GROUP ||
         unit->definition.kill_mode == NX_KILL_MIXED) &&
        unit->instance.pgid > 1 &&
        nx_runtime_group_alive(unit->instance.pgid)) {
        (void)nx_runtime_kill_group(unit->instance.pgid, SIGTERM);
        for (int i = 0; i < 20 && nx_runtime_group_alive(unit->instance.pgid); ++i) {
            struct timespec pause;
            pause.tv_sec = 0;
            pause.tv_nsec = 10 * 1000000L;
            (void)nanosleep(&pause, nullptr);
        }
        if (nx_runtime_group_alive(unit->instance.pgid)) {
            (void)nx_runtime_kill_group(unit->instance.pgid, SIGKILL);
            for (int i = 0; i < 20 && nx_runtime_group_alive(unit->instance.pgid); ++i) {
                struct timespec pause;
                pause.tv_sec = 0;
                pause.tv_nsec = 5 * 1000000L;
                (void)nanosleep(&pause, nullptr);
            }
        }
        if (nx_runtime_group_alive(unit->instance.pgid)) {
            fprintf(stderr,
                    "nx-manager: %s: process group %d still alive after SIGKILL; "
                    "keeping it owned for cleanup\n",
                    unit->definition.name, unit->instance.pgid);
            (void)fflush(stderr);
        }
    }
    if (unit->instance.pgid <= 0 || !nx_runtime_group_alive(unit->instance.pgid)) {
        unit->instance.pgid = 0;
    }
    if (unit->cgroup_path[0] != '\0' && !nx_cgroup_empty(unit->cgroup_path)) {
        (void)nx_cgroup_kill(unit->cgroup_path);
        if (!nx_cgroup_empty(unit->cgroup_path)) {
            fprintf(stderr,
                    "nx-manager: %s: cgroup still not empty after kill; "
                    "cleanup stays pending\n",
                    unit->definition.name);
            (void)fflush(stderr);
        }
    }

    if (result == NX_REAP_EXITED || result == NX_REAP_SIGNALED) {
        fprintf(stderr, "nx-manager: %s: main process exited (%s code=%d)\n",
                unit->definition.name, result == NX_REAP_SIGNALED ? "signal" : "exit", (int)code);
    } else {
        fprintf(stderr, "nx-manager: %s: main process gone (reaped outside manager)\n",
                unit->definition.name);
    }
    (void)fflush(stderr);

    bool clean = result == NX_REAP_EXITED && code == 0;
    if (!clean && result == NX_REAP_EXITED) {
        for (int i = 0; i < unit->definition.success_exit_code_count; ++i) {
            if (unit->definition.success_exit_codes[i] == code) {
                clean = true;
                break;
            }
        }
    }
    if (clean && unit->definition.restart_policy == NX_RESTART_ALWAYS) {
        unit->run_since_ms = 0;
        if (nx_service_apply(&unit->service, NX_EVENT_CLEAN_EXIT, code) != NX_STATUS_OK) {
            fprintf(stderr, "nx-manager: %s: clean exit rejected by state machine\n",
                    unit->definition.name);
            (void)fflush(stderr);
        }
        return;
    }
    if (clean && unit->definition.restart_policy != NX_RESTART_ALWAYS) {
        unit->run_since_ms = 0;
        unit->restart_at_ms = 0;
        if (nx_service_apply(&unit->service, NX_EVENT_RUNTIME_EXIT, code) == NX_STATUS_OK &&
            nx_manager_cleanup_if_idle(unit) == NX_STATUS_OK) {
            (void)nx_service_apply(&unit->service, NX_EVENT_RESET_REQUESTED, 0);
        }
        return;
    }

    if (nx_service_apply(&unit->service, NX_EVENT_RUNTIME_EXIT, code) != NX_STATUS_OK) {
        fprintf(stderr, "nx-manager: %s: runtime exit rejected by state machine (state=%s)\n",
                unit->definition.name, nx_service_state_name(unit->service.current));
        (void)fflush(stderr);
        return;
    }
    unit->run_since_ms = 0;
    (void)nx_manager_cleanup_if_idle(unit);
}

void nx_manager_shutdown(nx_manager_control *control)
{
    if (control == nullptr) {
        return;
    }

    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        if (unit->service.current == NX_SERVICE_RUNNING ||
            unit->service.current == NX_SERVICE_STARTING) {
            (void)nx_begin_stop(unit);
        }
    }

    const uint64_t deadline = nx_now_ms() + NX_SHUTDOWN_TIMEOUT_MS;
    bool pending = true;
    while (pending && (int64_t)nx_now_ms() < (int64_t)deadline) {
        pending = false;
        for (unsigned i = 0; i < control->registry.count; ++i) {
            nx_unit *unit = &control->registry.units[i];
            if (unit->service.current == NX_SERVICE_STOPPING ||
                nx_service_instance_job_pending(&unit->instance)) {
                (void)nx_service_instance_stop_step(&unit->instance);
            }
            if (unit->service.current == NX_SERVICE_STOPPING ||
                nx_service_instance_job_pending(&unit->instance)) {
                pending = true;
            }
        }
        if (pending) {
            const struct timespec pause = {0, 20 * 1000000L};
            (void)nanosleep(&pause, nullptr);
        }
    }

    const uint64_t collect_deadline = nx_now_ms() + NX_SHUTDOWN_COLLECT_MS;
    unsigned unresolved = 0;
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        nx_status collect = nx_manager_collect_resources(unit);
        while (collect != NX_STATUS_OK && (int64_t)nx_now_ms() < (int64_t)collect_deadline) {
            const struct timespec pause = {0, 5 * 1000000L};
            (void)nanosleep(&pause, nullptr);
            collect = nx_manager_collect_resources(unit);
        }
        if (collect != NX_STATUS_OK) {
            unresolved += 1;
            fprintf(stderr,
                    "nx-manager: %s: shutdown left resources uncollected "
                    "(has_process=%d hook_active=%d pgid=%d cleanup_pending=%d)\n",
                    unit->definition.name, (int)unit->instance.has_process,
                    (int)unit->instance.hook_active, unit->instance.pgid,
                    (int)unit->service.cleanup_pending);
            (void)fflush(stderr);
        }
        if (unit->notify_fd >= 0) {
            nx_notify_close(unit->notify_fd, unit->notify_path);
            unit->notify_fd = -1;
            unit->notify_path[0] = '\0';
        }
        if (collect == NX_STATUS_OK) {
            nx_cgroup_release(unit, nullptr);
        }
    }
    control->shutdown_unresolved = unresolved;
    if (unresolved > 0) {
        fprintf(stderr, "nx-manager: shutdown finished with %u unit(s) still owning "
                        "resources; the manager exits without claiming they were cleaned\n",
                unresolved);
        (void)fflush(stderr);
    }
}

void nx_manager_tick(nx_manager_control *control)
{
    if (control == nullptr) {
        return;
    }
    nx_run_jobs(control);
    const uint64_t now = nx_now_ms();
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_detect_exit(&control->registry.units[i]);
    }
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit_supervise(&control->registry.units[i], now);
    }
    nx_run_jobs(control);
}
