#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <time.h>

#include <nx/instance.h>
#include <nx/phase_policy.h>
#include <nx/operation.h>
#include <nx/runtime.h>

#include "driver_internal.h"

bool nx_driver_job_bind(nx_service_instance *instance)
{
    if (instance->job_counter == UINT64_MAX) {
        /* Do not publish a duplicate ID: exhaustion must surface as a refusal,
         * not as a silently reused correlation token. */
        return false;
    }
    instance->job_counter++;
    instance->job_id = instance->job_counter;
    instance->job_generation = instance->operation.generation;
    /* A new job edge starts with a clean result. In particular this clears a
     * stale-generation marker left by the previous operation's fence. */
    instance->job_status = NX_STATUS_OK;
    instance->job_code = 0;
    return true;
}

bool nx_driver_job_drop_if_stale(nx_service_instance *instance)
{
    if (instance->job_stage == NX_JOB_IDLE ||
        instance->job_generation == instance->operation.generation) {
        return false;
    }
    /* A job from an older operation must never publish into the new one. */
    instance->job_stage = NX_JOB_IDLE;
    instance->job_generation = 0;
    instance->job_status = NX_ERR_STALE_GENERATION;
    instance->job_code = 0;
    return true;
}

bool nx_service_instance_job_pending(const nx_service_instance *instance)
{
    return instance != nullptr && instance->job_stage != NX_JOB_IDLE;
}

bool nx_service_instance_owns_resources(const nx_service_instance *instance)
{
    return instance != nullptr &&
           (instance->has_process || instance->hook_active || instance->pgid > 0);
}

nx_status nx_driver_operation_finish(nx_service_instance *instance, nx_status status,
                                     int32_t code)
{
    instance->job_status = status;
    instance->job_code = code;
    instance->job_stage = NX_JOB_IDLE;
    return status;
}

static nx_status nx_launch_start(nx_service_instance *instance)
{
    nx_status status = nx_driver_step(instance, NX_PHASE_EXEC_START);
    if (status != NX_STATUS_OK) {
        return nx_driver_operation_finish(instance, status, 0);
    }

    int32_t child_errno = 0;
    if (!nx_driver_job_bind(instance)) {
        (void)nx_operation_fail(&instance->operation);
        (void)nx_service_apply(instance->service, NX_EVENT_START_FAILED, 0);
        return nx_driver_operation_finish(instance, NX_ERR_ILLEGAL_TRANSITION, 0);
    }
    status = nx_runtime_spawn(instance->start_params.exec_start,
                              instance->operation.generation, &instance->process, &child_errno);
    if (status != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
        (void)nx_service_apply(instance->service, NX_EVENT_START_FAILED, child_errno);
        return nx_driver_operation_finish(instance, status, child_errno);
    }
    instance->has_process = true;
    const nx_service_type type = instance->start_params.type;
    instance->kill_mode = type == NX_SVC_TYPE_FORKING ? NX_KILL_PROCESS
                                                      : instance->start_params.kill_mode;
    instance->pgid = instance->kill_mode == NX_KILL_CONTROL_GROUP ||
                            instance->kill_mode == NX_KILL_MIXED
                        ? instance->process.pid
                        : 0;
    instance->group_kill_deadline_ms = 0;

    status = nx_driver_step(instance, NX_PHASE_WAIT_READY);
    if (status != NX_STATUS_OK) {
        return nx_driver_operation_finish(instance, status, 0);
    }

    const uint32_t ready_ms = nx_phase_timeout_ms(
        NX_PHASE_WAIT_READY,
        instance->start_params.ready_timeout_ms > 0
            ? (uint32_t)instance->start_params.ready_timeout_ms
            : 0u);
    instance->job_deadline_ms = (uint64_t)nx_driver_now_ms() + (uint64_t)ready_ms;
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
        /* Type=simple/exec is active once the process exists. Probe only for
         * an immediate exit, capped independently of TimeoutStartSec: waiting
         * the whole start budget would make every healthy start look pending to
         * a short-lived IPC client. TimeoutStartSec still bounds hooks and
         * notify/forking readiness above. */
        instance->job_deadline_ms =
            (uint64_t)nx_driver_now_ms() +
            (uint64_t)(instance->start_params.ready_timeout_ms > 0 &&
                               instance->start_params.ready_timeout_ms <
                                   NX_DRIVER_MIN_READY_PROBE_MS
                           ? instance->start_params.ready_timeout_ms
                           : NX_DRIVER_MIN_READY_PROBE_MS);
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
        if (instance->pgid > 0) {
            (void)nx_runtime_kill_group(instance->pgid, SIGTERM);
        } else {
            (void)nx_runtime_signal(&instance->process, SIGTERM);
        }
        (void)nx_driver_job_bind(instance);
        instance->job_deadline_ms = (uint64_t)nx_driver_now_ms() + NX_DRIVER_TERM_GRACE_MS;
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
        nx_status begin = NX_ERR_ILLEGAL_TRANSITION;
        if (instance->job_counter != UINT64_MAX) {
            begin = nx_operation_begin(&instance->operation, NX_OP_KIND_STOP,
                                       &instance->generation_counter);
        }
        if (begin == NX_STATUS_OK && nx_driver_job_bind(instance)) {
            begin = nx_driver_raise(instance, NX_EVENT_STOP_REQUESTED, 0);
        } else if (begin == NX_STATUS_OK) {
            begin = NX_ERR_ILLEGAL_TRANSITION;
        }
        if (begin == NX_STATUS_OK) {
            begin = nx_driver_step(instance, NX_PHASE_EXEC_STOP);
        }
        /* A finished oneshot says nothing about the group it leaves behind;
         * keep the pgid while the group is alive so the stop path can collect it. */
        if (nx_driver_group_gone(instance)) {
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

/* Commit the start only after every readiness gate, including ExecStartPost,
 * has succeeded. In particular, START_COMPLETE must not turn the operation
 * terminal while a post hook can still fail it: nx_operation_fail() rejects a
 * terminal operation, which would leave FAILED service state paired with a
 * "completed" operation. */
static bool nx_start_finish(nx_service_instance *instance)
{
    if (nx_driver_step(instance, NX_PHASE_START_COMPLETE) != NX_STATUS_OK) {
        /* The phase bookkeeping refused the completion; treating the service as
         * started would hide that. */
        return nx_start_fail(instance, NX_EVENT_START_FAILED, 0,
                             NX_ERR_ILLEGAL_PHASE);
    }
    if (nx_driver_raise(instance, NX_EVENT_READY_CONFIRMED, 0) != NX_STATUS_OK) {
        return nx_start_fail(instance, NX_EVENT_START_FAILED, 0, NX_ERR_ILLEGAL_TRANSITION);
    }
    return nx_start_complete_ok(instance);
}

static bool nx_start_ready(nx_service_instance *instance)
{
    if (instance->start_params.exec_start_post != nullptr) {
        if (nx_driver_hook_begin(instance, instance->start_params.exec_start_post,
                                 instance->start_params.ready_timeout_ms,
                                 NX_JS_POST_HOOK) != NX_STATUS_OK) {
            return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code,
                                 NX_ERR_EXEC_FAILED);
        }
        return false;
    }
    return nx_start_finish(instance);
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
    if (instance->has_process || instance->hook_active ||
        (instance->pgid > 0 && nx_runtime_group_alive(instance->pgid))) {
        /* A new start must not overwrite a process or hook handle that the
         * cleanup progression still owns. */
        return NX_ERR_CLEANUP_PENDING;
    }
    if (nx_service_instance_job_pending(instance) ||
        !nx_operation_is_terminal(&instance->operation)) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    if (params->type == NX_SVC_TYPE_TARGET) {
        if (params->exec_start_pre_count != 0 || params->remain_after_exit == false) {
            return NX_ERR_INVALID_ARGUMENT;
        }
    } else {
        if (params->exec_start == nullptr || params->exec_start->argv[0] == nullptr) {
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    if (params->type == NX_SVC_TYPE_FORKING &&
        (params->pid_file == nullptr || params->pid_file[0] == '\0')) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (params->exec_start_pre_count < 0 ||
        params->exec_start_pre_count > NX_UNIT_EXEC_PRE_MAX ||
        (params->exec_start_pre_count > 0 && params->exec_start_pre == nullptr)) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (instance->job_counter == UINT64_MAX) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }

    nx_status status = nx_operation_begin(&instance->operation, NX_OP_KIND_START,
                                          &instance->generation_counter);
    if (status != NX_STATUS_OK) {
        return status;
    }
    instance->start_params = *params;
    instance->pre_hook_index = 0;
    status = nx_driver_step(instance, NX_PHASE_WAIT_DEPS);
    if (status != NX_STATUS_OK) {
        return nx_driver_operation_finish(instance, status, 0);
    }
    status = nx_driver_step(instance, NX_PHASE_PREPARE);
    if (status != NX_STATUS_OK) {
        return nx_driver_operation_finish(instance, status, 0);
    }
    status = nx_driver_raise(instance, NX_EVENT_START_REQUESTED, 0);
    if (status != NX_STATUS_OK) {
        return nx_driver_operation_finish(instance, status, 0);
    }

    if (params->type == NX_SVC_TYPE_TARGET) {
        /* A target has no process. Consume the start phases and publish
         * readiness directly; the five-state FSM still owns the transition. */
        status = nx_driver_step(instance, NX_PHASE_EXEC_START);
        if (status == NX_STATUS_OK) {
            status = nx_driver_step(instance, NX_PHASE_WAIT_READY);
        }
        if (status == NX_STATUS_OK) {
            status = nx_driver_step(instance, NX_PHASE_START_COMPLETE);
        }
        if (status == NX_STATUS_OK) {
            status = nx_driver_raise(instance, NX_EVENT_READY_CONFIRMED, 0);
        }
        instance->job_status = status;
        instance->job_code = 0;
        instance->job_stage = NX_JOB_IDLE;
        return status;
    }
    if (params->exec_start_pre_count > 0) {
        status = nx_driver_hook_begin(instance, &params->exec_start_pre[0],
                               params->ready_timeout_ms, NX_JS_PRE_HOOK);
        if (status != NX_STATUS_OK) {
            (void)nx_operation_fail(&instance->operation);
            (void)nx_service_apply(instance->service, NX_EVENT_START_FAILED, instance->job_code);
            return nx_driver_operation_finish(instance, status, instance->job_code);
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
    if (instance->operation.kind == NX_OP_KIND_START &&
        instance->job_stage == NX_JOB_IDLE &&
        instance->job_status == NX_ERR_STALE_GENERATION &&
        !nx_operation_is_terminal(&instance->operation)) {
        /* The fence dropped the old job edge on the previous step. There is no
         * live job left that could publish START_COMPLETE, so settle the
         * operation as failed instead of leaving STARTING pending forever. */
        return nx_start_fail(instance, NX_EVENT_START_FAILED,
                             NX_ERR_STALE_GENERATION, NX_ERR_STALE_GENERATION);
    }
    if (nx_driver_job_drop_if_stale(instance)) {
        return true;
    }
    if (instance->job_stage == NX_JS_ONESHOT_STOP) {
        return nx_service_instance_stop_step(instance);
    }
    if (instance->operation.kind != NX_OP_KIND_START) {
        return true;
    }
    if (instance->job_stage != NX_JS_CLEANUP && instance->has_process &&
        !nx_driver_generation_current(instance, instance->process.generation)) {
        /* A process handle from an older generation cannot satisfy this start,
         * even if its PID is still alive. Do not let its later events advance
         * the newly accepted operation; fail and hand ownership to cleanup. */
        return nx_start_fail(instance, NX_EVENT_START_FAILED, 0,
                             NX_ERR_STALE_GENERATION);
    }
    if (instance->service->current == NX_SERVICE_STOPPING) {
        instance->job_stage = NX_JOB_IDLE;
        return true;
    }

    switch (instance->job_stage) {
    case NX_JS_PRE_HOOK: {
        nx_status hook = NX_STATUS_OK;
        bool pending_failure = false;
        if (instance->hook_active &&
            !nx_driver_generation_current(instance, instance->hook.generation)) {
            (void)nx_runtime_signal(&instance->hook, SIGKILL);
            return nx_start_fail(instance, NX_EVENT_START_FAILED, 0,
                                 NX_ERR_STALE_GENERATION);
        }
        if (!nx_driver_hook_poll(instance, &hook, &pending_failure)) {
            if (pending_failure) {
                nx_driver_hook_report_failure(instance, hook);
                /* The failure is recorded; if the reap still cannot be confirmed
                 * past the deadline the job closes and leaves the handle owned so
                 * the cleanup progression, not this stage, finishes it. */
                if (nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms +
                                       NX_DRIVER_KILL_GRACE_MS) {
                    instance->job_stage = NX_JOB_IDLE;
                    return true;
                }
            }
            return false;
        }
        if (hook != NX_STATUS_OK) {
            if (nx_driver_hook_failure_finished(instance)) {
                return true;
            }
            return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code, hook);
        }
        instance->pre_hook_index += 1;
        if (instance->pre_hook_index < instance->start_params.exec_start_pre_count) {
            const nx_status next = nx_driver_hook_begin(
                instance, &instance->start_params.exec_start_pre[instance->pre_hook_index],
                instance->start_params.ready_timeout_ms, NX_JS_PRE_HOOK);
            if (next != NX_STATUS_OK) {
                return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code,
                                     NX_ERR_EXEC_FAILED);
            }
            return false;
        }
        return nx_launch_start(instance) == NX_STATUS_OK
                   ? false
                   : instance->job_stage == NX_JOB_IDLE;
    }
    case NX_JS_SIMPLE_WAIT:
        /* A zombie is still visible in /proc, so "is alive" must mean "reaped
         * recently and still running", not "has not been collected". */
        nx_driver_poll_main(instance);
        if (!nx_driver_alive(instance)) {
            nx_driver_poll_main(instance);
            return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code,
                                 NX_ERR_NO_SUCH_PROCESS);
        }
        if (nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms) {
            /* Close the boundary race: a child that exited between the poll at
             * the top of this step and the deadline check must still be
             * classified as an immediate start failure, not as RUNNING. */
            nx_driver_poll_main(instance);
            if (!nx_driver_alive(instance)) {
                return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code,
                                     NX_ERR_NO_SUCH_PROCESS);
            }
            return nx_start_ready(instance);
        }
        return false;
    case NX_JS_NOTIFY_WAIT:
        if (nx_notify_poll_ready(instance->start_params.notify_fd, instance->process.pid)) {
            return nx_start_ready(instance);
        }
        if (!nx_driver_alive(instance)) {
            nx_driver_poll_main(instance);
            return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code,
                                 NX_ERR_NO_SUCH_PROCESS);
        }
        if (nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms) {
            /* A notify start that never confirms readiness is a start timeout,
             * not a silent transition to idle. Route it through the shared
             * failure path so the operation is marked failed and the service
             * leaves STARTING instead of remaining there with no pending job. */
            return nx_start_fail(instance, NX_EVENT_START_TIMEOUT, 0, NX_ERR_TIMEOUT);
        }
        return false;
    case NX_JS_FORK_CHILD: {
        nx_reap_result reap = NX_REAP_RUNNING;
        int32_t code = 0;
        const nx_status status = nx_runtime_reap(&instance->process, &reap, &code);
        if (status == NX_STATUS_OK && reap == NX_REAP_RUNNING) {
            if (nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms) {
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
        instance->job_deadline_ms =
            (uint64_t)nx_driver_now_ms() +
            (uint64_t)nx_phase_timeout_ms(
                NX_PHASE_WAIT_READY,
                instance->start_params.ready_timeout_ms > 0
                    ? (uint32_t)instance->start_params.ready_timeout_ms
                    : 0u);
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
        if (nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms) {
            return nx_start_fail(instance, NX_EVENT_START_TIMEOUT, 0, NX_ERR_TIMEOUT);
        }
        return false;
    }
    case NX_JS_ONESHOT_WAIT: {
        nx_reap_result reap = NX_REAP_RUNNING;
        int32_t code = 0;
        const nx_status status = nx_runtime_reap(&instance->process, &reap, &code);
        if (status == NX_STATUS_OK && reap == NX_REAP_RUNNING) {
            if (nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms) {
                /* Terminate through the shared cleanup stage: SIGTERM now,
                 * SIGKILL after the grace period, and the handle is cleared only
                 * once nx_driver_poll_main() has actually collected the child. Dropping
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
        if (instance->hook_active &&
            !nx_driver_generation_current(instance, instance->hook.generation)) {
            (void)nx_runtime_signal(&instance->hook, SIGKILL);
            return nx_start_fail(instance, NX_EVENT_START_FAILED, 0,
                                 NX_ERR_STALE_GENERATION);
        }
        if (!nx_driver_hook_poll(instance, &hook, &pending_failure)) {
            if (pending_failure) {
                nx_driver_hook_report_failure(instance, hook);
                /* Same rule as ExecStartPre: a reap that cannot be confirmed is
                 * reported, then the job closes and leaves the handle to cleanup. */
                if (nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms +
                                       NX_DRIVER_KILL_GRACE_MS) {
                    instance->job_stage = NX_JOB_IDLE;
                    return true;
                }
            }
            return false;
        }
        if (hook != NX_STATUS_OK) {
            if (nx_driver_hook_failure_finished(instance)) {
                return true;
            }
            return nx_start_fail(instance, NX_EVENT_START_FAILED, instance->job_code, hook);
        }
        return nx_start_finish(instance);
    }
    case NX_JS_CLEANUP:
        nx_driver_poll_main(instance);
        if (!instance->has_process && nx_driver_group_gone(instance)) {
            instance->pgid = 0;
            instance->job_stage = NX_JOB_IDLE;
            return true;
        }
        if (nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms) {
            if (nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms + NX_DRIVER_KILL_GRACE_MS) {
                instance->job_stage = NX_JOB_IDLE;
                return true;
            }
            nx_driver_cleanup_process(instance);
        }
        return false;
    default:
        return false;
    }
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
    if (instance->hook_active ||
        nx_service_instance_job_pending(instance) ||
        !nx_operation_is_terminal(&instance->operation) ||
        instance->job_counter == UINT64_MAX) {
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    const nx_status begin = nx_operation_begin(&instance->operation, NX_OP_KIND_RELOAD,
                                              &instance->generation_counter);
    if (begin != NX_STATUS_OK) {
        return begin;
    }
    instance->reload_params = *params;
    instance->reload_result = 1;
    if (nx_driver_step(instance, NX_PHASE_RELOAD_EXEC) != NX_STATUS_OK) {
        instance->reload_result = 3;
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    const nx_status spawned = nx_driver_hook_begin(instance, params->exec_reload,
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
    if (instance == nullptr) {
        return true;
    }
    if (instance->operation.kind == NX_OP_KIND_RELOAD &&
        instance->job_stage == NX_JOB_IDLE &&
        instance->job_status == NX_ERR_STALE_GENERATION &&
        !nx_operation_is_terminal(&instance->operation)) {
        /* The reload job edge was fenced off; no hook completion can close the
         * operation. Cancel the orphan hook and record a failed reload instead
         * of reporting pending=reload forever. */
        if (instance->hook_active) {
            (void)nx_runtime_signal(&instance->hook, SIGKILL);
        }
        (void)nx_operation_fail(&instance->operation);
        instance->reload_result = 3;
        return true;
    }
    if (instance->job_stage != NX_JS_RELOAD) {
        return true;
    }
    if (nx_driver_job_drop_if_stale(instance)) {
        return true;
    }
    if (instance->service->current != NX_SERVICE_RUNNING) {
        /* The main process left RUNNING while ExecReload was still in flight.
         * The reload can no longer describe a live instance: cancel its hook
         * (the cleanup path reaps it) and close the operation as failed before
         * cleanup mistakes a reaped handle for a successful reload. */
        if (instance->hook_active) {
            (void)nx_runtime_signal(&instance->hook, SIGKILL);
        }
        if (!nx_operation_is_terminal(&instance->operation)) {
            (void)nx_operation_fail(&instance->operation);
        }
        instance->reload_result = 3;
        instance->job_stage = NX_JOB_IDLE;
        return true;
    }
    nx_status result = NX_STATUS_OK;
    bool pending_failure = false;
    if (instance->hook_active &&
        !nx_driver_generation_current(instance, instance->hook.generation)) {
        (void)nx_runtime_signal(&instance->hook, SIGKILL);
        (void)nx_operation_fail(&instance->operation);
        instance->reload_result = 3;
        instance->job_stage = NX_JOB_IDLE;
        return true;
    }
    if (!nx_driver_hook_poll(instance, &result, &pending_failure)) {
        /* A reload hook whose reap cannot be confirmed must not keep the job
         * pending forever. The operation is already failed by the timeout; the
         * unreaped handle stays owned for cleanup and blocks another reload. */
        if (pending_failure) {
            instance->job_status = result;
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
    const nx_status advanced = nx_driver_step(instance, NX_PHASE_RELOAD_COMPLETE);
    instance->reload_result = advanced == NX_STATUS_OK ? 2 : 3;
    return true;
}

