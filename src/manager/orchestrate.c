#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <nx/cgroup.h>
#include <nx/control.h>
#include <nx/graph.h>
#include <nx/instance.h>
#include <nx/runtime.h>
#include <nx/service.h>
#include <nx/unit.h>

#define NX_DEPS_DEPTH_MAX 8
#define NX_NOTIFY_DIR "/run/nx-notify"
#define NX_RELOAD_TIMEOUT_MS 30000

static uint64_t nx_now_ms(void)
{
    struct timespec now;
    (void)clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)(now.tv_nsec / 1000000);
}

static void nx_fill_config(const nx_unit_command *command, const nx_unit_definition *definition,
                           nx_spawn_config *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->argv = command->argv;
    cfg->envp = definition->envc > 0 ? definition->envp : NULL;
    cfg->working_dir = definition->working_dir[0] != '\0' ? definition->working_dir : NULL;
    cfg->new_process_group = true;
    cfg->target_uid = definition->target_uid;
    cfg->target_gid = definition->target_gid;
    cfg->target_user = definition->user[0] != '\0' ? definition->user : NULL;
}

nx_status nx_manager_cleanup_if_idle(nx_unit *unit)
{
    if (unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (unit->instance.has_process || !unit->service.cleanup_pending) {
        return NX_STATUS_OK;
    }
    if (unit->definition.kill_mode == NX_KILL_CONTROL_GROUP && unit->instance.pgid > 1 &&
        nx_runtime_group_alive(unit->instance.pgid)) {
        return NX_STATUS_OK;
    }
    if (unit->cgroup_path[0] != '\0' && !nx_cgroup_empty(unit->cgroup_path)) {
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

        const char *dirs[] = {NX_NOTIFY_DIR, "/tmp/nexora-notify"};
        const char *chosen = NULL;
        for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) {
            if (mkdir(dirs[i], 0700) == 0 || errno == EEXIST) {
                chosen = dirs[i];
                break;
            }
        }
        if (chosen == NULL) {
            return NX_ERR_SIGNAL_FAILED;
        }
        const int written = snprintf(unit->notify_path, sizeof unit->notify_path,
                                     "%s/%s.sock", chosen, unit->definition.name);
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

static nx_status nx_start_self(nx_unit *unit)
{
    if (unit->service.current == NX_SERVICE_RUNNING ||
        unit->service.current == NX_SERVICE_STARTING) {
        return NX_STATUS_OK;
    }
    if (unit->service.current != NX_SERVICE_STOPPED) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    const nx_status notify = nx_notify_ensure(unit);
    if (notify != NX_STATUS_OK) {
        return notify;
    }

    nx_start_params params;
    memset(&params, 0, sizeof params);
    params.type = unit->definition.type;
    params.remain_after_exit = unit->definition.remain_after_exit;
    nx_spawn_config start_cfg;
    nx_fill_config(&unit->definition.exec_start, &unit->definition, &start_cfg);

    char notify_entry[NX_UNIT_ARG_MAX];
    const char *envp_local[NX_UNIT_ENV_MAX + 2];
    if (unit->definition.type == NX_SVC_TYPE_NOTIFY && unit->notify_path[0] != '\0') {
        int n = 0;
        for (; n < unit->definition.envc; ++n) {
            envp_local[n] = unit->definition.env[n];
        }
        const int written = snprintf(notify_entry, sizeof notify_entry, "NOTIFY_SOCKET=%s",
                                     unit->notify_path);
        if (written > 0 && (size_t)written < sizeof notify_entry) {
            envp_local[n] = notify_entry;
            n += 1;
        }
        envp_local[n] = NULL;
        start_cfg.envp = envp_local;
    }
    params.exec_start = &start_cfg;

    nx_spawn_config pre_cfg;
    if (unit->definition.exec_start_pre.argc > 0) {
        nx_fill_config(&unit->definition.exec_start_pre, &unit->definition, &pre_cfg);
        params.exec_start_pre = &pre_cfg;
    }
    nx_spawn_config post_cfg;
    if (unit->definition.exec_start_post.argc > 0) {
        nx_fill_config(&unit->definition.exec_start_post, &unit->definition, &post_cfg);
        params.exec_start_post = &post_cfg;
    }
    params.pid_file = unit->definition.pid_file[0] != '\0' ? unit->definition.pid_file : NULL;
    params.kill_mode = unit->definition.kill_mode;
    params.notify_fd = unit->notify_fd;
    params.ready_timeout_ms = unit->definition.ready_timeout_ms;

    if (unit->cgroup_path[0] == '\0' && nx_cgroup_available()) {
        (void)nx_cgroup_create(unit->definition.name, unit->cgroup_path,
                               sizeof unit->cgroup_path);
    }

    unit->busy = true;
    const nx_status status = nx_service_instance_start(&unit->instance, &params);
    unit->busy = false;

    if (status == NX_STATUS_OK) {
        unit->run_since_ms = nx_now_ms();
        if (unit->cgroup_path[0] != '\0' && unit->instance.has_process) {
            if (nx_cgroup_attach(unit->cgroup_path, unit->instance.process.pid) != NX_STATUS_OK) {
                nx_cgroup_kill(unit->cgroup_path);
                nx_cgroup_destroy(unit->cgroup_path);
                unit->cgroup_path[0] = '\0';
            }
        }
    } else if (unit->cgroup_path[0] != '\0') {
        nx_cgroup_kill(unit->cgroup_path);
        nx_cgroup_destroy(unit->cgroup_path);
        unit->cgroup_path[0] = '\0';
    }
    return status;
}

static void nx_notify_release(nx_unit *unit)
{
    if (unit->notify_fd >= 0) {
        nx_notify_close(unit->notify_fd, unit->notify_path);
        unit->notify_fd = -1;
        unit->notify_path[0] = '\0';
    }
}

static nx_status nx_stop_self(nx_unit *unit)
{
    switch (unit->service.current) {
    case NX_SERVICE_STOPPED:
        nx_notify_release(unit);
        return NX_STATUS_OK;
    case NX_SERVICE_FAILED: {
        if (nx_manager_cleanup_if_idle(unit) != NX_STATUS_OK) {
            return NX_ERR_CLEANUP_PENDING;
        }
        nx_notify_release(unit);
        unit->restart_at_ms = 0;
        unit->auto_restarts = 0;
        unit->run_since_ms = 0;
        return nx_service_apply(&unit->service, NX_EVENT_RESET_REQUESTED, 0);
    }
    case NX_SERVICE_STOPPING:
        return NX_ERR_ILLEGAL_TRANSITION;
    case NX_SERVICE_RUNNING:
    case NX_SERVICE_STARTING:
    default:
        break;
    }

    nx_stop_params params;
    memset(&params, 0, sizeof params);
    params.stop_timeout_ms = unit->definition.stop_timeout_ms;
    params.kill_signal = unit->definition.kill_signal;
    params.kill_mode = unit->definition.kill_mode;
    nx_spawn_config stop_cfg;
    if (unit->definition.exec_stop.argc > 0) {
        nx_fill_config(&unit->definition.exec_stop, &unit->definition, &stop_cfg);
        params.exec_stop = &stop_cfg;
    }

    unit->busy = true;
    const nx_status status = nx_service_instance_stop(&unit->instance, &params);
    unit->busy = false;

    unit->restart_at_ms = 0;
    unit->auto_restarts = 0;
    unit->limit_window_start_ms = 0;
    unit->run_since_ms = 0;
    if (unit->cgroup_path[0] != '\0') {
        nx_cgroup_kill(unit->cgroup_path);
        nx_cgroup_destroy(unit->cgroup_path);
        unit->cgroup_path[0] = '\0';
    }
    if (status == NX_STATUS_OK && unit->definition.exec_stop_post.argc > 0 &&
        unit->service.current == NX_SERVICE_STOPPED) {
        nx_spawn_config cfg;
        nx_fill_config(&unit->definition.exec_stop_post, &unit->definition, &cfg);
        int32_t hook_code = 0;
        const nx_status hook = nx_runtime_run_sync(&cfg, unit->instance.operation.generation,
                                                  unit->definition.stop_timeout_ms, &hook_code);
        if (hook != NX_STATUS_OK || hook_code != 0) {
            fprintf(stderr, "nx-manager: %s: ExecStopPost failed (%s code=%d)\n",
                    unit->definition.name, nx_service_status_name(hook), (int)hook_code);
            (void)fflush(stderr);
        }
    }
    nx_notify_release(unit);
    return status;
}

static nx_status nx_start_recursive(nx_manager_control *control, nx_unit *unit, int depth)
{
    if (control == NULL || unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (depth > NX_DEPS_DEPTH_MAX) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }

    const nx_service_state state = unit->service.current;
    if (state == NX_SERVICE_RUNNING || state == NX_SERVICE_STARTING) {
        return NX_STATUS_OK;
    }
    if (state == NX_SERVICE_STOPPING || state == NX_SERVICE_FAILED) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }

    const char *ordered[NX_GRAPH_MAX_DEPS];
    bool required[NX_GRAPH_MAX_DEPS];
    unsigned count = 0;
    char error[128];
    const nx_status graph_status = nx_graph_order_deps(&control->registry, unit, ordered,
                                                       required, &count, error, sizeof error);
    if (graph_status != NX_STATUS_OK) {
        fprintf(stderr, "nx-manager: %s: dependency order rejected: %s\n",
                unit->definition.name, error[0] != '\0' ? error : "invalid");
        (void)fflush(stderr);
        return graph_status;
    }

    if (count > 0) {
        char line[NX_UNIT_NAME_MAX * NX_GRAPH_MAX_DEPS];
        size_t used = 0;
        line[0] = '\0';
        for (unsigned i = 0; i < count; ++i) {
            const int written = snprintf(line + used, sizeof line - used, i == 0 ? "%s" : " %s",
                                         ordered[i]);
            if (written > 0 && (size_t)written < sizeof line - used) {
                used += (size_t)written;
            }
        }
        fprintf(stderr, "nx-manager: %s: dependency order: %s\n", unit->definition.name, line);
    }

    for (unsigned i = 0; i < count; ++i) {
        nx_unit *dep = nx_unit_find(&control->registry, ordered[i]);
        if (dep == NULL) {
            continue;
        }
        const nx_status dep_status = nx_start_recursive(control, dep, depth + 1);
        if (dep_status != NX_STATUS_OK && required[i]) {
            return dep_status;
        }
    }
    return nx_start_self(unit);
}

nx_status nx_manager_start_unit(nx_manager_control *control, nx_unit *unit)
{
    return nx_start_recursive(control, unit, 0);
}

static nx_status nx_stop_recursive(nx_manager_control *control, nx_unit *unit, int depth)
{
    if (control == NULL || unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (depth > NX_DEPS_DEPTH_MAX) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }

    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *other = &control->registry.units[i];
        if (other == unit) {
            continue;
        }
        if (other->service.current != NX_SERVICE_RUNNING &&
            other->service.current != NX_SERVICE_STARTING) {
            continue;
        }
        for (int r = 0; r < other->definition.requires_count; ++r) {
            if (strcmp(other->definition.requires[r], unit->definition.name) == 0) {
                const nx_status status = nx_stop_recursive(control, other, depth + 1);
                if (status != NX_STATUS_OK) {
                    return status;
                }
                break;
            }
        }
    }
    return nx_stop_self(unit);
}

nx_status nx_manager_stop_unit(nx_manager_control *control, nx_unit *unit)
{
    return nx_stop_recursive(control, unit, 0);
}

nx_status nx_manager_restart_unit(nx_manager_control *control, nx_unit *unit)
{
    if (control == NULL || unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    switch (unit->service.current) {
    case NX_SERVICE_STOPPED:
        return nx_manager_start_unit(control, unit);
    case NX_SERVICE_FAILED:
    case NX_SERVICE_STOPPING:
        return NX_ERR_ILLEGAL_TRANSITION;
    case NX_SERVICE_RUNNING:
    case NX_SERVICE_STARTING:
    default:
        break;
    }
    const nx_status stopped = nx_stop_self(unit);
    if (stopped != NX_STATUS_OK) {
        return stopped;
    }
    return nx_manager_start_unit(control, unit);
}

nx_status nx_manager_reload_unit(nx_manager_control *control, nx_unit *unit)
{
    if (control == NULL || unit == NULL) {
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
    int32_t code = 0;
    const nx_status status = nx_runtime_run_sync(&cfg,
                                                 unit->instance.operation.generation,
                                                 NX_RELOAD_TIMEOUT_MS, &code);
    if (status != NX_STATUS_OK) {
        return status;
    }
    return code == 0 ? NX_STATUS_OK : NX_ERR_EXEC_FAILED;
}

void nx_unit_supervise(nx_unit *unit, uint64_t now_ms)
{
    if (unit == NULL || unit->busy) {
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
    const nx_status started = nx_start_self(unit);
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
    if (unit->busy) {
        return;
    }
    if (unit->service.current != NX_SERVICE_RUNNING &&
        unit->service.current != NX_SERVICE_STARTING) {
        return;
    }

    nx_reap_result result = NX_REAP_RUNNING;
    int32_t code = 0;
    if (unit->exit_pending) {
        unit->exit_pending = false;
        result = unit->exit_result;
        code = unit->exit_code;
    } else if (!unit->instance.has_process ||
               !nx_service_instance_poll_exit(&unit->instance, &result, &code)) {
        return;
    }

    if (unit->definition.kill_mode == NX_KILL_CONTROL_GROUP && unit->instance.pgid > 1 &&
        nx_runtime_group_alive(unit->instance.pgid)) {
        (void)nx_runtime_kill_group(unit->instance.pgid, SIGTERM);
        for (int i = 0; i < 20 && nx_runtime_group_alive(unit->instance.pgid); ++i) {
            struct timespec pause;
            pause.tv_sec = 0;
            pause.tv_nsec = 10 * 1000000L;
            (void)nanosleep(&pause, NULL);
        }
        if (nx_runtime_group_alive(unit->instance.pgid)) {
            (void)nx_runtime_kill_group(unit->instance.pgid, SIGKILL);
        }
    }
    unit->instance.pgid = 0;
    if (unit->cgroup_path[0] != '\0' && !nx_cgroup_empty(unit->cgroup_path)) {
        (void)nx_cgroup_kill(unit->cgroup_path);
    }

    if (result == NX_REAP_EXITED || result == NX_REAP_SIGNALED) {
        fprintf(stderr, "nx-manager: %s: main process exited (%s code=%d)\n",
                unit->definition.name, result == NX_REAP_SIGNALED ? "signal" : "exit", (int)code);
    } else {
        fprintf(stderr, "nx-manager: %s: main process gone (reaped outside manager)\n",
                unit->definition.name);
    }
    (void)fflush(stderr);

    const bool clean = result == NX_REAP_EXITED && code == 0;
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
    if (control == NULL) {
        return;
    }
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        if (unit->notify_fd >= 0) {
            nx_notify_close(unit->notify_fd, unit->notify_path);
            unit->notify_fd = -1;
            unit->notify_path[0] = '\0';
        }
        if (unit->cgroup_path[0] != '\0') {
            nx_cgroup_destroy(unit->cgroup_path);
            unit->cgroup_path[0] = '\0';
        }
    }
}

static void nx_reap_children(nx_manager_control *control)
{
    int status = 0;
    pid_t pid = 0;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        nx_unit *owner = NULL;
        for (unsigned i = 0; i < control->registry.count; ++i) {
            nx_unit *candidate = &control->registry.units[i];
            if (candidate->instance.has_process && candidate->instance.process.pid == pid) {
                owner = candidate;
                break;
            }
        }
        if (owner == NULL) {
            fprintf(stderr, "nx-manager: reaped orphan pid=%d\n", (int)pid);
            (void)fflush(stderr);
            continue;
        }
        owner->exit_result = WIFSIGNALED(status) ? NX_REAP_SIGNALED : NX_REAP_EXITED;
        owner->exit_code = WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status);
        owner->exit_pending = true;
        owner->instance.has_process = false;
    }
}

void nx_manager_tick(nx_manager_control *control)
{
    if (control == NULL) {
        return;
    }
    nx_reap_children(control);
    const uint64_t now = nx_now_ms();
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        nx_detect_exit(unit);
        nx_unit_supervise(unit, now);
    }
}
