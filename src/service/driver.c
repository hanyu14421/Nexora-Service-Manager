#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stddef.h>
#include <time.h>

#include <nx/instance.h>
#include <nx/operation.h>
#include <nx/runtime.h>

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

static void nx_signal_ignoring_gone(const nx_client_unused_dummy *unused);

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

nx_status nx_service_instance_start(nx_service_instance *instance,
                                   const nx_spawn_config *cfg,
                                   int ready_timeout_ms)
{
    if (instance == NULL || instance->service == NULL || cfg == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (instance->service->current != NX_SERVICE_STOPPED) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }

    nx_status status = nx_operation_begin(&instance->operation, NX_OP_KIND_START,
                                          &instance->generation_counter);
    if (status != NX_STATUS_OK) {
        return status;
    }
    const uint64_t generation = instance->operation.generation;

    status = nx_step(instance, NX_PHASE_VALIDATE);
    if (status != NX_STATUS_OK) {
        return status;
    }
    if (cfg->argv[0] == NULL) {
        (void)nx_operation_fail(&instance->operation);
        return NX_ERR_INVALID_ARGUMENT;
    }

    /* P2 尚无依赖图：WAIT_DEPS 相位推进但无动作 */
    status = nx_step(instance, NX_PHASE_WAIT_DEPS);
    if (status != NX_STATUS_OK) {
        return status;
    }

    status = nx_step(instance, NX_PHASE_PREPARE);
    if (status != NX_STATUS_OK) {
        return status;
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
    status = nx_runtime_spawn(cfg, generation, &instance->process, &child_errno);
    if (status != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
        (void)nx_service_apply(instance->service, NX_EVENT_START_FAILED, child_errno);
        return status;
    }
    instance->has_process = true;

    status = nx_step(instance, NX_PHASE_WAIT_READY);
    if (status != NX_STATUS_OK) {
        return status;
    }

    if (ready_timeout_ms > 0) {
        const int64_t deadline = nx_now_ms() + (int64_t)ready_timeout_ms;
        while (nx_runtime_is_alive(&instance->process) && nx_now_ms() < deadline) {
            nx_sleep_ms(5);
        }
    }

    if (!nx_runtime_is_alive(&instance->process)) {
        nx_reap_result result = NX_REAP_RUNNING;
        int32_t code = 0;
        (void)nx_runtime_reap(&instance->process, &result, &code);
        instance->has_process = false;
        (void)nx_operation_fail(&instance->operation);
        (void)nx_service_apply(instance->service, NX_EVENT_START_FAILED, code);
        return NX_ERR_NO_SUCH_PROCESS;
    }

    if (ready_timeout_ms > 0) {
        (void)nx_runtime_signal(&instance->process, SIGTERM);
        nx_sleep_ms(50);
        (void)nx_runtime_signal(&instance->process, SIGKILL);

        nx_reap_result result = NX_REAP_RUNNING;
        int32_t code = 0;
        const int64_t hard_deadline = nx_now_ms() + 500;
        while (nx_now_ms() < hard_deadline) {
            if (nx_runtime_reap(&instance->process, &result, &code) != NX_STATUS_OK ||
                result != NX_REAP_RUNNING) {
                break;
            }
            nx_sleep_ms(5);
        }

        instance->has_process = false;
        (void)nx_operation_fail(&instance->operation);
        (void)nx_service_apply(instance->service, NX_EVENT_START_TIMEOUT, 0);
        return NX_ERR_TIMEOUT;
    }

    status = nx_step(instance, NX_PHASE_START_COMPLETE);
    if (status != NX_STATUS_OK) {
        return status;
    }

    return nx_raise(instance, NX_EVENT_READY_CONFIRMED, 0);
}

nx_status nx_service_instance_stop(nx_service_instance *instance, int term_timeout_ms)
{
    if (instance == NULL || instance->service == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    const nx_service_state state = instance->service->current;
    if (state != NX_SERVICE_RUNNING && state != NX_SERVICE_STARTING) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    if (!instance->has_process) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    nx_status status = nx_operation_begin(&instance->operation, NX_OP_KIND_STOP,
                                          &instance->generation_counter);
    if (status != NX_STATUS_OK) {
        return status;
    }

    status = nx_step(instance, NX_PHASE_QUIESCE);
    if (status != NX_STATUS_OK) {
        return status;
    }

    status = nx_raise(instance, NX_EVENT_STOP_REQUESTED, 0);
    if (status != NX_STATUS_OK) {
        return status;
    }

    /* 尚未支持 ExecStop：相位推进但不执行动作 */
    status = nx_step(instance, NX_PHASE_EXEC_STOP);
    if (status != NX_STATUS_OK) {
        return status;
    }

    status = nx_step(instance, NX_PHASE_SEND_TERM);
    if (status != NX_STATUS_OK) {
        return status;
    }

    if (nx_runtime_is_alive(&instance->process)) {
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
    bool gone = false;
    const int64_t term_deadline = nx_now_ms() + (term_timeout_ms > 0 ? term_timeout_ms : 0);
    for (;;) {
        const nx_status reap_status = nx_runtime_reap(&instance->process, &result, &code);
        if (reap_status == NX_ERR_NO_SUCH_PROCESS) {
            gone = true;
            break;
        }
        if (reap_status != NX_STATUS_OK) {
            break;
        }
        if (result != NX_REAP_RUNNING) {
            gone = true;
            break;
        }
        if (nx_now_ms() >= term_deadline) {
            break;
        }
        nx_sleep_ms(5);
    }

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
        const int64_t kill_deadline = nx_now_ms() + 500;
        while (nx_now_ms() < kill_deadline) {
            const nx_status reap_status = nx_runtime_reap(&instance->process, &result, &code);
            if (reap_status == NX_ERR_NO_SUCH_PROCESS ||
                (reap_status == NX_STATUS_OK && result != NX_REAP_RUNNING)) {
                gone = true;
                break;
            }
            if (reap_status != NX_STATUS_OK) {
                break;
            }
            nx_sleep_ms(5);
        }
    }

    if (!gone) {
        (void)nx_operation_fail(&instance->operation);
        (void)nx_service_apply(instance->service, NX_EVENT_CLEANUP_FAILED, (int32_t)NX_ERR_TIMEOUT);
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

    instance->has_process = false;
    return nx_raise(instance, NX_EVENT_STOP_COMPLETED, 0);
}
