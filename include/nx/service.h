#ifndef NX_SERVICE_H
#define NX_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_SERVICE_STOPPED = 0,
    NX_SERVICE_STARTING,
    NX_SERVICE_RUNNING,
    NX_SERVICE_STOPPING,
    NX_SERVICE_FAILED,
    NX_SERVICE_STATE_COUNT
} nx_service_state;

typedef enum {
    NX_DESIRED_STOPPED = 0,
    NX_DESIRED_RUNNING,
    NX_DESIRED_COUNT
} nx_desired_state;

typedef enum {
    NX_FAILURE_NONE = 0,
    NX_FAILURE_START,
    NX_FAILURE_RUNTIME,
    NX_FAILURE_DEPENDENCY,
    NX_FAILURE_STOP_CLEANUP,
    NX_FAILURE_STAGE_COUNT
} nx_failure_stage;

typedef enum {
    NX_EVENT_START_REQUESTED = 0,
    NX_EVENT_STOP_REQUESTED,
    NX_EVENT_READY_CONFIRMED,
    NX_EVENT_START_FAILED,
    NX_EVENT_START_TIMEOUT,
    NX_EVENT_DEPENDENCY_FAILED,
    NX_EVENT_RUNTIME_EXIT,
    NX_EVENT_STOP_COMPLETED,
    NX_EVENT_CLEANUP_FAILED,
    NX_EVENT_CLEANUP_COMPLETED,
    NX_EVENT_RETRY_REQUESTED,
    NX_EVENT_RESET_REQUESTED,
    NX_EVENT_CLEAN_EXIT,
    NX_EVENT_COUNT
} nx_service_event;

typedef enum {
    NX_STATUS_OK = 0,
    NX_ERR_INVALID_ARGUMENT,
    NX_ERR_ILLEGAL_TRANSITION,
    NX_ERR_CLEANUP_PENDING,
    NX_ERR_ILLEGAL_PHASE,
    NX_ERR_STALE_GENERATION,
    NX_ERR_STALE_INSTANCE,
    NX_ERR_NO_SUCH_PROCESS,
    NX_ERR_SPAWN_FAILED,
    NX_ERR_EXEC_FAILED,
    NX_ERR_SIGNAL_FAILED,
    NX_ERR_REAP_FAILED,
    NX_ERR_TIMEOUT,
    NX_ERR_UNSUPPORTED
} nx_status;

typedef struct {
    nx_service_state current;
    nx_desired_state desired;
    nx_failure_stage failure_stage;
    int32_t failure_code;
    bool cleanup_pending;
    bool restart_after_stop;
    /* A START request accepted while FAILED cleanup is still in flight. The
     * intent is owned by the state machine so a later STOP can cancel it and
     * inspect can report it without reading scheduler-private flags. */
    bool start_after_cleanup;
    uint64_t transition_count;
} nx_service;

void nx_service_init(nx_service *svc);

[[nodiscard]] nx_status nx_service_apply(nx_service *svc, nx_service_event event,
                                          int32_t error_code);

/* Pure transition lookup: returns the status apply would return, without
 * mutating the service. Used by preflight checks and contract tests. */
[[nodiscard]] nx_status nx_service_transition_check(const nx_service *svc,
                                                     nx_service_event event);

[[nodiscard]] bool nx_service_invariant_holds(const nx_service *svc);

/* Structural self-check of the static transition table: enum ranges, no
 * duplicate from/event pairs, and action/guard/target consistency. */
[[nodiscard]] bool nx_service_transition_table_valid(void);

const char *nx_service_state_name(nx_service_state state);
const char *nx_service_desired_name(nx_desired_state state);
const char *nx_service_failure_stage_name(nx_failure_stage stage);
const char *nx_service_event_name(nx_service_event event);
const char *nx_service_status_name(nx_status status);

#ifdef __cplusplus
}
#endif

#endif

static_assert(NX_SERVICE_STATE_COUNT == 5, "state enum locked to docs/semantics.md");
static_assert(NX_EVENT_COUNT == 13, "event enum locked to docs/semantics.md");
