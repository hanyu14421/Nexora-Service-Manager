#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stddef.h>
#include <time.h>

#include <nx/instance.h>
#include <nx/operation.h>
#include <nx/runtime.h>

#define NX_DRIVER_DEFAULT_EXEC_TIMEOUT_MS 60000

static int64_t nx_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void nx_sleep_ms(int ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static nx_status nx_step(nx_service_instance *instance, nx_operation_phase phase)
{
    nx_status status = nx_operation_advance(&instance->operation, phase);
    if (status != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
    }
    return status;
}

static nx_status nx_raise(nx_service_instance *instance, nx_service_event event, int32_t code)
{
    nx_status status = nx_service_apply(instance->service, event, code);
    if (status != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
    }
    return status;
}

void nx_service_instance_init(nx_service_instance *instance, nx_service *service)
{
    if (instance == NULL) {
        return;
    }
    nx_operation_init(&instance->operation);
    instance->service = service;
    instance->process.pid = -1;
    instance->process.start_ticks = 0;
    instance->process.generation = 0;
    instance->generation_counter = 0;
    instance->has_process = false;
}

/* 等待本代次进程退出；返回 true 表示已回收/已不存在。 */
static bool nx_wait_exit(nx_service_instance *instance, int timeout_ms,
                         nx_reap_result *result, int32_t *code)
{
    nx_reap_result local_result = NX_REAP_RUNNING;
    int32_t local_code = 0;
    const int limit = timeout_ms > 0 ? timeout_ms : 0;
    const int64_t deadline = nx_now_ms() + limit;

    for (;;) {
        const nx_status reap_status = nx_runtime_reap(&instance->process, &local_result, &local_code);
        if (reap_status == NX_ERR_NO_SUCH_PROCESS) {
            instance->has_process = false;
            break;
        }
        if (reap_status != NX_STATUS_OK) {
            break;
        }
        if (local_result != NX_REAP_RUNNING) {
            instance->has_process = false;
            break;
        }
        if (nx_now_ms() >= deadline) {
            break;
        }
        nx_sleep_ms(3);
    }

    if (result != NULL) {
        *result = local_result;
    }
    if (code != NULL) {
        *code = local_code;
    }
    return !instance->has_process;
}

/* 终止并回收：TERM -> 等待 -> KILL -> 等待。用于启动失败/超时清理。 */
static void nx_kill_and_reap(nx_service_instance *instance)
{
    if (!instance->has_process) {
        return;
    }
    nx_reap_result result = NX_REAP_RUNNING;
    int32_t code = 0;

    (void)nx_runtime_signal(&instance->process, SIGTERM);
    if (nx_wait_exit(instance, 100, &result, &code)) {
        return;
    }
    (void)nx_runtime_signal(&instance->process, SIGKILL);
    (void)nx_wait_exit(instance, 500, &result, &code);
}

static nx_status nx_run_hook(nx_service_instance *instance,
                             const nx_spawn_config *hook, int timeout_ms)
{
    int32_t hook_code = 0;
    const nx_status status = nx_runtime_run_sync(hook, instance->operation.generation,
                                                 timeout_ms, &hook_code);
    if (status != NX_STATUS_OK) {
        return status;
    }
    if (hook_code != 0) {
        return NX_ERR_EXEC_FAILED;
    }
    return NX_STATUS_OK;
}

static nx_status nx_fail_start(nx_service_instance *instance, nx_service_event event,
                               int32_t code, nx_status status)
{
    (void)nx_operation_fail(&instance->operation);
    (void)nx_service_apply(instance->service, event, code);
    return status;
}

/* oneshot 成功但未 RemainAfterExit：直接走一遍停止相位回到 STOPPED。 */
static nx_status nx_finish_oneshot(nx_service_instance *instance,
                                  const nx_stop_params *stop_params)
{
    nx_status status = nx_operation_begin(&instance->operation, NX_OP_KIND_STOP,
                                          &instance->generation_counter);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_raise(instance, NX_EVENT_STOP_REQUESTED, 0);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_step(instance, NX_PHASE_EXEC_STOP);
    if (status != NX_STATUS_OK) {
        return status;
    }
    if (stop_params != NULL && stop_params->exec_stop != NULL) {
        (void)nx_run_hook(instance, stop_params->exec_stop,
                          stop_params->stop_timeout_ms > 0 ? stop_params->stop_timeout_ms
                                                           : NX_DRIVER_DEFAULT_EXEC_TIMEOUT_MS);
    }
    status = nx_step(instance, NX_PHASE_SEND_TERM);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_step(instance, NX_PHASE_WAIT_EXIT);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_step(instance, NX_PHASE_SEND_KILL);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_step(instance, NX_PHASE_REAP);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_step(instance, NX_PHASE_RELEASE);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_step(instance, NX_PHASE_STOP_COMPLETE);
    if (status != NX_STATUS_OK) {
        return status;
    }
    return nx_raise(instance, NX_EVENT_STOP_COMPLETED, 0);
}

nx_status nx_service_instance_start(nx_service_instance *instance,
                                   const nx_start_params *params)
{
    if (instance == NULL || instance->service == NULL || params == NULL ||
        params->exec_start == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (instance->service->current != NX_SERVICE_STOPPED) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    if (params->exec_start->argv[0] == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (params->type == NX_SVC_TYPE_FORKING &&
        (params->pid_file == NULL || params->pid_file[0] == '\0')) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    /* begin() 已把相位置为 VALIDATE */
    nx_status status = nx_operation_begin(&instance->operation, NX_OP_KIND_START,
                                          &instance->generation_counter);
    if (status != NX_STATUS_OK) {
        return status;
    }
    const uint64_t generation = instance->operation.generation;
    const int hook_timeout = params->ready_timeout_ms > 0 ? params->ready_timeout_ms
                                                         : NX_DRIVER_DEFAULT_EXEC_TIMEOUT_MS;

    /* 依赖由 Manager 在调用前完成编排，这里相位推进但无动作 */
    status = nx_step(instance, NX_PHASE_WAIT_DEPS);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_step(instance, NX_PHASE_PREPARE);
    if (status != NX_STATUS_OK) {
        return status;
    }

    if (params->exec_start_pre != NULL) {
        const nx_status hook = nx_run_hook(instance, params->exec_start_pre, hook_timeout);
        if (hook != NX_STATUS_OK) {
            return nx_fail_start(instance, NX_EVENT_START_FAILED, (int32_t)hook, hook);
        }
    }

    status = nx_raise(instance, NX_EVENT_START_REQUESTED, 0);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_step(instance, NX_PHASE_EXEC_START);
    if (status != NX_STATUS_OK) {
        return status;
    }

    int32_t child_errno = 0;
    status = nx_runtime_spawn(params->exec_start, generation, &instance->process, &child_errno);
    if (status != NX_STATUS_OK) {
        return nx_fail_start(instance, NX_EVENT_START_FAILED, child_errno, status);
    }
    instance->has_process = true;

    status = nx_step(instance, NX_PHASE_WAIT_READY);
    if (status != NX_STATUS_OK) {
        nx_kill_and_reap(instance);
        return status;
    }

    nx_reap_result exit_result = NX_REAP_RUNNING;
    int32_t exit_code = 0;

    switch (params->type) {
    case NX_SVC_TYPE_SIMPLE:
    case NX_SVC_TYPE_EXEC: {
        if (params->ready_timeout_ms > 0) {
            const int64_t deadline = nx_now_ms() + params->ready_timeout_ms;
            while (nx_runtime_is_alive(&instance->process) && nx_now_ms() < deadline) {
                nx_sleep_ms(5);
            }
        }
        if (params->ready_timeout_ms > 0 && nx_runtime_is_alive(&instance->process)) {
            nx_kill_and_reap(instance);
            return nx_fail_start(instance, NX_EVENT_START_TIMEOUT, 0, NX_ERR_TIMEOUT);
        }
        if (!nx_runtime_is_alive(&instance->process)) {
            (void)nx_wait_exit(instance, 0, &exit_result, &exit_code);
            return nx_fail_start(instance, NX_EVENT_START_FAILED, exit_code,
                                 NX_ERR_NO_SUCH_PROCESS);
        }
        break;
    }
    case NX_SVC_TYPE_NOTIFY: {
        if (!nx_notify_wait_ready(params->notify_fd, instance->process.pid,
                                  params->ready_timeout_ms)) {
            const bool alive = nx_runtime_is_alive(&instance->process);
            nx_kill_and_reap(instance);
            if (!alive) {
                (void)nx_wait_exit(instance, 0, &exit_result, &exit_code);
                return nx_fail_start(instance, NX_EVENT_START_FAILED, exit_code,
                                     NX_ERR_NO_SUCH_PROCESS);
            }
            return nx_fail_start(instance, NX_EVENT_START_TIMEOUT, 0, NX_ERR_TIMEOUT);
        }
        break;
    }
    case NX_SVC_TYPE_FORKING: {
        const int timeout = params->ready_timeout_ms > 0 ? params->ready_timeout_ms
                                                        : NX_DRIVER_DEFAULT_EXEC_TIMEOUT_MS;
        if (!nx_wait_exit(instance, timeout, &exit_result, &exit_code)) {
            nx_kill_and_reap(instance);
            return nx_fail_start(instance, NX_EVENT_START_TIMEOUT, 0, NX_ERR_TIMEOUT);
        }
        if (exit_result != NX_REAP_EXITED || exit_code != 0) {
            return nx_fail_start(instance, NX_EVENT_START_FAILED, exit_code,
                                 NX_ERR_EXEC_FAILED);
        }
        int daemon_pid = 0;
        if (nx_runtime_read_pidfile(params->pid_file, &daemon_pid) != NX_STATUS_OK) {
            return nx_fail_start(instance, NX_EVENT_START_FAILED, (int32_t)NX_ERR_INVALID_ARGUMENT,
                                 NX_ERR_INVALID_ARGUMENT);
        }
        status = nx_runtime_adopt(daemon_pid, generation, &instance->process);
        if (status != NX_STATUS_OK) {
            return nx_fail_start(instance, NX_EVENT_START_FAILED, (int32_t)status, status);
        }
        instance->has_process = true;
        break;
    }
    case NX_SVC_TYPE_ONESHOT: {
        const int timeout = params->ready_timeout_ms > 0 ? params->ready_timeout_ms
                                                        : NX_DRIVER_DEFAULT_EXEC_TIMEOUT_MS;
        if (!nx_wait_exit(instance, timeout, &exit_result, &exit_code)) {
            nx_kill_and_reap(instance);
            return nx_fail_start(instance, NX_EVENT_START_TIMEOUT, 0, NX_ERR_TIMEOUT);
        }
        if (exit_result != NX_REAP_EXITED || exit_code != 0) {
            return nx_fail_start(instance, NX_EVENT_START_FAILED,
                                 exit_code, NX_ERR_EXEC_FAILED);
        }
        break;
    }
    default:
        nx_kill_and_reap(instance);
        return nx_fail_start(instance, NX_EVENT_START_FAILED, 0, NX_ERR_INVALID_ARGUMENT);
    }

    status = nx_step(instance, NX_PHASE_START_COMPLETE);
    if (status != NX_STATUS_OK) {
        nx_kill_and_reap(instance);
        return status;
    }
    status = nx_raise(instance, NX_EVENT_READY_CONFIRMED, 0);
    if (status != NX_STATUS_OK) {
        nx_kill_and_reap(instance);
        return status;
    }

    if (params->exec_start_post != NULL) {
        const nx_status hook = nx_run_hook(instance, params->exec_start_post, hook_timeout);
        if (hook != NX_STATUS_OK) {
            nx_kill_and_reap(instance);
            return nx_fail_start(instance, NX_EVENT_START_FAILED, (int32_t)hook, hook);
        }
    }

    if (params->type == NX_SVC_TYPE_ONESHOT && !params->remain_after_exit) {
        return nx_finish_oneshot(instance, NULL);
    }
    return NX_STATUS_OK;
}

nx_status nx_service_instance_stop(nx_service_instance *instance,
                                   const nx_stop_params *params)
{
    if (instance == NULL || instance->service == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    const nx_service_state state = instance->service->current;
    if (state != NX_SERVICE_RUNNING && state != NX_SERVICE_STARTING) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }

    /* begin() 已把相位置为 QUIESCE */
    nx_status status = nx_operation_begin(&instance->operation, NX_OP_KIND_STOP,
                                          &instance->generation_counter);
    if (status != NX_STATUS_OK) {
        return status;
    }

    status = nx_raise(instance, NX_EVENT_STOP_REQUESTED, 0);
    if (status != NX_STATUS_OK) {
        return status;
    }

    status = nx_step(instance, NX_PHASE_EXEC_STOP);
    if (status != NX_STATUS_OK) {
        return status;
    }

    if (params != NULL && params->exec_stop != NULL && instance->has_process) {
        const int hook_timeout = params->stop_timeout_ms > 0 ? params->stop_timeout_ms
                                                             : NX_DRIVER_DEFAULT_EXEC_TIMEOUT_MS;
        const nx_status hook = nx_run_hook(instance, params->exec_stop, hook_timeout);
        /* ExecStop 非零退出不阻塞后续 TERM；超时则视为清理失败 */
        if (hook == NX_ERR_TIMEOUT) {
            (void)nx_operation_fail(&instance->operation);
            (void)nx_service_apply(instance->service, NX_EVENT_CLEANUP_FAILED, (int32_t)hook);
            return hook;
        }
    }

    status = nx_step(instance, NX_PHASE_SEND_TERM);
    if (status != NX_STATUS_OK) {
        return status;
    }

    if (instance->has_process && nx_runtime_is_alive(&instance->process)) {
        status = nx_runtime_signal(&instance->process, SIGTERM);
        if (status == NX_ERR_NO_SUCH_PROCESS || status == NX_ERR_STALE_INSTANCE) {
            status = NX_STATUS_OK;
        }
        if (status != NX_STATUS_OK) {
            (void)nx_operation_fail(&instance->operation);
            (void)nx_service_apply(instance->service, NX_EVENT_CLEANUP_FAILED, (int32_t)status);
            return status;
        }
    }

    status = nx_step(instance, NX_PHASE_WAIT_EXIT);
    if (status != NX_STATUS_OK) {
        return status;
    }

    nx_reap_result result = NX_REAP_RUNNING;
    int32_t code = 0;
    const bool gone = !instance->has_process ||
                      nx_wait_exit(instance, params != NULL ? params->stop_timeout_ms : 0,
                                   &result, &code);

    status = nx_step(instance, NX_PHASE_SEND_KILL);
    if (status != NX_STATUS_OK) {
        return status;
    }
    if (!gone && nx_runtime_is_alive(&instance->process)) {
        (void)nx_runtime_signal(&instance->process, SIGKILL);
    }

    status = nx_step(instance, NX_PHASE_REAP);
    if (status != NX_STATUS_OK) {
        return status;
    }
    if (!gone) {
        (void)nx_wait_exit(instance, 500, &result, &code);
    }
    if (instance->has_process) {
        (void)nx_operation_fail(&instance->operation);
        (void)nx_service_apply(instance->service, NX_EVENT_CLEANUP_FAILED,
                               (int32_t)NX_ERR_TIMEOUT);
        return NX_ERR_TIMEOUT;
    }

    status = nx_step(instance, NX_PHASE_RELEASE);
    if (status != NX_STATUS_OK) {
        return status;
    }
    status = nx_step(instance, NX_PHASE_STOP_COMPLETE);
    if (status != NX_STATUS_OK) {
        return status;
    }
    return nx_raise(instance, NX_EVENT_STOP_COMPLETED, 0);
}

bool nx_service_instance_poll_exit(nx_service_instance *instance,
                                   nx_reap_result *result, int32_t *code)
{
    if (instance == NULL || instance->service == NULL || !instance->has_process) {
        return false;
    }

    /* 进程句柄必须属于当前操作代次，避免把上一代的退出记到本次操作上 */
    if (nx_operation_charge(&instance->operation, instance->process.generation) != NX_STATUS_OK) {
        instance->has_process = false;
        return false;
    }

    nx_reap_result local_result = NX_REAP_RUNNING;
    int32_t local_code = 0;

    const nx_status reap_status = nx_runtime_reap(&instance->process, &local_result, &local_code);
    if (reap_status == NX_STATUS_OK && local_result == NX_REAP_RUNNING) {
        return false;
    }
    if (reap_status != NX_STATUS_OK && reap_status != NX_ERR_NO_SUCH_PROCESS) {
        return false;
    }
    /* ECHILD 且进程仍存活（收养进程）：没有僵尸可收，交给 waitpid 之外的存活探测 */
    if (reap_status == NX_ERR_NO_SUCH_PROCESS && nx_runtime_is_alive(&instance->process)) {
        return false;
    }

    instance->has_process = false;
    if (result != NULL) {
        *result = local_result;
    }
    if (code != NULL) {
        *code = local_code;
    }
    return true;
}
