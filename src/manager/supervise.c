#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stddef.h>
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

typedef enum {
    NX_DEP_GATE_READY = 0,
    NX_DEP_GATE_WAIT,
    NX_DEP_GATE_STOPPED,
} nx_dep_gate;

/* Automatic restart is still a start. It must not resurrect a dependent while
 * a required dependency is down, and an explicitly stopped dependency must
 * cancel the dependent's Run intent instead of leaving it parked forever. */
static nx_dep_gate nx_supervise_gate_walk(nx_unit_registry *registry, const nx_unit *unit,
                                           bool visited[NX_UNIT_MAX], int depth)
{
    if (depth > NX_UNIT_MAX) {
        return NX_DEP_GATE_WAIT;
    }
    const ptrdiff_t index = unit - registry->units;
    if (index < 0 || index >= (ptrdiff_t)registry->count || visited[index]) {
        return NX_DEP_GATE_READY;
    }
    visited[index] = true;
    nx_dep_gate gate = NX_DEP_GATE_READY;
    for (int i = 0; i < unit->definition.requires_count; ++i) {
        nx_unit *dep = nx_unit_find(registry, unit->definition.requires_names[i]);
        if (dep == nullptr || dep->service.current == NX_SERVICE_FAILED) {
            gate = NX_DEP_GATE_WAIT;
            continue;
        }
        if (dep->service.current == NX_SERVICE_RUNNING) {
            const nx_dep_gate nested =
                nx_supervise_gate_walk(registry, dep, visited, depth + 1);
            if (nested == NX_DEP_GATE_STOPPED) {
                visited[index] = false;
                return NX_DEP_GATE_STOPPED;
            }
            if (nested == NX_DEP_GATE_WAIT) {
                gate = NX_DEP_GATE_WAIT;
            }
            continue;
        }
        if (dep->service.current == NX_SERVICE_STOPPED && !dep->start_intent &&
            dep->service.desired != NX_DESIRED_RUNNING) {
            visited[index] = false;
            return NX_DEP_GATE_STOPPED;
        }
        gate = NX_DEP_GATE_WAIT;
    }
    visited[index] = false;
    return gate;
}

static nx_dep_gate nx_supervise_dependency_gate(nx_unit_registry *registry,
                                                const nx_unit *unit)
{
    bool visited[NX_UNIT_MAX] = {false};
    return nx_supervise_gate_walk(registry, unit, visited, 0);
}

void nx_unit_supervise(nx_unit_registry *registry, nx_unit *unit, uint64_t now_ms)
{
    if (unit == nullptr) {
        return;
    }
    if (unit->service.current == NX_SERVICE_RUNNING) {
        unit->restart_at_ms = 0;
        return;
    }
    if (unit->service.start_after_cleanup) {
        /* An explicit START queued behind failed cleanup is not an automatic
         * restart: once the barrier clears, reset the failed record and hand
         * the request back to the normal scheduler. That path still validates
         * Requires and generation budget; no Restart= delay or automatic
         * restart budget is consumed. */
        if (nx_manager_cleanup_if_idle(unit) != NX_STATUS_OK) {
            return;
        }
        if (nx_service_apply(&unit->service, NX_EVENT_RESET_REQUESTED, 0) != NX_STATUS_OK) {
            return;
        }
        unit->start_intent = true;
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
    const nx_dep_gate gate = nx_supervise_dependency_gate(registry, unit);
    if (gate == NX_DEP_GATE_STOPPED) {
        fprintf(stderr, "nx-manager: %s: auto restart cancelled; required dependency stopped\n",
                unit->definition.name);
        (void)fflush(stderr);
        unit->restart_at_ms = 0;
        (void)nx_service_apply(&unit->service, NX_EVENT_STOP_REQUESTED, 0);
        return;
    }
    if (gate == NX_DEP_GATE_WAIT) {
        /* Keep the Run intent, but do not burn restart delay or start-limit
         * budget while a required dependency is not running. */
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
        /* The start limit removes the Run intent through the state machine.
         * Directly writing desired would leave start_after_cleanup (or a
         * queued restart marker) orphaned and could violate the invariant. */
        if (nx_service_apply(&unit->service, NX_EVENT_STOP_REQUESTED, 0) != NX_STATUS_OK) {
            fprintf(stderr, "nx-manager: %s: start limit could not clear desired state\n",
                    unit->definition.name);
            (void)fflush(stderr);
        }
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
    const nx_status started = nx_orch_begin_start(unit);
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

void nx_orch_detect_exit(nx_unit *unit)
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
        /* Send TERM once and return to the event loop. The cleanup progression
         * keeps the group owned and sends KILL after the grace deadline; a
         * blocking sleep here would stall every independent IPC client. */
        (void)nx_runtime_kill_group(unit->instance.pgid, SIGTERM);
        unit->instance.group_kill_deadline_ms = nx_orch_now_ms() + 200;
    }
    if (unit->instance.pgid <= 0 || !nx_runtime_group_alive(unit->instance.pgid)) {
        unit->instance.pgid = 0;
        unit->instance.group_kill_deadline_ms = 0;
    }
    if (!nx_orch_cgroup_idle(unit)) {
        (void)nx_cgroup_kill_once(unit->cgroup_path);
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
    if (clean) {
        unit->run_since_ms = 0;
        unit->restart_at_ms = 0;
        if (nx_service_apply(&unit->service, NX_EVENT_CLEAN_EXIT, code) != NX_STATUS_OK) {
            fprintf(stderr, "nx-manager: %s: clean exit rejected by state machine\n",
                    unit->definition.name);
            (void)fflush(stderr);
            return;
        }
        if (unit->definition.restart_policy != NX_RESTART_ALWAYS) {
            /* A clean exit without Restart=always is inactive, not a failure.
             * CLEAN_EXIT leaves desired untouched, so cancel the Run intent
             * explicitly instead of routing this through RUNTIME_EXIT. */
            if (nx_service_apply(&unit->service, NX_EVENT_STOP_REQUESTED, 0) !=
                NX_STATUS_OK) {
                fprintf(stderr,
                        "nx-manager: %s: clean exit could not clear desired state\n",
                        unit->definition.name);
                (void)fflush(stderr);
            }
        }
        /* Close an in-flight reload before cleanup reaps its hook; a reaped
         * handle must not later be mistaken for a completed ExecReload. */
        (void)nx_service_instance_reload_step(&unit->instance);
        (void)nx_manager_cleanup_if_idle(unit);
        return;
    }

    if (nx_service_apply(&unit->service, NX_EVENT_RUNTIME_EXIT, code) != NX_STATUS_OK) {
        fprintf(stderr, "nx-manager: %s: runtime exit rejected by state machine (state=%s)\n",
                unit->definition.name, nx_service_state_name(unit->service.current));
        (void)fflush(stderr);
        return;
    }
    unit->run_since_ms = 0;
    (void)nx_service_instance_reload_step(&unit->instance);
    (void)nx_manager_cleanup_if_idle(unit);
}

/* Shutdown is still a stop: a dependency must outlive every active unit that
 * requires it. Starting every stop in registry order could tear a dependency
 * down while its dependents were still running. */
static bool nx_shutdown_has_live_dependents(const nx_manager_control *control,
                                            const nx_unit *unit)
{
    for (unsigned i = 0; i < control->registry.count; ++i) {
        const nx_unit *other = &control->registry.units[i];
        if (other == unit || !nx_orch_dep_active(other)) {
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

void nx_manager_shutdown(nx_manager_control *control)
{
    if (control == nullptr) {
        return;
    }

    /* Shutdown cancels every queued run intent. Otherwise a unit waiting for
     * RestartSec or a dependency could start again while the manager is trying
     * to converge to STOPPED. */
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        unit->start_intent = false;
        unit->restart_intent = false;
        unit->reconnect_after[0] = '\0';
        unit->reconnect_generation = 0;
        unit->restart_at_ms = 0;
    }

    const uint64_t deadline = nx_orch_now_ms() + NX_SHUTDOWN_TIMEOUT_MS;
    bool pending = true;
    while (pending && (int64_t)nx_orch_now_ms() < (int64_t)deadline) {
        pending = false;
        for (unsigned i = 0; i < control->registry.count; ++i) {
            nx_unit *unit = &control->registry.units[i];
            if ((unit->service.current == NX_SERVICE_RUNNING ||
                 unit->service.current == NX_SERVICE_STARTING) &&
                !nx_shutdown_has_live_dependents(control, unit)) {
                const nx_status began = nx_orch_begin_stop(unit);
                if (began != NX_STATUS_OK && began != NX_ERR_ILLEGAL_TRANSITION) {
                    fprintf(stderr, "nx-manager: %s: shutdown stop rejected: %s\n",
                            unit->definition.name, nx_service_status_name(began));
                    (void)fflush(stderr);
                }
            }
            if (nx_service_instance_job_pending(&unit->instance)) {
                /* A leftover START job must not keep the shutdown loop alive
                 * forever (stop_step only advances STOP operations). Cancel a
                 * queued start on a stopped unit; let other operation kinds
                 * finish their own cleanup stages. */
                if (unit->service.current == NX_SERVICE_STOPPED &&
                    unit->instance.operation.kind == NX_OP_KIND_START &&
                    !nx_operation_is_terminal(&unit->instance.operation)) {
                    nx_service_instance_cancel_start(&unit->instance);
                } else if (unit->instance.operation.kind == NX_OP_KIND_START) {
                    (void)nx_service_instance_start_step(&unit->instance);
                } else if (unit->instance.operation.kind == NX_OP_KIND_RELOAD) {
                    (void)nx_service_instance_reload_step(&unit->instance);
                }
            }
            if (unit->service.current == NX_SERVICE_STOPPING ||
                unit->instance.operation.kind == NX_OP_KIND_STOP) {
                (void)nx_service_instance_stop_step(&unit->instance);
            }
            if (nx_orch_dep_active(unit) ||
                nx_service_instance_job_pending(&unit->instance)) {
                pending = true;
            }
        }
        if (pending) {
            const struct timespec pause = {0, 20 * 1000000L};
            (void)nanosleep(&pause, nullptr);
        }
    }

    const uint64_t collect_deadline = nx_orch_now_ms() + NX_SHUTDOWN_COLLECT_MS;
    unsigned unresolved = 0;
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        nx_status collect = nx_orch_collect_resources(unit);
        while (collect != NX_STATUS_OK && (int64_t)nx_orch_now_ms() < (int64_t)collect_deadline) {
            const struct timespec pause = {0, 5 * 1000000L};
            (void)nanosleep(&pause, nullptr);
            collect = nx_orch_collect_resources(unit);
        }
        bool unresolved_unit = false;
        if (nx_orch_dep_active(unit) ||
            nx_service_instance_job_pending(&unit->instance)) {
            unresolved_unit = true;
            fprintf(stderr,
                    "nx-manager: %s: shutdown deadline expired before the unit "
                    "reached a terminal lifecycle state (state=%s)\n",
                    unit->definition.name, nx_service_state_name(unit->service.current));
            (void)fflush(stderr);
        }
        if (collect != NX_STATUS_OK) {
            unresolved_unit = true;
            fprintf(stderr,
                    "nx-manager: %s: shutdown left resources uncollected "
                    "(has_process=%d hook_active=%d pgid=%d cleanup_pending=%d)\n",
                    unit->definition.name, (int)unit->instance.has_process,
                    (int)unit->instance.hook_active, unit->instance.pgid,
                    (int)unit->service.cleanup_pending);
            (void)fflush(stderr);
        }
        if (collect == NX_STATUS_OK && unit->service.cleanup_pending &&
            nx_service_apply(&unit->service, NX_EVENT_CLEANUP_COMPLETED, 0) !=
                NX_STATUS_OK) {
            /* Resources are gone but the service still records cleanup debt.
             * Do not report a clean shutdown while the state machine says a
             * failure cleanup is outstanding. */
            unresolved_unit = true;
            fprintf(stderr, "nx-manager: shutdown could not clear a unit's cleanup debt\n");
            (void)fflush(stderr);
        }
        if (unresolved_unit) {
            unresolved += 1;
        }
        if (unit->notify_fd >= 0) {
            nx_notify_close(unit->notify_fd, unit->notify_path);
            unit->notify_fd = -1;
            unit->notify_path[0] = '\0';
        }
        if (collect == NX_STATUS_OK) {
            nx_orch_cgroup_release(unit, nullptr);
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
    nx_orch_run_jobs(control);
    const uint64_t now = nx_orch_now_ms();
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_orch_detect_exit(&control->registry.units[i]);
    }
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit_supervise(&control->registry, &control->registry.units[i], now);
        nx_orch_notify_release_idle(&control->registry.units[i]);
    }
    nx_orch_run_jobs(control);
}
