#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <time.h>

#include <nx/instance.h>
#include <nx/operation.h>
#include <nx/runtime.h>

#define NX_DRIVER_DEFAULT_EXEC_TIMEOUT_MS 60000
#define NX_DRIVER_KILL_GRACE_MS 500
#define NX_DRIVER_TERM_GRACE_MS 100
#define NX_DRIVER_PIDFILE_GRACE_MS 500
/* Readiness for Type=simple without TimeoutStartSec: a child that has not yet
 * had a chance to run is not evidence of a successful start. One probe window
 * separates "alive" from "did not immediately fail". */
#define NX_DRIVER_MIN_READY_PROBE_MS 100

enum {
    NX_JOB_IDLE = 0,
    NX_JS_PRE_HOOK,
    NX_JS_SIMPLE_WAIT,
    NX_JS_NOTIFY_WAIT,
    NX_JS_FORK_CHILD,
    NX_JS_FORK_PIDFILE,
    NX_JS_ONESHOT_WAIT,
    NX_JS_POST_HOOK,
    NX_JS_CLEANUP,
    NX_JS_ONESHOT_STOP,
    NX_JS_STOP_HOOK,
    NX_JS_STOP_SIGNAL,
    NX_JS_STOP_WAIT,
    NX_JS_STOP_KILL,
    NX_JS_STOP_REAP,
    NX_JS_STOP_POST,
    NX_JS_RELOAD
};

static int64_t nx_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static nx_status nx_step(nx_service_instance *instance, nx_operation_phase phase)
{
    const nx_status status = nx_operation_advance(&instance->operation, phase);
    if (status != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
    }
    return status;
}

static nx_status nx_raise(nx_service_instance *instance, nx_service_event event, int32_t code)
{
    const nx_status status = nx_service_apply(instance->service, event, code);
    if (status != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
    }
    return status;
}

void nx_service_instance_init(nx_service_instance *instance, nx_service *service)
{
    if (instance == nullptr) {
        return;
    }
    nx_operation_init(&instance->operation);
    instance->service = service;
    instance->process.pid = -1;
    instance->process.start_ticks = 0;
    instance->process.generation = 0;
    instance->hook.pid = -1;
    instance->hook.start_ticks = 0;
    instance->hook.generation = 0;
    instance->generation_counter = 0;
    instance->pgid = 0;
    instance->has_process = false;
    instance->hook_active = false;
    instance->job_stage = NX_JOB_IDLE;
    instance->job_deadline_ms = 0;
    instance->job_status = NX_STATUS_OK;
    instance->job_code = 0;
    instance->start_params = (nx_start_params){0};
    instance->stop_params = (nx_stop_params){0};
    instance->reload_params = (nx_reload_params){0};
    instance->reload_result = 0;
}

static bool nx_group_gone(const nx_service_instance *instance)
{
    return instance->pgid <= 0 || !nx_runtime_group_alive(instance->pgid);
}

/* Whether a reap outcome allows the handle to be dropped. A delivered signal,
 * a RUNNING result, and a reap error all leave the child unconfirmed. */
static bool nx_handle_released(nx_status status, nx_reap_result reap,
                               const nx_process_handle *handle)
{
    if (status == NX_STATUS_OK) {
        return reap == NX_REAP_EXITED || reap == NX_REAP_SIGNALED;
    }
    if (status == NX_ERR_NO_SUCH_PROCESS) {
        /* Reaped outside this process (ECHILD) and no longer alive: there is
         * nothing left that this handle could signal or collect. */
        return !nx_runtime_is_alive(handle);
    }
    if (status == NX_ERR_STALE_INSTANCE) {
        /* The pid now belongs to someone else, so this handle can never refer
         * to our child again; holding it would only risk signalling a stranger. */
        return true;
    }
    return false;
}

static bool nx_alive(const nx_service_instance *instance)
{
    return instance->has_process && nx_runtime_is_alive(&instance->process);
}

static void nx_poll_main(nx_service_instance *instance)
{
    if (!instance->has_process) {
        return;
    }
    nx_reap_result result = NX_REAP_RUNNING;
    int32_t code = 0;
    const nx_status status = nx_runtime_reap(&instance->process, &result, &code);
    if (!nx_handle_released(status, result, &instance->process)) {
        return;
    }
    instance->has_process = false;
}

static nx_status nx_hook_begin(nx_service_instance *instance, const nx_spawn_config *hook,
                               int timeout_ms, int stage)
{
    int32_t child_errno = 0;
    const nx_status status = nx_runtime_spawn(hook, instance->operation.generation, &instance->hook,
                                             &child_errno);
    if (status != NX_STATUS_OK) {
        instance->job_code = child_errno;
        return status;
    }
    instance->hook_active = true;
    const int limit = timeout_ms > 0 ? timeout_ms : NX_DRIVER_DEFAULT_EXEC_TIMEOUT_MS;
    instance->job_deadline_ms = (uint64_t)nx_now_ms() + (uint64_t)limit;
    instance->job_stage = stage;
    return NX_STATUS_OK;
}

static bool nx_hook_poll(nx_service_instance *instance, nx_status *result,
                         bool *pending_failure)
{
    nx_reap_result reap = NX_REAP_RUNNING;
    int32_t code = 0;
    const nx_status status = nx_runtime_reap(&instance->hook, &reap, &code);
    *pending_failure = false;
    if (status == NX_STATUS_OK && reap == NX_REAP_RUNNING) {
        if (nx_now_ms() < (int64_t)instance->job_deadline_ms) {
            return false;
        }
        /* A delivered signal is not a terminated child. Report the decision,
         * keep hook_active, and let the next poll retry the reap. */
        (void)nx_runtime_signal(&instance->hook, SIGKILL);
        *result = NX_ERR_TIMEOUT;
        *pending_failure = true;
        return false;
    }
    if (!nx_handle_released(status, reap, &instance->hook)) {
        /* Reap failed: the outcome is unknown, so ownership is retained and
         * the decision is reported without closing the job. */
        *result = NX_ERR_EXEC_FAILED;
        *pending_failure = true;
        return false;
    }
    instance->hook_active = false;
    if (status != NX_STATUS_OK || reap == NX_REAP_SIGNALED || code != 0) {
        *result = NX_ERR_EXEC_FAILED;
    } else {
        *result = NX_STATUS_OK;
    }
    return true;
}

static void nx_hook_cancel(nx_service_instance *instance);
static void nx_cleanup_process(nx_service_instance *instance);

/* Mark the start operation failed as soon as the hook deadline passes, while the
 * hook handle stays owned: the job remains pending until its reap is confirmed. */
static void nx_hook_report_failure(nx_service_instance *instance, nx_status failure)
{
    if (nx_operation_is_terminal(&instance->operation) &&
        instance->job_status == failure) {
        return;
    }
    (void)nx_operation_fail(&instance->operation);
    (void)nx_service_apply(instance->service, NX_EVENT_START_FAILED, (int32_t)failure);
    instance->job_status = failure;
    instance->job_code = (int32_t)failure;
}

/* True when the failure was already reported and only the pending hook reap
 * remains; the job can then be closed without reporting the failure twice. */
static bool nx_hook_failure_finished(nx_service_instance *instance)
{
    if (!nx_operation_is_terminal(&instance->operation) ||
        instance->job_status == NX_STATUS_OK) {
        return false;
    }
    instance->job_stage = NX_JOB_IDLE;
    return true;
}

bool nx_service_instance_job_pending(const nx_service_instance *instance)
{
    return instance != nullptr && instance->job_stage != NX_JOB_IDLE;
}

nx_status nx_service_instance_hook_cleanup_step(nx_service_instance *instance)
{
    if (instance == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!instance->hook_active) {
        return NX_STATUS_OK;
    }
    (void)nx_runtime_signal(&instance->hook, SIGKILL);
    nx_status hook = NX_STATUS_OK;
    bool pending_failure = false;
    if (!nx_hook_poll(instance, &hook, &pending_failure)) {
        return NX_ERR_CLEANUP_PENDING;
    }
    return NX_STATUS_OK;
}

bool nx_service_instance_owns_resources(const nx_service_instance *instance)
{
    return instance != nullptr &&
           (instance->has_process || instance->hook_active || instance->pgid > 0);
}

/* Collect every resource the instance still owns, escalating to SIGKILL.
 * Returns NX_STATUS_OK only when nothing is owned any more; while a child or
 * a process group remains unconfirmed the caller must call again. */
nx_status nx_service_instance_cleanup_step(nx_service_instance *instance)
{
    if (instance == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    bool owned = false;

    if (instance->hook_active) {
        (void)nx_runtime_signal(&instance->hook, SIGKILL);
        nx_status hook = NX_STATUS_OK;
        bool pending_failure = false;
        if (!nx_hook_poll(instance, &hook, &pending_failure)) {
            owned = true;
        }
    }

    if (instance->has_process) {
        if (instance->pgid > 0) {
            (void)nx_runtime_kill_group(instance->pgid, SIGKILL);
        } else {
            (void)nx_runtime_signal(&instance->process, SIGKILL);
        }
        nx_poll_main(instance);
        owned = owned || instance->has_process;
    }

    if (instance->pgid > 0) {
        if (nx_group_gone(instance)) {
            instance->pgid = 0;
        } else {
            (void)nx_runtime_kill_group(instance->pgid, SIGKILL);
            owned = true;
        }
    }

    return owned ? NX_ERR_CLEANUP_PENDING : NX_STATUS_OK;
}

void nx_service_instance_cancel_start(nx_service_instance *instance)
{
    if (instance == nullptr || instance->operation.kind != NX_OP_KIND_START ||
        nx_operation_is_terminal(&instance->operation)) {
        return;
    }
    nx_hook_cancel(instance);
    if (instance->has_process) {
        nx_cleanup_process(instance);
        bool released = false;
        for (int i = 0; i < 100 && !released; ++i) {
            nx_reap_result reap = NX_REAP_RUNNING;
            int32_t code = 0;
            const nx_status status = nx_runtime_reap(&instance->process, &reap, &code);
            released = nx_handle_released(status, reap, &instance->process);
            if (!released) {
                struct timespec pause = {0, 2 * 1000000L};
                (void)nanosleep(&pause, nullptr);
            }
        }
        /* Without a confirmed reap the handle stays owned; the cleanup
         * progression, not this cancellation path, finishes it. */
        if (released) {
            instance->has_process = false;
            /* Only drop the group when it is confirmed gone; a survivor keeps
             * the pgid owned so cleanup can still collect it. */
            if (nx_group_gone(instance)) {
                instance->pgid = 0;
            }
        }
    }
    (void)nx_operation_fail(&instance->operation);
    instance->job_stage = NX_JOB_IDLE;
    instance->job_status = NX_ERR_ILLEGAL_TRANSITION;
}

static void nx_hook_cancel(nx_service_instance *instance)
{
    if (!instance->hook_active) {
        return;
    }
    (void)nx_runtime_signal(&instance->hook, SIGKILL);
    for (int i = 0; i < 20; ++i) {
        nx_reap_result reap = NX_REAP_RUNNING;
        int32_t code = 0;
        const nx_status status = nx_runtime_reap(&instance->hook, &reap, &code);
        if (nx_handle_released(status, reap, &instance->hook)) {
            instance->hook_active = false;
            return;
        }
        struct timespec pause = {0, 2 * 1000000L};
        (void)nanosleep(&pause, nullptr);
    }
    /* Unconfirmed: keep the handle so a later poll can still collect it. */
}

static void nx_cleanup_process(nx_service_instance *instance)
{
    if (!instance->has_process) {
        return;
    }
    if (instance->pgid > 0) {
        (void)nx_runtime_kill_group(instance->pgid, SIGKILL);
    } else if (nx_runtime_is_alive(&instance->process)) {
        (void)nx_runtime_signal(&instance->process, SIGKILL);
    }
}

static nx_status nx_operation_finish(nx_service_instance *instance, nx_status status,
                                     int32_t code)
{
    instance->job_status = status;
    instance->job_code = code;
    instance->job_stage = NX_JOB_IDLE;
    return status;
}

static nx_status nx_launch_start(nx_service_instance *instance)
{
    nx_status status = nx_step(instance, NX_PHASE_EXEC_START);
    if (status != NX_STATUS_OK) {
        return nx_operation_finish(instance, status, 0);
    }

    int32_t child_errno = 0;
    status = nx_runtime_spawn(instance->start_params.exec_start,
                              instance->operation.generation, &instance->process, &child_errno);
    if (status != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
        (void)nx_service_apply(instance->service, NX_EVENT_START_FAILED, child_errno);
        return nx_operation_finish(instance, status, child_errno);
    }
    instance->has_process = true;
    const nx_service_type type = instance->start_params.type;
    instance->kill_mode = type == NX_SVC_TYPE_FORKING ? NX_KILL_PROCESS
                                                      : instance->start_params.kill_mode;
    instance->pgid = instance->kill_mode == NX_KILL_CONTROL_GROUP ||
                            instance->kill_mode == NX_KILL_MIXED
                        ? instance->process.pid
                        : 0;

    status = nx_step(instance, NX_PHASE_WAIT_READY);
    if (status != NX_STATUS_OK) {
        return nx_operation_finish(instance, status, 0);
    }

    const int ready_ms = instance->start_params.ready_timeout_ms > 0
                             ? instance->start_params.ready_timeout_ms
                             : NX_DRIVER_DEFAULT_EXEC_TIMEOUT_MS;
    instance->job_deadline_ms = (uint64_t)nx_now_ms() + (uint64_t)ready_ms;
    switch (type) {
    case NX_SVC_TYPE_NOTIFY:
        instance->job_stage = NX_JS_NOTIFY_WAIT;
        break;
    case NX_SVC_TYPE_FORKING:
        instance->job_stage = NX_JS_FORK_CHILD;
        break;
    case NX_SVC_TYPE_ONESHOT:
        instance->job_stage = NX_JS_ONESHOT_WAIT;
        break;
    case NX_SVC_TYPE_SIMPLE:
    case NX_SVC_TYPE_EXEC:
    default:
        if (instance->start_params.ready_timeout_ms <= 0) {
            instance->job_deadline_ms =
                (uint64_t)nx_now_ms() + NX_DRIVER_MIN_READY_PROBE_MS;
        }
        instance->job_stage = NX_JS_SIMPLE_WAIT;
        break;
    }
    return NX_STATUS_OK;
}

static bool nx_start_fail(nx_service_instance *instance, nx_service_event event, int32_t code,
                          nx_status status)
{
    (void)nx_operation_fail(&instance->operation);
    if (instance->service->current == NX_SERVICE_RUNNING) {
        event = NX_EVENT_RUNTIME_EXIT;
    }
    (void)nx_service_apply(instance->service, event, code);
    if (instance->has_process) {
        (void)nx_runtime_kill_group(instance->pgid, SIGTERM);
        if (instance->pgid <= 0) {
            (void)nx_runtime_signal(&instance->process, SIGTERM);
        }
        instance->job_deadline_ms = (uint64_t)nx_now_ms() + NX_DRIVER_TERM_GRACE_MS;
        instance->job_stage = NX_JS_CLEANUP;
        instance->job_status = status;
        instance->job_code = code;
        return false;
    }
    instance->job_status = status;
    instance->job_code = code;
    instance->job_stage = NX_JOB_IDLE;
    return true;
}

static bool nx_start_complete_ok(nx_service_instance *instance)
{
    if (instance->start_params.type == NX_SVC_TYPE_ONESHOT &&
        !instance->start_params.remain_after_exit) {
        nx_status begin = nx_operation_begin(&instance->operation, NX_OP_KIND_STOP,
                                             &instance->generation_counter);
        if (begin == NX_STATUS_OK) {
            begin = nx_raise(instance, NX_EVENT_STOP_REQUESTED, 0);
        }
        if (begin == NX_STATUS_OK) {
            begin = nx_step(instance, NX_PHASE_EXEC_STOP);
        }
        /* A finished oneshot says nothing about the group it leaves behind;
         * keep the pgid while the group is alive so the stop path can collect it. */
        if (nx_group_gone(instance)) {
            instance->pgid = 0;
        }
        instance->job_status = begin;
        if (begin != NX_STATUS_OK) {
            instance->job_stage = NX_JOB_IDLE;
            return true;
        }
        instance->job_stage = NX_JS_ONESHOT_STOP;
        return false;
    }
    instance->job_status = NX_STATUS_OK;
    instance->job_stage = NX_JOB_IDLE;
    return true;
}

static bool nx_start_ready(nx_service_instance *instance)
{
    if (nx_step(instance, NX_PHASE_START_COMPLETE) != NX_STATUS_OK) {
        /* The phase bookkeeping refused the completion; treating the service as
         * started would hide that. */
        return nx_start_fail(instance, NX_EVENT_START_FAILED, 0,
                             NX_ERR_ILLEGAL_PHASE);
    }
    if (instance->start_params.exec_start_post != nullptr) {
        if (nx_hook_begin(instance, instance->start_params.exec_start_post,
                          instance->start_params.ready_timeout_ms, NX_JS_POST_HOOK) !=
            NX_STATUS_OK) {
            return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code,
                                 NX_ERR_EXEC_FAILED);
        }
        return false;
    }
    if (nx_raise(instance, NX_EVENT_READY_CONFIRMED, 0) != NX_STATUS_OK) {
        return nx_start_fail(instance, NX_EVENT_START_FAILED, 0, NX_ERR_ILLEGAL_TRANSITION);
    }
    return nx_start_complete_ok(instance);
}

nx_status nx_service_instance_start_begin(nx_service_instance *instance,
                                          const nx_start_params *params)
{
    if (instance == nullptr || instance->service == nullptr || params == nullptr ||
        params->exec_start == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (instance->service->current != NX_SERVICE_STOPPED) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    if (params->exec_start->argv[0] == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (params->type == NX_SVC_TYPE_FORKING &&
        (params->pid_file == nullptr || params->pid_file[0] == '\0')) {
        return NX_ERR_INVALID_ARGUMENT;
    }

    nx_status status = nx_operation_begin(&instance->operation, NX_OP_KIND_START,
                                          &instance->generation_counter);
    if (status != NX_STATUS_OK) {
        return status;
    }
    instance->start_params = *params;
    status = nx_step(instance, NX_PHASE_WAIT_DEPS);
    if (status != NX_STATUS_OK) {
        return nx_operation_finish(instance, status, 0);
    }
    status = nx_step(instance, NX_PHASE_PREPARE);
    if (status != NX_STATUS_OK) {
        return nx_operation_finish(instance, status, 0);
    }
    status = nx_raise(instance, NX_EVENT_START_REQUESTED, 0);
    if (status != NX_STATUS_OK) {
        return nx_operation_finish(instance, status, 0);
    }

    if (params->exec_start_pre != nullptr) {
        status = nx_hook_begin(instance, params->exec_start_pre, params->ready_timeout_ms,
                               NX_JS_PRE_HOOK);
        if (status != NX_STATUS_OK) {
            (void)nx_operation_fail(&instance->operation);
            (void)nx_service_apply(instance->service, NX_EVENT_START_FAILED, instance->job_code);
            return nx_operation_finish(instance, status, instance->job_code);
        }
        return NX_STATUS_OK;
    }
    return nx_launch_start(instance);
}

bool nx_service_instance_start_step(nx_service_instance *instance)
{
    if (instance == nullptr || instance->service == nullptr) {
        return true;
    }
    if (instance->job_stage == NX_JS_ONESHOT_STOP) {
        return nx_service_instance_stop_step(instance);
    }
    if (instance->operation.kind != NX_OP_KIND_START) {
        return true;
    }
    if (instance->service->current == NX_SERVICE_STOPPING) {
        instance->job_stage = NX_JOB_IDLE;
        return true;
    }

    switch (instance->job_stage) {
    case NX_JS_PRE_HOOK: {
        nx_status hook = NX_STATUS_OK;
        bool pending_failure = false;
        if (!nx_hook_poll(instance, &hook, &pending_failure)) {
            if (pending_failure) {
                nx_hook_report_failure(instance, hook);
                /* The failure is recorded; if the reap still cannot be confirmed
                 * past the deadline the job closes and leaves the handle owned so
                 * the cleanup progression, not this stage, finishes it. */
                if (nx_now_ms() >= (int64_t)instance->job_deadline_ms +
                                       NX_DRIVER_KILL_GRACE_MS) {
                    instance->job_stage = NX_JOB_IDLE;
                    return true;
                }
            }
            return false;
        }
        if (hook != NX_STATUS_OK) {
            if (nx_hook_failure_finished(instance)) {
                return true;
            }
            return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code, hook);
        }
        return nx_launch_start(instance) == NX_STATUS_OK
                   ? false
                   : instance->job_stage == NX_JOB_IDLE;
    }
    case NX_JS_SIMPLE_WAIT:
        /* A zombie is still visible in /proc, so "is alive" must mean "reaped
         * recently and still running", not "has not been collected". */
        nx_poll_main(instance);
        if (!nx_alive(instance)) {
            nx_poll_main(instance);
            return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code,
                                 NX_ERR_NO_SUCH_PROCESS);
        }
        if (nx_now_ms() >= (int64_t)instance->job_deadline_ms) {
            return nx_start_ready(instance);
        }
        return false;
    case NX_JS_NOTIFY_WAIT:
        if (nx_notify_poll_ready(instance->start_params.notify_fd, instance->process.pid)) {
            return nx_start_ready(instance);
        }
        if (!nx_alive(instance)) {
            nx_poll_main(instance);
            return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code,
                                 NX_ERR_NO_SUCH_PROCESS);
        }
        if (nx_now_ms() >= (int64_t)instance->job_deadline_ms) {
            nx_cleanup_process(instance);
            instance->job_deadline_ms = (uint64_t)nx_now_ms() + NX_DRIVER_KILL_GRACE_MS;
            instance->job_stage = NX_JS_CLEANUP;
            instance->job_status = NX_ERR_TIMEOUT;
            return false;
        }
        return false;
    case NX_JS_FORK_CHILD: {
        nx_reap_result reap = NX_REAP_RUNNING;
        int32_t code = 0;
        const nx_status status = nx_runtime_reap(&instance->process, &reap, &code);
        if (status == NX_STATUS_OK && reap == NX_REAP_RUNNING) {
            if (nx_now_ms() >= (int64_t)instance->job_deadline_ms) {
                /* Keep the handle so nx_start_fail() terminates the launcher and
                 * enters NX_JS_CLEANUP; dropping it here orphans the process. */
                return nx_start_fail(instance, NX_EVENT_START_TIMEOUT, 0, NX_ERR_TIMEOUT);
            }
            return false;
        }
        instance->has_process = false;
        if (status != NX_STATUS_OK || reap != NX_REAP_EXITED || code != 0) {
            return nx_start_fail(instance, NX_EVENT_START_FAILED, code, NX_ERR_EXEC_FAILED);
        }
        instance->job_deadline_ms = (uint64_t)nx_now_ms() + NX_DRIVER_PIDFILE_GRACE_MS;
        instance->job_stage = NX_JS_FORK_PIDFILE;
        return false;
    }
    case NX_JS_FORK_PIDFILE: {
        int daemon_pid = 0;
        if (nx_runtime_read_pidfile(instance->start_params.pid_file, &daemon_pid) ==
            NX_STATUS_OK) {
            const nx_status status = nx_runtime_adopt(daemon_pid,
                                                      instance->operation.generation,
                                                      &instance->process);
            if (status != NX_STATUS_OK) {
                return nx_start_fail(instance, NX_EVENT_START_FAILED, (int32_t)status, status);
            }
            instance->has_process = true;
            instance->pgid = 0;
            return nx_start_ready(instance);
        }
        if (nx_now_ms() >= (int64_t)instance->job_deadline_ms) {
            return nx_start_fail(instance, NX_EVENT_START_FAILED,
                                 (int32_t)NX_ERR_INVALID_ARGUMENT, NX_ERR_INVALID_ARGUMENT);
        }
        return false;
    }
    case NX_JS_ONESHOT_WAIT: {
        nx_reap_result reap = NX_REAP_RUNNING;
        int32_t code = 0;
        const nx_status status = nx_runtime_reap(&instance->process, &reap, &code);
        if (status == NX_STATUS_OK && reap == NX_REAP_RUNNING) {
            if (nx_now_ms() >= (int64_t)instance->job_deadline_ms) {
                /* Terminate through the shared cleanup stage: SIGTERM now,
                 * SIGKILL after the grace period, and the handle is cleared only
                 * once nx_poll_main() has actually collected the child. Dropping
                 * the handle here would leave an unreaped child behind. */
                return nx_start_fail(instance, NX_EVENT_START_TIMEOUT, 0, NX_ERR_TIMEOUT);
            }
            return false;
        }
        instance->has_process = false;
        if (status != NX_STATUS_OK || reap != NX_REAP_EXITED || code != 0) {
            return nx_start_fail(instance, NX_EVENT_START_FAILED, code, NX_ERR_EXEC_FAILED);
        }
        return nx_start_ready(instance);
    }
    case NX_JS_POST_HOOK: {
        nx_status hook = NX_STATUS_OK;
        bool pending_failure = false;
        if (!nx_hook_poll(instance, &hook, &pending_failure)) {
            if (pending_failure) {
                nx_hook_report_failure(instance, hook);
                /* Same rule as ExecStartPre: a reap that cannot be confirmed is
                 * reported, then the job closes and leaves the handle to cleanup. */
                if (nx_now_ms() >= (int64_t)instance->job_deadline_ms +
                                       NX_DRIVER_KILL_GRACE_MS) {
                    instance->job_stage = NX_JOB_IDLE;
                    return true;
                }
            }
            return false;
        }
        if (hook != NX_STATUS_OK) {
            if (nx_hook_failure_finished(instance)) {
                return true;
            }
            return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code, hook);
        }
        if (nx_raise(instance, NX_EVENT_READY_CONFIRMED, 0) != NX_STATUS_OK) {
            return nx_start_fail(instance, NX_EVENT_START_FAILED, 0, NX_ERR_ILLEGAL_TRANSITION);
        }
        return nx_start_complete_ok(instance);
    }
    case NX_JS_CLEANUP:
        nx_poll_main(instance);
        if (!instance->has_process && nx_group_gone(instance)) {
            instance->pgid = 0;
            instance->job_stage = NX_JOB_IDLE;
            return true;
        }
        if (nx_now_ms() >= (int64_t)instance->job_deadline_ms) {
            if (nx_now_ms() >= (int64_t)instance->job_deadline_ms + NX_DRIVER_KILL_GRACE_MS) {
                instance->job_stage = NX_JOB_IDLE;
                return true;
            }
            nx_cleanup_process(instance);
        }
        return false;
    default:
        return false;
    }
}

static void nx_stop_signal(nx_service_instance *instance, int signal_number)
{
    const nx_kill_mode mode = instance->stop_params.kill_mode;
    if (mode == NX_KILL_NONE) {
        return;
    }
    if (mode == NX_KILL_CONTROL_GROUP && instance->pgid > 0) {
        (void)nx_runtime_kill_group(instance->pgid, signal_number);
    } else if (instance->has_process) {
        (void)nx_runtime_signal(&instance->process, signal_number);
    }
}

static bool nx_stop_gone(nx_service_instance *instance)
{
    nx_poll_main(instance);
    /* KillMode=mixed stops the main process gracefully, then the whole group:
     * the group is still owned after the main pid is gone, so "gone" must
     * include the group for both group-owning modes. */
    if (instance->stop_params.kill_mode == NX_KILL_CONTROL_GROUP ||
        instance->stop_params.kill_mode == NX_KILL_MIXED) {
        return !instance->has_process && nx_group_gone(instance);
    }
    return !instance->has_process;
}

static bool nx_stop_kill(nx_service_instance *instance)
{
    const nx_kill_mode mode = instance->stop_params.kill_mode;
    if (mode == NX_KILL_NONE) {
        return false;
    }
    if (mode == NX_KILL_CONTROL_GROUP || mode == NX_KILL_MIXED) {
        if (instance->pgid > 0) {
            (void)nx_runtime_kill_group(instance->pgid, SIGKILL);
        }
    } else if (instance->has_process) {
        (void)nx_runtime_signal(&instance->process, SIGKILL);
    }
    return true;
}

static bool nx_stop_complete(nx_service_instance *instance)
{
    if (nx_step(instance, NX_PHASE_RELEASE) != NX_STATUS_OK ||
        nx_step(instance, NX_PHASE_STOP_COMPLETE) != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
        instance->job_status = NX_ERR_ILLEGAL_TRANSITION;
        instance->job_stage = NX_JOB_IDLE;
        return true;
    }
    /* Only drop the group id once the group is confirmed gone: clearing it
     * earlier would make any survivor unreachable. */
    if (nx_group_gone(instance)) {
        instance->pgid = 0;
    }
    instance->has_process = false;
    const nx_status status = nx_raise(instance, NX_EVENT_STOP_COMPLETED, 0);
    instance->job_status = status;
    instance->job_stage = NX_JOB_IDLE;
    return true;
}

static bool nx_stop_fail(nx_service_instance *instance, nx_status status)
{
    if (instance->has_process || instance->hook_active || instance->pgid > 0) {
        fprintf(stderr,
                "nx-manager: stop failed (%d); resources stay owned until the reap is "
                "confirmed\n",
                (int)status);
        (void)fflush(stderr);
    }
    (void)nx_operation_fail(&instance->operation);
    (void)nx_service_apply(instance->service, NX_EVENT_CLEANUP_FAILED, (int32_t)status);
    instance->job_status = status;
    instance->job_stage = NX_JOB_IDLE;
    return true;
}

nx_status nx_service_instance_stop_begin(nx_service_instance *instance,
                                         const nx_stop_params *params)
{
    if (instance == nullptr || instance->service == nullptr || params == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    const nx_service_state state = instance->service->current;
    /* A stop request may already have been recorded by the caller (manager
     * writes desired=STOPPED at request time); in that case the state machine
     * has already moved to STOPPING and this call must not reject it. */
    if (state != NX_SERVICE_RUNNING && state != NX_SERVICE_STARTING &&
        state != NX_SERVICE_STOPPING) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    const bool request_recorded = state == NX_SERVICE_STOPPING;

    nx_hook_cancel(instance);
    nx_status status = nx_operation_begin(&instance->operation, NX_OP_KIND_STOP,
                                          &instance->generation_counter);
    if (status != NX_STATUS_OK) {
        return status;
    }
    instance->stop_params = *params;
    if (!request_recorded) {
        status = nx_raise(instance, NX_EVENT_STOP_REQUESTED, 0);
        if (status != NX_STATUS_OK) {
            return nx_operation_finish(instance, status, 0);
        }
    }
    status = nx_step(instance, NX_PHASE_EXEC_STOP);
    if (status != NX_STATUS_OK) {
        return nx_operation_finish(instance, status, 0);
    }

    if (params->exec_stop != nullptr && instance->has_process) {
        status = nx_hook_begin(instance, params->exec_stop, params->stop_timeout_ms,
                               NX_JS_STOP_HOOK);
        if (status == NX_STATUS_OK) {
            return NX_STATUS_OK;
        }
        /* A missing or unexecutable ExecStop must not prevent the stop path. */
        fprintf(stderr,
                "nx-manager: ExecStop failed to start (errno=%d); continuing stop\n",
                (int)instance->job_code);
        (void)fflush(stderr);
    }
    instance->job_stage = NX_JS_STOP_SIGNAL;
    return NX_STATUS_OK;
}

bool nx_service_instance_stop_step(nx_service_instance *instance)
{
    if (instance == nullptr || instance->service == nullptr) {
        return true;
    }
    if (instance->operation.kind != NX_OP_KIND_STOP) {
        return true;
    }
    if (instance->service->current != NX_SERVICE_STOPPING) {
        instance->job_stage = NX_JOB_IDLE;
        return true;
    }

    /* A hook left active by a cancellation path that could not confirm its reap
     * must still be collected before the stop can advance. */
    if (instance->hook_active && instance->job_stage != NX_JS_STOP_HOOK &&
        instance->job_stage != NX_JS_ONESHOT_STOP && instance->job_stage != NX_JS_STOP_POST) {
        nx_status residual = NX_STATUS_OK;
        bool pending_failure = false;
        if (!nx_hook_poll(instance, &residual, &pending_failure)) {
            return false;
        }
    }

    if (instance->job_stage == NX_JS_STOP_HOOK ||
        instance->job_stage == NX_JS_ONESHOT_STOP) {
        if (instance->hook_active) {
            nx_status hook = NX_STATUS_OK;
            bool pending_failure = false;
            if (!nx_hook_poll(instance, &hook, &pending_failure)) {
                /* A hook whose reap cannot be confirmed is a stop failure, not a
                 * reason to wait forever: report it and keep the handle owned so
                 * cleanup can finish the remainder. */
                if (pending_failure &&
                    nx_now_ms() >= (int64_t)instance->job_deadline_ms +
                                       NX_DRIVER_KILL_GRACE_MS) {
                    return nx_stop_fail(instance,
                                        hook != NX_STATUS_OK ? hook : NX_ERR_TIMEOUT);
                }
                return false;
            }
            if (hook == NX_ERR_TIMEOUT) {
                return nx_stop_fail(instance, NX_ERR_TIMEOUT);
            }
        }
        instance->job_stage = NX_JS_STOP_SIGNAL;
    }

    if (instance->job_stage == NX_JS_STOP_SIGNAL) {
        if (nx_step(instance, NX_PHASE_SEND_TERM) != NX_STATUS_OK) {
            return nx_stop_fail(instance, NX_ERR_ILLEGAL_TRANSITION);
        }
        const int signal_number = instance->stop_params.kill_signal > 0
                                      ? instance->stop_params.kill_signal
                                      : SIGTERM;
        nx_stop_signal(instance, signal_number);
        const int timeout = instance->stop_params.stop_timeout_ms > 0
                                ? instance->stop_params.stop_timeout_ms
                                : NX_DRIVER_DEFAULT_EXEC_TIMEOUT_MS;
        instance->job_deadline_ms = (uint64_t)nx_now_ms() + (uint64_t)timeout;
        instance->job_stage = NX_JS_STOP_WAIT;
    }

    if (instance->job_stage == NX_JS_STOP_WAIT) {
        if (instance->operation.phase == NX_PHASE_SEND_TERM &&
            nx_step(instance, NX_PHASE_WAIT_EXIT) != NX_STATUS_OK) {
            return nx_stop_fail(instance, NX_ERR_ILLEGAL_TRANSITION);
        }
        /* mixed: once the main pid is gone there is nothing left to wait for
         * gracefully — remaining group members must be killed now. */
        const bool escalate_now = instance->stop_params.kill_mode == NX_KILL_MIXED &&
                                  !instance->has_process && instance->pgid > 0;
        if (!nx_stop_gone(instance) && !escalate_now &&
            nx_now_ms() < (int64_t)instance->job_deadline_ms) {
            return false;
        }
        instance->job_stage = NX_JS_STOP_KILL;
    }

    if (instance->job_stage == NX_JS_STOP_KILL) {
        if (nx_step(instance, NX_PHASE_SEND_KILL) != NX_STATUS_OK) {
            return nx_stop_fail(instance, NX_ERR_ILLEGAL_TRANSITION);
        }
        if (nx_stop_kill(instance)) {
            instance->job_deadline_ms = (uint64_t)nx_now_ms() + NX_DRIVER_KILL_GRACE_MS;
        }
        if (nx_step(instance, NX_PHASE_REAP) != NX_STATUS_OK) {
            return nx_stop_fail(instance, NX_ERR_ILLEGAL_TRANSITION);
        }
        instance->job_stage = NX_JS_STOP_REAP;
    }

    if (instance->job_stage == NX_JS_STOP_REAP) {
        if (nx_stop_gone(instance)) {
            if (instance->stop_params.exec_stop_post != nullptr &&
                nx_hook_begin(instance, instance->stop_params.exec_stop_post,
                              instance->stop_params.stop_timeout_ms, NX_JS_STOP_POST) ==
                    NX_STATUS_OK) {
                return false;
            }
            return nx_stop_complete(instance);
        }
        if (nx_now_ms() < (int64_t)instance->job_deadline_ms) {
            return false;
        }
        return nx_stop_fail(instance, NX_ERR_TIMEOUT);
    }

    if (instance->job_stage == NX_JS_STOP_POST) {
        nx_status post = NX_STATUS_OK;
        bool pending_failure = false;
        if (instance->hook_active && !nx_hook_poll(instance, &post, &pending_failure)) {
            if (pending_failure &&
                nx_now_ms() >= (int64_t)instance->job_deadline_ms + NX_DRIVER_KILL_GRACE_MS) {
                return nx_stop_fail(instance,
                                    post != NX_STATUS_OK ? post : NX_ERR_TIMEOUT);
            }
            return false;
        }
        if (post != NX_STATUS_OK) {
            /* ExecStopPost does not decide whether the stop succeeded, but its
             * failure must be recorded instead of silently dropped. */
            fprintf(stderr, "nx-manager: ExecStopPost failed (%d); stop result unchanged\n",
                    (int)post);
            (void)fflush(stderr);
            instance->job_code = (int32_t)post;
        }
        return nx_stop_complete(instance);
    }
    return false;
}

nx_status nx_service_instance_reload_begin(nx_service_instance *instance,
                                           const nx_reload_params *params)
{
    if (instance == nullptr || instance->service == nullptr || params == nullptr ||
        params->exec_reload == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (instance->service->current != NX_SERVICE_RUNNING) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    if (nx_service_instance_job_pending(instance) ||
        !nx_operation_is_terminal(&instance->operation)) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    const nx_status begin = nx_operation_begin(&instance->operation, NX_OP_KIND_RELOAD,
                                              &instance->generation_counter);
    if (begin != NX_STATUS_OK) {
        return begin;
    }
    instance->reload_params = *params;
    instance->reload_result = 1;
    if (nx_step(instance, NX_PHASE_EXEC_START) != NX_STATUS_OK) {
        instance->reload_result = 3;
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    const nx_status spawned = nx_hook_begin(instance, params->exec_reload,
                                            params->timeout_ms, NX_JS_RELOAD);
    if (spawned != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
        instance->job_stage = NX_JOB_IDLE;
        instance->reload_result = 3;
    }
    return spawned;
}

bool nx_service_instance_reload_step(nx_service_instance *instance)
{
    if (instance == nullptr || instance->job_stage != NX_JS_RELOAD) {
        return true;
    }
    nx_status result = NX_STATUS_OK;
    bool pending_failure = false;
    if (!nx_hook_poll(instance, &result, &pending_failure)) {
        /* A reload hook whose reap cannot be confirmed must not keep the job
         * pending forever: report the failure and hand the handle to cleanup. */
        if (pending_failure &&
            nx_now_ms() >= (int64_t)instance->job_deadline_ms + NX_DRIVER_KILL_GRACE_MS) {
            (void)nx_operation_fail(&instance->operation);
            instance->reload_result = 3;
            instance->job_stage = NX_JOB_IDLE;
            return true;
        }
        return false;
    }
    instance->job_stage = NX_JOB_IDLE;
    if (result != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
        instance->reload_result = 3;
        return true;
    }
    const nx_status advanced = nx_step(instance, NX_PHASE_START_COMPLETE);
    instance->reload_result = advanced == NX_STATUS_OK ? 2 : 3;
    return true;
}

bool nx_service_instance_poll_exit(nx_service_instance *instance,
                                   nx_reap_result *result, int32_t *code)
{
    if (instance == nullptr || instance->service == nullptr || !instance->has_process) {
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
    if (reap_status == NX_ERR_NO_SUCH_PROCESS && nx_runtime_is_alive(&instance->process)) {
        return false;
    }
    if (reap_status == NX_ERR_NO_SUCH_PROCESS) {
        local_result = NX_REAP_EXITED;
        local_code = 0;
    }
    instance->has_process = false;
    if (result != nullptr) {
        *result = local_result;
    }
    if (code != nullptr) {
        *code = local_code;
    }
    return true;
}
