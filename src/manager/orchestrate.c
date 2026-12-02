#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <nx/control.h>
#include <nx/instance.h>
#include <nx/runtime.h>
#include <nx/service.h>
#include <nx/unit.h>

#define NX_DEPS_DEPTH_MAX 8
#define NX_NOTIFY_DIR "/run/nx-notify"
#define NX_STABLE_RUN_MS 60000u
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
}

nx_status nx_manager_cleanup_if_idle(nx_unit *unit)
{
    if (unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (unit->instance.has_process || !unit->service.cleanup_pending) {
        return NX_STATUS_OK;
    }
    return nx_service_apply(&unit->service, NX_EVENT_CLEANUP_COMPLETED, 0);
}

/* notify 套接字按 Unit 懒建：路径固定、权限 0660，随 Manager 生命周期存在。 */
static nx_status nx_notify_ensure(nx_unit *unit)
{
    if (unit->definition.type != NX_SVC_TYPE_NOTIFY) {
        return NX_STATUS_OK;
    }
    if (unit->notify_fd >= 0) {
        return NX_STATUS_OK;
    }
    if (unit->notify_path[0] == '\0') {
        /* 优先 /run，非特权运行环境回落到 /tmp，目录权限 0700 */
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
    /* notify 服务需要 NOTIFY_SOCKET；只对主进程生效，避免污染 ExecStartPre/ExecStop */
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
    params.notify_fd = unit->notify_fd;
    params.ready_timeout_ms = unit->definition.ready_timeout_ms;

    unit->busy = true;
    const nx_status status = nx_service_instance_start(&unit->instance, &params);
    unit->busy = false;

    if (status == NX_STATUS_OK) {
        unit->run_since_ms = nx_now_ms();
    }
    return status;
}

static nx_status nx_stop_self(nx_unit *unit)
{
    switch (unit->service.current) {
    case NX_SERVICE_STOPPED:
        return NX_STATUS_OK;
    case NX_SERVICE_FAILED: {
        if (nx_manager_cleanup_if_idle(unit) != NX_STATUS_OK) {
            return NX_ERR_CLEANUP_PENDING;
        }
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
    unit->run_since_ms = 0;
    return status;
}

/* 收集 Requires ∪ Wants，并按 After 关系排序：A After B 时 B 先启动。 */
static int nx_collect_deps(nx_manager_control *control, const nx_unit *unit,
                           nx_unit *deps[2 * NX_UNIT_DEPS_MAX], bool required[2 * NX_UNIT_DEPS_MAX])
{
    int count = 0;
    const nx_unit_definition *definition = &unit->definition;

    for (int i = 0; i < definition->requires_count; ++i) {
        nx_unit *dep = nx_unit_find(&control->registry, definition->requires[i]);
        if (dep != NULL && count < 2 * NX_UNIT_DEPS_MAX) {
            deps[count] = dep;
            required[count] = true;
            count += 1;
        }
    }
    for (int i = 0; i < definition->wants_count; ++i) {
        nx_unit *dep = nx_unit_find(&control->registry, definition->wants[i]);
        if (dep == NULL) {
            continue;
        }
        bool duplicate = false;
        for (int j = 0; j < count; ++j) {
            if (deps[j] == dep) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate && count < 2 * NX_UNIT_DEPS_MAX) {
            deps[count] = dep;
            required[count] = false;
            count += 1;
        }
    }

    /* 依据依赖自身声明的 After 做一次稳定冒泡排序（规模极小）。 */
    for (int pass = 0; pass < count; ++pass) {
        for (int i = 0; i + 1 < count; ++i) {
            nx_unit *later = deps[i];
            nx_unit *first = deps[i + 1];
            for (int a = 0; a < first->definition.after_count; ++a) {
                if (strcmp(first->definition.after[a], later->definition.name) == 0) {
                    deps[i] = first;
                    deps[i + 1] = later;
                    const bool swap = required[i];
                    required[i] = required[i + 1];
                    required[i + 1] = swap;
                    break;
                }
            }
        }
    }
    return count;
}

static nx_status nx_start_recursive(nx_manager_control *control, nx_unit *unit, int depth)
{
    if (control == NULL || unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (depth > NX_DEPS_DEPTH_MAX) {
        return NX_ERR_ILLEGAL_TRANSITION; /* 依赖环或过深链 */
    }

    const nx_service_state state = unit->service.current;
    if (state == NX_SERVICE_RUNNING || state == NX_SERVICE_STARTING) {
        return NX_STATUS_OK;
    }
    if (state == NX_SERVICE_STOPPING || state == NX_SERVICE_FAILED) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }

    nx_unit *deps[2 * NX_UNIT_DEPS_MAX];
    bool required[2 * NX_UNIT_DEPS_MAX];
    const int count = nx_collect_deps(control, unit, deps, required);

    for (int i = 0; i < count; ++i) {
        const nx_status dep_status = nx_start_recursive(control, deps[i], depth + 1);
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

    /* 停止传播（反向 Requires）：依赖它的服务必须先停，避免半运行依赖。 */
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
        if (unit->run_since_ms != 0 && now_ms - unit->run_since_ms > NX_STABLE_RUN_MS) {
            unit->auto_restarts = 0;
        }
        unit->restart_at_ms = 0;
        return;
    }
    if (unit->service.current != NX_SERVICE_FAILED) {
        unit->restart_at_ms = 0;
        return;
    }
    if (unit->definition.restart_policy == NX_RESTART_NONE ||
        unit->service.desired != NX_DESIRED_RUNNING) {
        unit->restart_at_ms = 0;
        return;
    }
    if (unit->auto_restarts >= NX_UNIT_MAX_AUTO_RESTARTS) {
        /* 连续失败达到上限：不再重启，但保留 FAILED 供人工检查 */
        unit->service.desired = NX_DESIRED_STOPPED;
        unit->restart_at_ms = 0;
        fprintf(stderr, "nx-manager: %s: giving up after %u auto restarts (stage=%s)\n",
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
    /* 必须走 RESET 事件清除 FAILED，不允许直接改状态 */
    if (nx_service_apply(&unit->service, NX_EVENT_RESET_REQUESTED, 0) != NX_STATUS_OK) {
        fprintf(stderr, "nx-manager: %s: auto restart rejected by state machine\n",
                unit->definition.name);
        (void)fflush(stderr);
        return;
    }

    unit->auto_restarts += 1;
    const nx_status started = nx_start_self(unit);
    if (started == NX_STATUS_OK) {
        fprintf(stderr, "nx-manager: %s: auto restarted (%u/%u, gen=%llu)\n",
                unit->definition.name, unit->auto_restarts, NX_UNIT_MAX_AUTO_RESTARTS,
                (unsigned long long)unit->instance.operation.generation);
    } else {
        fprintf(stderr, "nx-manager: %s: auto restart failed: %s (%u/%u)\n",
                unit->definition.name, nx_service_status_name(started),
                unit->auto_restarts, NX_UNIT_MAX_AUTO_RESTARTS);
    }
    (void)fflush(stderr);
}

/* 运行中进程自然退出：从 RUNNING 进 FAILED（或按策略重启），
 * 这一步是 Restart=on-failure/always 真正生效的前提。 */
static void nx_detect_exit(nx_unit *unit)
{
    if (!unit->instance.has_process || unit->busy) {
        return;
    }
    if (unit->service.current != NX_SERVICE_RUNNING &&
        unit->service.current != NX_SERVICE_STARTING) {
        return;
    }

    nx_reap_result result = NX_REAP_RUNNING;
    int32_t code = 0;
    if (!nx_service_instance_poll_exit(&unit->instance, &result, &code)) {
        return;
    }

    if (result == NX_REAP_EXITED || result == NX_REAP_SIGNALED) {
        fprintf(stderr, "nx-manager: %s: main process exited (%s code=%d)\n",
                unit->definition.name, result == NX_REAP_SIGNALED ? "signal" : "exit", (int)code);
    } else {
        fprintf(stderr, "nx-manager: %s: main process gone (reaped outside manager)\n",
                unit->definition.name);
    }
    (void)fflush(stderr);

    /* systemd 语义：干净退出且不是 Restart=always 时视为正常停止（inactive），
     * 而不是失败；非零退出或信号才进入 FAILED 并交给重启策略。 */
    const bool clean = result == NX_REAP_EXITED && code == 0;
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
    }
}

void nx_manager_tick(nx_manager_control *control)
{
    if (control == NULL) {
        return;
    }
    const uint64_t now = nx_now_ms();
    for (unsigned i = 0; i < control->registry.count; ++i) {
        nx_unit *unit = &control->registry.units[i];
        nx_detect_exit(unit);
        nx_unit_supervise(unit, now);
    }
}
