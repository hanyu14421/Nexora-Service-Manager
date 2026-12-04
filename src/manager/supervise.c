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

void nx_unit_supervise(nx_unit *unit, uint64_t now_ms)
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
            (void)nx_orch_begin_stop(unit);
        }
    }

    const uint64_t deadline = nx_orch_now_ms() + NX_SHUTDOWN_TIMEOUT_MS;
    bool pending = true;
    while (pending && (int64_t)nx_orch_now_ms() < (int64_t)deadline) {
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
        nx_unit_supervise(&control->registry.units[i], now);
    }
    nx_orch_run_jobs(control);
}
