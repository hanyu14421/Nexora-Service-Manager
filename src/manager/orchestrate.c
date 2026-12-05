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
#include <nx/phase_policy.h>
#include <nx/runtime.h>
#include <nx/service.h>
#include <nx/unit.h>

#include "orchestrate_internal.h"

uint64_t nx_orch_now_ms(void)
{
    struct timespec now = {0};
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        /* A failed monotonic read must not be treated as a valid zero epoch:
         * returning the initialized zero keeps deadline arithmetic defined. */
        return 0;
    }
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)(now.tv_nsec / 1000000);
}

bool nx_orch_cgroup_release(nx_unit *unit, const char *reason)
{
    bool released = true;
    if (unit->cgroup_path[0] != '\0') {
        const nx_status killed = nx_cgroup_kill(unit->cgroup_path);
        const nx_status destroyed = killed == NX_STATUS_OK
                                        ? nx_cgroup_destroy(unit->cgroup_path)
                                        : NX_ERR_CLEANUP_PENDING;
        released = killed == NX_STATUS_OK && destroyed == NX_STATUS_OK;
        if (released) {
            unit->cgroup_path[0] = '\0';
        }
    }
    unit->cgroup_attached = false;
    if (!released && unit->degrade[0] == '\0') {
        (void)snprintf(unit->degrade, sizeof unit->degrade, "cgroup-release");
    } else if (reason != nullptr && unit->degrade[0] == '\0') {
        (void)snprintf(unit->degrade, sizeof unit->degrade, "%s", reason);
    }
    return released;
}

void nx_orch_cgroup_track(nx_unit *unit)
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
        nx_orch_cgroup_release(unit, "cgroup-attach");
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

bool nx_orch_cgroup_idle(const nx_unit *unit)
{
    return unit == nullptr || unit->cgroup_path[0] == '\0' ||
           nx_cgroup_empty(unit->cgroup_path);
}

/* Drive the resources the instance still owns towards a confirmed end: the
 * driver escalates and reaps, the manager handles the cgroup. Returns OK only
 * when every resource is confirmed gone, NX_ERR_CLEANUP_PENDING while work
 * remains. */
nx_status nx_orch_collect_resources(nx_unit *unit)
{
    if (nx_service_instance_cleanup_step(&unit->instance) != NX_STATUS_OK) {
        return NX_ERR_CLEANUP_PENDING;
    }
    if (!nx_orch_cgroup_idle(unit)) {
        /* Keep the IPC/event-loop thread responsive: one kill sweep, then let
         * the next tick/cleanup step retry if members are still exiting. */
        (void)nx_cgroup_kill_once(unit->cgroup_path);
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
        !nx_service_instance_owns_resources(&unit->instance) && nx_orch_cgroup_idle(unit)) {
        nx_orch_notify_release_idle(unit);
        return NX_STATUS_OK;
    }
    const nx_status collect = nx_orch_collect_resources(unit);
    if (collect != NX_STATUS_OK) {
        return collect;
    }
    if (!unit->service.cleanup_pending) {
        /* Ownership is gone and the service never recorded a cleanup debt:
         * nothing left to reconcile. */
        nx_orch_notify_release_idle(unit);
        return NX_STATUS_OK;
    }
    const nx_status cleared = nx_service_apply(&unit->service, NX_EVENT_CLEANUP_COMPLETED, 0);
    if (cleared == NX_STATUS_OK) {
        nx_orch_notify_release_idle(unit);
    }
    return cleared;
}

void nx_orch_notify_release_idle(nx_unit *unit)
{
    if (unit == nullptr || unit->notify_fd < 0) {
        return;
    }
    if (unit->service.current != NX_SERVICE_STOPPED &&
        unit->service.current != NX_SERVICE_FAILED) {
        return;
    }
    if (!nx_operation_is_terminal(&unit->instance.operation) ||
        nx_service_instance_job_pending(&unit->instance)) {
        return;
    }
    /* The service is no longer active and no lifecycle job is running. Close
     * the notify socket now; a later start re-creates it. Keeping it open made
     * a stopped notify Unit non-removable across daemon-reload. */
    nx_notify_close(unit->notify_fd, unit->notify_path);
    unit->notify_fd = -1;
    unit->notify_path[0] = '\0';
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
    for (int i = 0; i < definition->exec_start_pre_count; ++i) {
        nx_fill_config(&definition->exec_start_pre[i], definition, &unit->pre_cfg[i]);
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

nx_status nx_orch_begin_start(nx_unit *unit)
{
    if (unit->service.current != NX_SERVICE_STOPPED) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    if (unit->instance.has_process || unit->instance.hook_active ||
        (unit->instance.pgid > 0 && nx_runtime_group_alive(unit->instance.pgid)) ||
        !nx_orch_cgroup_idle(unit)) {
        /* START must not attach a new process to an old cgroup or reuse a
         * handle the cleanup path still owns. The state-machine API covers the
         * process/hook/group; the cgroup barrier is Manager-owned. */
        return NX_ERR_CLEANUP_PENDING;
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
    params.exec_start_pre = unit->definition.exec_start_pre_count > 0 ? &unit->pre_cfg[0] : nullptr;
    params.exec_start_pre_count = unit->definition.exec_start_pre_count;
    params.exec_start_post = unit->definition.exec_start_post.argc > 0 ? &unit->post_cfg : nullptr;
    params.pid_file = unit->definition.pid_file[0] != '\0' ? unit->definition.pid_file : nullptr;
    params.kill_mode = unit->definition.kill_mode;
    params.notify_fd = unit->notify_fd;
    params.ready_timeout_ms = unit->definition.ready_timeout_ms;

    const nx_status status = nx_service_instance_start_begin(&unit->instance, &params);
    if (status != NX_STATUS_OK) {
        return status;
    }
    unit->run_since_ms = nx_orch_now_ms();
    nx_orch_cgroup_track(unit);
    return NX_STATUS_OK;
}

nx_status nx_orch_begin_stop(nx_unit *unit)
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

static bool nx_unit_reloading(const nx_unit *unit)
{
    return unit->instance.operation.kind == NX_OP_KIND_RELOAD &&
           !nx_operation_is_terminal(&unit->instance.operation);
}

/* A lifecycle operation consumes one generation (RELOAD does not). A request
 * that cannot allocate every generation it will need must be refused before
 * any intent or state changes. */
bool nx_orch_generation_budget_at_least(const nx_unit *unit, uint64_t needed)
{
    return unit->instance.generation_counter <= UINT64_MAX - needed;
}

static nx_status nx_orch_preflight_start_closure(nx_manager_control *control, nx_unit *unit)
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
            !nx_orch_generation_budget_at_least(dependency, 1)) {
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
        !nx_orch_generation_budget_at_least(unit, 1)) {
        /* An explicit start still has to allocate a START generation, either
         * now or after the in-flight stop finishes. */
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    const nx_status budget = nx_orch_preflight_start_closure(control, unit);
    if (budget != NX_STATUS_OK) {
        return budget;
    }
    if (unit->service.current == NX_SERVICE_STOPPED &&
        (unit->instance.has_process || unit->instance.hook_active ||
         (unit->instance.pgid > 0 && nx_runtime_group_alive(unit->instance.pgid)) ||
         !nx_orch_cgroup_idle(unit))) {
        /* A stopped Unit can still retain a handle or an uncollected cgroup
         * until the next cleanup tick. Drive one cleanup step, then reject only
         * if the debt is still present; a settled handle can start immediately. */
        (void)nx_manager_cleanup_if_idle(unit);
        if (unit->instance.has_process || unit->instance.hook_active ||
            (unit->instance.pgid > 0 &&
             nx_runtime_group_alive(unit->instance.pgid)) ||
            !nx_orch_cgroup_idle(unit)) {
            return NX_ERR_CLEANUP_PENDING;
        }
    }
    if (unit->service.current == NX_SERVICE_FAILED) {
        /* Explicit start on a failed unit is a retry request. If cleanup is
         * still running, keep the request instead of rejecting it: the state
         * machine records start_after_cleanup and the supervisor starts the
         * unit as soon as the cleanup barrier is satisfied. A later STOP can
         * cancel the queued intent. */
        if (unit->service.cleanup_pending) {
            const nx_status deferred =
                nx_service_apply(&unit->service, NX_EVENT_START_REQUESTED, 0);
            if (deferred != NX_STATUS_OK) {
                return deferred;
            }
            unit->start_intent = true;
            unit->stop_intent = false;
            unit->restart_intent = false;
            const nx_status closure = nx_orch_mark_start_closure(control, unit);
            if (closure != NX_STATUS_OK) {
                return closure;
            }
            nx_orch_run_jobs(control);
            return NX_STATUS_OK;
        }
        const nx_status reset = nx_manager_reset_failed(control, unit);
        if (reset != NX_STATUS_OK) {
            return reset;
        }
        if (unit->service.current == NX_SERVICE_FAILED) {
            return NX_ERR_CLEANUP_PENDING;
        }
    }
    const nx_status noted = nx_orch_note_start_request(unit);
    if (noted != NX_STATUS_OK) {
        return noted;
    }
    const nx_status status = nx_orch_mark_start_closure(control, unit);
    if (status != NX_STATUS_OK) {
        return status;
    }
    nx_orch_run_jobs(control);
    return NX_STATUS_OK;
}

void nx_manager_pump(nx_manager_control *control)
{
    if (control == nullptr) {
        return;
    }
    nx_manager_operation_drain(control);
    nx_manager_activation_drain(control);
    nx_orch_run_jobs(control);
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_orch_detect_exit(&control->registry.units[i]);
    }
    nx_orch_enforce_binds(control);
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
    const int64_t deadline = (int64_t)nx_orch_now_ms() + (timeout_ms > 0 ? timeout_ms : 1);
    bool observed_running = false;
    int64_t running_at = 0;
    while ((int64_t)nx_orch_now_ms() <= deadline) {
        nx_manager_pump(control);
        if (unit->service.current == NX_SERVICE_FAILED) {
            return NX_ERR_EXEC_FAILED;
        }
        if (unit->service.current == NX_SERVICE_RUNNING &&
            (unit->instance.has_process || unit->definition.is_target)) {
            if (!observed_running) {
                observed_running = true;
                running_at = nx_orch_now_ms();
            } else if (nx_orch_now_ms() - running_at >= 30) {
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

    const int64_t deadline = (int64_t)nx_orch_now_ms() + (timeout_ms > 0 ? timeout_ms : 1);
    bool observed_running = false;
    int64_t running_at = 0;
    while ((int64_t)nx_orch_now_ms() <= deadline) {
        /* Waiting for readiness must not depend on the caller's tick cadence:
         * drive the start job here so a unit with a probe window can settle. */
        if (unit->instance.operation.kind == NX_OP_KIND_START &&
            !nx_operation_is_terminal(&unit->instance.operation)) {
            (void)nx_service_instance_start_step(&unit->instance);
        }
        nx_orch_detect_exit(unit);
        if (unit->service.current == NX_SERVICE_FAILED) {
            return NX_ERR_EXEC_FAILED;
        }
        if (unit->service.current == NX_SERVICE_RUNNING &&
            (unit->instance.has_process || unit->definition.is_target)) {
            if (!observed_running) {
                observed_running = true;
                running_at = nx_orch_now_ms();
            } else if (nx_orch_now_ms() - running_at >= 30) {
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
        !nx_orch_generation_budget_at_least(unit, 1)) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    nx_stop_plan plan;
    const nx_status planned = nx_orch_build_stop_plan(control, unit, false, &plan);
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
    if (unit->service.current == NX_SERVICE_FAILED) {
        /* STOP also cancels a START queued behind failed cleanup. The failed
         * state itself is preserved until cleanup completes and is reset by
         * the normal stop path, never by clearing flags alone. */
        const nx_status noted = nx_service_apply(&unit->service, NX_EVENT_STOP_REQUESTED, 0);
        if (noted != NX_STATUS_OK) {
            return noted;
        }
        unit->start_intent = false;
    }
    nx_orch_apply_stop_plan(&plan, false);
    nx_orch_run_jobs(control);
    return NX_STATUS_OK;
}

nx_status nx_manager_restart_unit(nx_manager_control *control, nx_unit *unit)
{
    if (control == nullptr || unit == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (nx_unit_reloading(unit)) {
        /* A restart would need to open a STOP operation while ExecReload still
         * owns the hook. Refuse instead of silently dropping the restart when
         * the reload later completes. */
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    switch (unit->service.current) {
    case NX_SERVICE_STOPPED:
    case NX_SERVICE_FAILED:
        return nx_manager_start_unit(control, unit);
    case NX_SERVICE_STOPPING:
        /* Late restart after an independent STOP already began: only the root
         * is queued. Dependents stopped by that earlier STOP closure are not
         * resurrected; restarting a dependency does not turn a completed
         * explicit stop into a new restart transaction. */
        /* The in-flight stop already owns its generation; the queued restart
         * still needs one START generation after it. */
        if (!nx_orch_generation_budget_at_least(unit, 1)) {
            return NX_ERR_ILLEGAL_TRANSITION;
        }
        /* The stop in flight must finish first; the restart is merged into it
         * instead of being rejected or interrupting the cleanup. The state
         * machine records the desired state, not just the intent flag. */
        const nx_status noted = nx_orch_note_start_request(unit);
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
    if (!nx_orch_generation_budget_at_least(unit, 2)) {
        /* A RUNNING/STARTING restart is a STOP+START transaction: both legs
         * need their own generation. Refuse before tearing anything down. */
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    nx_stop_plan plan;
    const nx_status planned = nx_orch_build_stop_plan(control, unit, true, &plan);
    if (planned != NX_STATUS_OK) {
        return planned;
    }
    unit->restart_intent = true;
    unit->start_intent = false;
    nx_orch_apply_stop_plan(&plan, true);
    nx_orch_run_jobs(control);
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
    const int configured = unit->definition.reload_timeout_ms;
    const uint32_t timeout = nx_phase_timeout_ms(
        NX_PHASE_RELOAD_EXEC, configured > 0 ? (uint32_t)configured : 0u);
    nx_reload_params params = {&cfg, (int)timeout};
    const nx_status status = nx_service_instance_reload_begin(&unit->instance, &params);
    if (status == NX_STATUS_OK) {
        nx_orch_run_jobs(control);
    }
    return status;
}

