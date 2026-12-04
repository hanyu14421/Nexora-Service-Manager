#include <stddef.h>

#include <nx/service.h>

static const char *const nx_state_names[NX_SERVICE_STATE_COUNT] = {
    "STOPPED", "STARTING", "RUNNING", "STOPPING", "FAILED",
};

static const char *const nx_desired_names[NX_DESIRED_COUNT] = {
    "STOPPED", "RUNNING",
};

static const char *const nx_stage_names[NX_FAILURE_STAGE_COUNT] = {
    "NONE", "START", "RUNTIME", "DEPENDENCY", "STOP_CLEANUP",
};

static const char *const nx_event_names[NX_EVENT_COUNT] = {
    "START_REQUESTED", "STOP_REQUESTED", "READY_CONFIRMED",
    "START_FAILED", "START_TIMEOUT", "DEPENDENCY_FAILED",
    "RUNTIME_EXIT", "STOP_COMPLETED", "CLEANUP_FAILED",
    "CLEANUP_COMPLETED", "RETRY_REQUESTED", "RESET_REQUESTED", "CLEAN_EXIT",
};

static const char *const nx_status_names[] = {
    "OK",
    "INVALID_ARGUMENT",
    "ILLEGAL_TRANSITION",
    "CLEANUP_PENDING",
    "ILLEGAL_PHASE",
    "STALE_GENERATION",
    "STALE_INSTANCE",
    "NO_SUCH_PROCESS",
    "SPAWN_FAILED",
    "EXEC_FAILED",
    "SIGNAL_FAILED",
    "REAP_FAILED",
    "TIMEOUT",
    "UNSUPPORTED",
};

static const size_t nx_status_name_count =
    sizeof(nx_status_names) / sizeof(nx_status_names[0]);

static_assert(sizeof(nx_state_names) / sizeof(nx_state_names[0]) == NX_SERVICE_STATE_COUNT);
static_assert(sizeof(nx_desired_names) / sizeof(nx_desired_names[0]) == NX_DESIRED_COUNT);
static_assert(sizeof(nx_stage_names) / sizeof(nx_stage_names[0]) == NX_FAILURE_STAGE_COUNT);
static_assert(sizeof(nx_event_names) / sizeof(nx_event_names[0]) == NX_EVENT_COUNT);

const char *nx_service_state_name(nx_service_state state)
{
    if ((unsigned)state >= NX_SERVICE_STATE_COUNT) {
        return "<invalid>";
    }
    return nx_state_names[state];
}

const char *nx_service_desired_name(nx_desired_state state)
{
    if ((unsigned)state >= NX_DESIRED_COUNT) {
        return "<invalid>";
    }
    return nx_desired_names[state];
}

const char *nx_service_failure_stage_name(nx_failure_stage stage)
{
    if ((unsigned)stage >= NX_FAILURE_STAGE_COUNT) {
        return "<invalid>";
    }
    return nx_stage_names[stage];
}

const char *nx_service_event_name(nx_service_event event)
{
    if ((unsigned)event >= NX_EVENT_COUNT) {
        return "<invalid>";
    }
    return nx_event_names[event];
}

const char *nx_service_status_name(nx_status status)
{
    if ((unsigned)status >= nx_status_name_count) {
        return "<invalid>";
    }
    return nx_status_names[status];
}
