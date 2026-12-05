#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <time.h>

#include <nx/instance.h>
#include <nx/operation.h>
#include <nx/runtime.h>

#include "driver_internal.h"

int64_t nx_driver_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

nx_status nx_driver_step(nx_service_instance *instance, nx_operation_phase phase)
{
    const nx_status status = nx_operation_advance(&instance->operation, phase);
    if (status != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
    }
    return status;
}

nx_status nx_driver_raise(nx_service_instance *instance, nx_service_event event, int32_t code)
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
    instance->group_kill_deadline_ms = 0;
    instance->has_process = false;
    instance->hook_active = false;
    instance->job_stage = NX_JOB_IDLE;
    instance->job_generation = 0;
    instance->job_counter = 0;
    instance->job_id = 0;
    instance->job_deadline_ms = 0;
    instance->job_status = NX_STATUS_OK;
    instance->job_code = 0;
    instance->start_params = (nx_start_params){0};
    instance->stop_params = (nx_stop_params){0};
    instance->reload_params = (nx_reload_params){0};
    instance->reload_result = 0;
}

bool nx_driver_group_gone(const nx_service_instance *instance)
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

bool nx_driver_alive(const nx_service_instance *instance)
{
    return instance->has_process && nx_runtime_is_alive(&instance->process);
}

/* The handle belongs to the operation that is currently being executed.
 * Generation numbers are the fence between an operation and any completion
 * that was produced for an earlier generation. */
bool nx_driver_generation_current(nx_service_instance *instance, uint64_t generation)
{
    return instance != nullptr &&
           nx_operation_charge(&instance->operation, generation) == NX_STATUS_OK;
}

void nx_driver_poll_main(nx_service_instance *instance)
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

nx_status nx_driver_hook_begin(nx_service_instance *instance, const nx_spawn_config *hook,
                               int timeout_ms, int stage)
{
    if (instance->hook_active) {
        /* An unreaped hook still owns its pid and process handle. Starting a
         * second hook here would overwrite that handle and leak the child. */
        instance->job_code = 0;
        return NX_ERR_ILLEGAL_TRANSITION;
    }
    if (instance->job_counter == UINT64_MAX) return NX_ERR_ILLEGAL_TRANSITION;
    int32_t child_errno = 0;
    const nx_status status = nx_runtime_spawn(hook, instance->operation.generation, &instance->hook,
                                             &child_errno);
    if (status != NX_STATUS_OK) {
        instance->job_code = child_errno;
        return status;
    }
    instance->hook_active = true;
    (void)nx_driver_job_bind(instance);
    const uint32_t limit = nx_phase_timeout_ms(nx_hook_timeout_phase(stage), timeout_ms > 0 ? (uint32_t)timeout_ms : 0u);
    instance->job_deadline_ms = (uint64_t)nx_driver_now_ms() + (uint64_t)limit;
    instance->job_stage = stage;
    return NX_STATUS_OK;
}

bool nx_driver_hook_poll(nx_service_instance *instance, nx_status *result,
                         bool *pending_failure)
{
    nx_reap_result reap = NX_REAP_RUNNING;
    int32_t code = 0;
    const nx_status status = nx_runtime_reap(&instance->hook, &reap, &code);
    *pending_failure = false;
    if (status == NX_STATUS_OK && reap == NX_REAP_RUNNING) {
        if (nx_driver_now_ms() < (int64_t)instance->job_deadline_ms) {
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

static void nx_hook_cancel(nx_service_instance *instance, bool wait);
void nx_driver_cleanup_process(nx_service_instance *instance);
/* Mark the start operation failed as soon as the hook deadline passes, while the
 * hook handle stays owned: the job remains pending until its reap is confirmed. */
void nx_driver_hook_report_failure(nx_service_instance *instance, nx_status failure)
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
bool nx_driver_hook_failure_finished(nx_service_instance *instance)
{
    if (!nx_operation_is_terminal(&instance->operation) ||
        instance->job_status == NX_STATUS_OK) {
        return false;
    }
    instance->job_stage = NX_JOB_IDLE;
    return true;
}

bool nx_service_instance_start_post_active(const nx_service_instance *instance)
{
    return instance != nullptr && instance->service != nullptr &&
           instance->service->current == NX_SERVICE_STARTING &&
           instance->job_stage == NX_JS_POST_HOOK;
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
    if (!nx_driver_hook_poll(instance, &hook, &pending_failure)) {
        return NX_ERR_CLEANUP_PENDING;
    }
    return NX_STATUS_OK;
}

/* KillMode=none means the stop timeout must not turn into a Manager-issued
 * signal. Keep the handle owned so a later exit is still reaped, but never
 * escalate to SIGKILL behind the policy's back. */
static bool nx_cleanup_respects_no_signals(const nx_service_instance *instance)
{
    return instance->service != nullptr &&
           instance->service->failure_stage == NX_FAILURE_STOP_CLEANUP &&
           instance->stop_params.kill_mode == NX_KILL_NONE;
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
    const bool no_signals = nx_cleanup_respects_no_signals(instance);

    if (instance->hook_active) {
        (void)nx_runtime_signal(&instance->hook, SIGKILL);
        nx_status hook = NX_STATUS_OK;
        bool pending_failure = false;
        if (!nx_driver_hook_poll(instance, &hook, &pending_failure)) {
            owned = true;
        }
    }

    if (instance->has_process) {
        if (!no_signals) {
            if (instance->pgid > 0) {
                (void)nx_runtime_kill_group(instance->pgid, SIGKILL);
            } else {
                (void)nx_runtime_signal(&instance->process, SIGKILL);
            }
        }
        nx_driver_poll_main(instance);
        owned = owned || instance->has_process;
    }

    if (instance->pgid > 0) {
        if (nx_driver_group_gone(instance)) {
            instance->pgid = 0;
            instance->group_kill_deadline_ms = 0;
        } else if (instance->group_kill_deadline_ms != 0 &&
                   nx_driver_now_ms() < (int64_t)instance->group_kill_deadline_ms) {
            /* An exited main process left a group that was already sent TERM.
             * Keep the group owned, but return to the event loop instead of
             * sleeping through the grace window. */
            owned = true;
        } else {
            (void)nx_runtime_kill_group(instance->pgid, SIGKILL);
            instance->group_kill_deadline_ms = 0;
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
    nx_hook_cancel(instance, false);
    if (instance->has_process) {
        /* Cancellation runs on the manager's IPC/event-loop thread. SIGKILL and
         * one non-blocking reap attempt settle the common case; a child not yet
         * collected stays owned and is finished by the cleanup progression
         * rather than spinning here and delaying every other client. */
        nx_driver_cleanup_process(instance);
        nx_reap_result reap = NX_REAP_RUNNING;
        int32_t code = 0;
        const nx_status status = nx_runtime_reap(&instance->process, &reap, &code);
        if (nx_handle_released(status, reap, &instance->process)) {
            instance->has_process = false;
            if (nx_driver_group_gone(instance)) {
                instance->pgid = 0;
            }
        }
    }
    (void)nx_operation_fail(&instance->operation);
    instance->job_stage = NX_JOB_IDLE;
    instance->job_status = NX_ERR_ILLEGAL_TRANSITION;
}

static void nx_hook_cancel(nx_service_instance *instance, bool wait)
{
    if (!instance->hook_active) {
        return;
    }
    (void)nx_runtime_signal(&instance->hook, SIGKILL);
    /* A stop that is about to start ExecStop must not race an old hook, so it
     * gets a short bounded reap window. A mere start cancellation runs on the
     * IPC/event-loop thread and only makes one non-blocking attempt; an
     * unconfirmed handle stays owned and is finished by cleanup. */
    const int attempts = wait ? 20 : 1;
    for (int i = 0; i < attempts; ++i) {
        nx_reap_result reap = NX_REAP_RUNNING;
        int32_t code = 0;
        const nx_status status = nx_runtime_reap(&instance->hook, &reap, &code);
        if (nx_handle_released(status, reap, &instance->hook)) {
            instance->hook_active = false;
            return;
        }
        if (wait) {
            struct timespec pause = {0, 2 * 1000000L};
            (void)nanosleep(&pause, nullptr);
        }
    }
    /* Unconfirmed: keep the handle so a later poll can still collect it. */
}

void nx_driver_cleanup_process(nx_service_instance *instance)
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
    nx_driver_poll_main(instance);
    /* KillMode=mixed stops the main process gracefully, then the whole group:
     * the group is still owned after the main pid is gone, so "gone" must
     * include the group for both group-owning modes. */
    if (instance->stop_params.kill_mode == NX_KILL_CONTROL_GROUP ||
        instance->stop_params.kill_mode == NX_KILL_MIXED) {
        return !instance->has_process && nx_driver_group_gone(instance);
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
    if (nx_driver_step(instance, NX_PHASE_RELEASE) != NX_STATUS_OK ||
        nx_driver_step(instance, NX_PHASE_STOP_COMPLETE) != NX_STATUS_OK) {
        (void)nx_operation_fail(&instance->operation);
        instance->job_status = NX_ERR_ILLEGAL_TRANSITION;
        instance->job_stage = NX_JOB_IDLE;
        return true;
    }
    /* Only drop the group id once the group is confirmed gone: clearing it
     * earlier would make any survivor unreachable. */
    if (nx_driver_group_gone(instance)) {
        instance->pgid = 0;
        instance->group_kill_deadline_ms = 0;
    }
    instance->has_process = false;
    const nx_status status = nx_driver_raise(instance, NX_EVENT_STOP_COMPLETED, 0);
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
    if (instance->job_counter == UINT64_MAX) return NX_ERR_ILLEGAL_TRANSITION;
    /* Allocate the operation before touching the cancel path: a rejected
     * generation must leave the existing hook and operation untouched. */
    nx_status status = nx_operation_begin(&instance->operation, NX_OP_KIND_STOP,
                                          &instance->generation_counter);
    if (status != NX_STATUS_OK) {
        return status;
    }
    (void)nx_driver_job_bind(instance);
    nx_hook_cancel(instance, true);
    if (instance->hook_active) {
        /* The old START hook did not confirm its reap in the short stop
         * window. Give the residual-hook path its own bounded grace instead of
         * inheriting the (possibly much later) start deadline. */
        instance->job_deadline_ms =
            (uint64_t)nx_driver_now_ms() + NX_DRIVER_KILL_GRACE_MS;
    }
    instance->stop_params = *params;
    if (!request_recorded) {
        status = nx_driver_raise(instance, NX_EVENT_STOP_REQUESTED, 0);
        if (status != NX_STATUS_OK) {
            return nx_driver_operation_finish(instance, status, 0);
        }
    }
    status = nx_driver_step(instance, NX_PHASE_EXEC_STOP);
    if (status != NX_STATUS_OK) {
        return nx_driver_operation_finish(instance, status, 0);
    }

    if (!instance->hook_active && params->exec_stop != nullptr && instance->has_process) {
        status = nx_driver_hook_begin(instance, params->exec_stop, params->stop_timeout_ms,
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
    if (instance->operation.kind == NX_OP_KIND_STOP &&
        instance->job_stage == NX_JOB_IDLE &&
        instance->job_status == NX_ERR_STALE_GENERATION &&
        !nx_operation_is_terminal(&instance->operation)) {
        /* A stale job was fenced off on the previous step. No live edge can
         * publish STOP_COMPLETE now, so fail the stop and hand the still-owned
         * resources to the cleanup progression. */
        return nx_stop_fail(instance, NX_ERR_STALE_GENERATION);
    }
    if (nx_driver_job_drop_if_stale(instance)) {
        return true;
    }
    if (instance->operation.kind != NX_OP_KIND_STOP) {
        return true;
    }
    if (instance->service->current != NX_SERVICE_STOPPING) {
        instance->job_stage = NX_JOB_IDLE;
        return true;
    }

    /* A hook left active by a failed cancellation must be collected first. */
    if (instance->hook_active && instance->job_stage != NX_JS_STOP_HOOK &&
        instance->job_stage != NX_JS_ONESHOT_STOP && instance->job_stage != NX_JS_STOP_POST) {
        nx_status residual = NX_STATUS_OK;
        bool pending_failure = false;
        if (!nx_driver_hook_poll(instance, &residual, &pending_failure)) {
            /* After grace, fail the stop but keep the handle for cleanup. */
            if (pending_failure &&
                nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms +
                                           NX_DRIVER_KILL_GRACE_MS) {
                return nx_stop_fail(instance, NX_ERR_TIMEOUT);
            }
            return false;
        }
    }

    if (instance->job_stage == NX_JS_STOP_HOOK ||
        instance->job_stage == NX_JS_ONESHOT_STOP) {
        if (instance->hook_active) {
            nx_status hook = NX_STATUS_OK;
            bool pending_failure = false;
            if (!nx_driver_hook_poll(instance, &hook, &pending_failure)) {
                /* A hook whose reap cannot be confirmed is a stop failure, not a
                 * reason to wait forever: report it and keep the handle owned so
                 * cleanup can finish the remainder. */
                if (pending_failure &&
                    nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms +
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
        if (nx_driver_step(instance, NX_PHASE_SEND_TERM) != NX_STATUS_OK) {
            return nx_stop_fail(instance, NX_ERR_ILLEGAL_TRANSITION);
        }
        const int signal_number = instance->stop_params.kill_signal > 0
                                      ? instance->stop_params.kill_signal
                                      : SIGTERM;
        nx_stop_signal(instance, signal_number);
        const uint32_t timeout = nx_phase_timeout_ms(
            NX_PHASE_WAIT_EXIT,
            instance->stop_params.stop_timeout_ms > 0
                ? (uint32_t)instance->stop_params.stop_timeout_ms
                : 0u);
        instance->job_deadline_ms = (uint64_t)nx_driver_now_ms() + (uint64_t)timeout;
        instance->job_stage = NX_JS_STOP_WAIT;
    }

    if (instance->job_stage == NX_JS_STOP_WAIT) {
        if (instance->operation.phase == NX_PHASE_SEND_TERM &&
            nx_driver_step(instance, NX_PHASE_WAIT_EXIT) != NX_STATUS_OK) {
            return nx_stop_fail(instance, NX_ERR_ILLEGAL_TRANSITION);
        }
        /* mixed: once the main pid is gone there is nothing left to wait for
         * gracefully — remaining group members must be killed now. */
        const bool escalate_now = instance->stop_params.kill_mode == NX_KILL_MIXED &&
                                  !instance->has_process && instance->pgid > 0;
        if (!nx_stop_gone(instance) && !escalate_now &&
            nx_driver_now_ms() < (int64_t)instance->job_deadline_ms) {
            return false;
        }
        instance->job_stage = NX_JS_STOP_KILL;
    }

    if (instance->job_stage == NX_JS_STOP_KILL) {
        if (nx_driver_step(instance, NX_PHASE_SEND_KILL) != NX_STATUS_OK) {
            return nx_stop_fail(instance, NX_ERR_ILLEGAL_TRANSITION);
        }
        if (nx_stop_kill(instance)) {
            instance->job_deadline_ms = (uint64_t)nx_driver_now_ms() + nx_phase_timeout_ms(NX_PHASE_REAP, 0u);
        }
        if (nx_driver_step(instance, NX_PHASE_REAP) != NX_STATUS_OK) {
            return nx_stop_fail(instance, NX_ERR_ILLEGAL_TRANSITION);
        }
        instance->job_stage = NX_JS_STOP_REAP;
    }

    if (instance->job_stage == NX_JS_STOP_REAP) {
        if (nx_stop_gone(instance)) {
            if (instance->stop_params.exec_stop_post != nullptr &&
                nx_driver_hook_begin(instance, instance->stop_params.exec_stop_post,
                              instance->stop_params.stop_timeout_ms, NX_JS_STOP_POST) ==
                    NX_STATUS_OK) {
                return false;
            }
            return nx_stop_complete(instance);
        }
        if (nx_driver_now_ms() < (int64_t)instance->job_deadline_ms) {
            return false;
        }
        return nx_stop_fail(instance, NX_ERR_TIMEOUT);
    }

    if (instance->job_stage == NX_JS_STOP_POST) {
        nx_status post = NX_STATUS_OK;
        bool pending_failure = false;
        if (instance->hook_active && !nx_driver_hook_poll(instance, &post, &pending_failure)) {
            if (pending_failure &&
                nx_driver_now_ms() >= (int64_t)instance->job_deadline_ms + NX_DRIVER_KILL_GRACE_MS) {
                /* ExecStopPost never decides whether the stop succeeded. If its
                 * reap cannot be confirmed, record the outcome and close the
                 * stop; the still-owned hook is collected by the cleanup path. */
                fprintf(stderr,
                        "nx-manager: ExecStopPost did not settle (%d); stop result unchanged\n",
                        (int)post);
                (void)fflush(stderr);
                instance->job_code = (int32_t)(post != NX_STATUS_OK ? post : NX_ERR_TIMEOUT);
                return nx_stop_complete(instance);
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
    if (reap_status != NX_STATUS_OK && reap_status != NX_ERR_NO_SUCH_PROCESS &&
        reap_status != NX_ERR_STALE_INSTANCE) {
        return false;
    }
    if ((reap_status == NX_ERR_NO_SUCH_PROCESS || reap_status == NX_ERR_STALE_INSTANCE) &&
        nx_runtime_is_alive(&instance->process)) {
        return false;
    }
    if (reap_status == NX_ERR_NO_SUCH_PROCESS || reap_status == NX_ERR_STALE_INSTANCE) {
        /* A stale identity means the PID now belongs to someone else; this
         * handle can never observe the original child again. Treat it as gone
         * instead of leaving the service stuck in a phantom RUNNING state. */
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
