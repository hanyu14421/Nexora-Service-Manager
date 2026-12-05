#ifndef NX_DRIVER_INTERNAL_H
#define NX_DRIVER_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include <nx/instance.h>
#include <nx/phase_policy.h>
#include <nx/runtime.h>

#define NX_DRIVER_KILL_GRACE_MS nx_phase_timeout_ms(NX_PHASE_REAP, 0u)
#define NX_DRIVER_TERM_GRACE_MS 100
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


int64_t nx_driver_now_ms(void);
static inline nx_operation_phase nx_hook_timeout_phase(int stage)
{
    switch (stage) {
    case NX_JS_PRE_HOOK:
    case NX_JS_POST_HOOK:
        return NX_PHASE_WAIT_READY;
    case NX_JS_STOP_HOOK:
    case NX_JS_STOP_POST:
        return NX_PHASE_EXEC_STOP;
    case NX_JS_RELOAD:
        return NX_PHASE_RELOAD_EXEC;
    default:
        return NX_PHASE_EXEC_START;
    }
}

nx_status nx_driver_step(nx_service_instance *instance, nx_operation_phase phase);
nx_status nx_driver_raise(nx_service_instance *instance, nx_service_event event, int32_t code);
bool nx_driver_group_gone(const nx_service_instance *instance);
bool nx_driver_alive(const nx_service_instance *instance);
bool nx_driver_generation_current(nx_service_instance *instance, uint64_t generation);
[[nodiscard]] bool nx_driver_job_bind(nx_service_instance *instance);
bool nx_driver_job_drop_if_stale(nx_service_instance *instance);
void nx_driver_poll_main(nx_service_instance *instance);
nx_status nx_driver_hook_begin(nx_service_instance *instance, const nx_spawn_config *hook,
                              int timeout_ms, int stage);
bool nx_driver_hook_poll(nx_service_instance *instance, nx_status *result,
                         bool *pending_failure);
void nx_driver_hook_report_failure(nx_service_instance *instance, nx_status failure);
bool nx_driver_hook_failure_finished(nx_service_instance *instance);
void nx_driver_cleanup_process(nx_service_instance *instance);
nx_status nx_driver_operation_finish(nx_service_instance *instance, nx_status status,
                                     int32_t code);

#endif
