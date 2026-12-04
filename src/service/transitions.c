#include <stddef.h>

#include <nx/service.h>

typedef enum {
    NX_GUARD_NONE = 0,
    NX_GUARD_NO_CLEANUP_PENDING,
    NX_GUARD_CLEANUP_PENDING,
} nx_guard;

typedef struct {
    nx_service_state from;
    nx_service_event event;
    nx_service_state to;
    nx_guard guard;
} nx_rule;

static const nx_rule nx_rules[] = {

    {NX_SERVICE_STOPPED, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_GUARD_NONE},
    /* A stop on an already-stopped unit must still clear desired, so a unit
     * that exited cleanly under Restart=always is not pulled up again. */
    {NX_SERVICE_STOPPED, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPED, NX_GUARD_NONE},
    {NX_SERVICE_STARTING, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_GUARD_NONE},
    {NX_SERVICE_STARTING, NX_EVENT_READY_CONFIRMED, NX_SERVICE_RUNNING, NX_GUARD_NONE},
    {NX_SERVICE_STARTING, NX_EVENT_START_FAILED, NX_SERVICE_FAILED, NX_GUARD_NONE},
    {NX_SERVICE_STARTING, NX_EVENT_START_TIMEOUT, NX_SERVICE_FAILED, NX_GUARD_NONE},
    {NX_SERVICE_STARTING, NX_EVENT_DEPENDENCY_FAILED, NX_SERVICE_FAILED, NX_GUARD_NONE},

    {NX_SERVICE_STARTING, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING, NX_GUARD_NONE},

    {NX_SERVICE_RUNNING, NX_EVENT_START_REQUESTED, NX_SERVICE_RUNNING, NX_GUARD_NONE},
    {NX_SERVICE_RUNNING, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING, NX_GUARD_NONE},
    {NX_SERVICE_RUNNING, NX_EVENT_RUNTIME_EXIT, NX_SERVICE_FAILED, NX_GUARD_NONE},
    {NX_SERVICE_RUNNING, NX_EVENT_CLEAN_EXIT, NX_SERVICE_STOPPED, NX_GUARD_NONE},

    {NX_SERVICE_STOPPING, NX_EVENT_START_REQUESTED, NX_SERVICE_STOPPING, NX_GUARD_NONE},
    {NX_SERVICE_STOPPING, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING, NX_GUARD_NONE},
    {NX_SERVICE_STOPPING, NX_EVENT_STOP_COMPLETED, NX_SERVICE_STOPPED, NX_GUARD_NONE},
    {NX_SERVICE_STOPPING, NX_EVENT_CLEANUP_FAILED, NX_SERVICE_FAILED, NX_GUARD_NONE},

    {NX_SERVICE_FAILED, NX_EVENT_CLEANUP_COMPLETED, NX_SERVICE_FAILED, NX_GUARD_NONE},
    {NX_SERVICE_FAILED, NX_EVENT_START_REQUESTED, NX_SERVICE_FAILED, NX_GUARD_CLEANUP_PENDING},
    {NX_SERVICE_FAILED, NX_EVENT_STOP_REQUESTED, NX_SERVICE_FAILED, NX_GUARD_NONE},
    {NX_SERVICE_FAILED, NX_EVENT_RETRY_REQUESTED, NX_SERVICE_STARTING, NX_GUARD_NO_CLEANUP_PENDING},
    {NX_SERVICE_FAILED, NX_EVENT_RESET_REQUESTED, NX_SERVICE_STOPPED, NX_GUARD_NO_CLEANUP_PENDING},
};

static_assert(sizeof(nx_rules) / sizeof(nx_rules[0]) == 21,
              "transition table locked to docs/semantics.md");

static bool nx_guard_holds(nx_guard guard, const nx_service *svc)
{
    switch (guard) {
    case NX_GUARD_NO_CLEANUP_PENDING:
        return !svc->cleanup_pending;
    case NX_GUARD_CLEANUP_PENDING:
        return svc->cleanup_pending;
    case NX_GUARD_NONE:
    default:
        return true;
    }
}

static const nx_rule *nx_find_rule(nx_service_state from, nx_service_event event,
                                   const nx_service *svc, bool *cleanup_guard_blocked)
{
    *cleanup_guard_blocked = false;
    for (size_t i = 0; i < sizeof(nx_rules) / sizeof(nx_rules[0]); ++i) {
        if (nx_rules[i].from != from || nx_rules[i].event != event) {
            continue;
        }
        if (nx_guard_holds(nx_rules[i].guard, svc)) {
            return &nx_rules[i];
        }
        if (nx_rules[i].guard == NX_GUARD_NO_CLEANUP_PENDING) {
            *cleanup_guard_blocked = true;
        }
    }
    return nullptr;
}

static nx_failure_stage nx_failure_stage_for(nx_service_event event)
{
    switch (event) {
    case NX_EVENT_START_FAILED:
    case NX_EVENT_START_TIMEOUT:
        return NX_FAILURE_START;
    case NX_EVENT_DEPENDENCY_FAILED:
        return NX_FAILURE_DEPENDENCY;
    case NX_EVENT_RUNTIME_EXIT:
        return NX_FAILURE_RUNTIME;
    case NX_EVENT_CLEANUP_FAILED:
        return NX_FAILURE_STOP_CLEANUP;
    default:
        return NX_FAILURE_NONE;
    }
}

static bool nx_event_is_failure(nx_service_event event)
{
    return nx_failure_stage_for(event) != NX_FAILURE_NONE;
}

static void nx_apply_side_effects(nx_service *svc, const nx_rule *rule,
                                  nx_service_event event, int32_t error_code)
{
    if (event == NX_EVENT_START_REQUESTED) {
        svc->desired = NX_DESIRED_RUNNING;
        if (rule->from == NX_SERVICE_STOPPING) {
            svc->restart_after_stop = true;
        }
        if (rule->from == NX_SERVICE_FAILED) {
            svc->start_after_cleanup = true;
        }
    }

    if (event == NX_EVENT_STOP_REQUESTED) {
        svc->desired = NX_DESIRED_STOPPED;
        svc->restart_after_stop = false;
        svc->start_after_cleanup = false;
    }

    if (event == NX_EVENT_STOP_COMPLETED) {
        svc->cleanup_pending = false;
        svc->failure_stage = NX_FAILURE_NONE;
        svc->failure_code = 0;
        svc->restart_after_stop = false;
        svc->start_after_cleanup = false;
    }

    if (event == NX_EVENT_CLEANUP_COMPLETED) {
        svc->cleanup_pending = false;
    }

    if (event == NX_EVENT_RETRY_REQUESTED) {
        svc->desired = NX_DESIRED_RUNNING;
        svc->failure_stage = NX_FAILURE_NONE;
        svc->failure_code = 0;
        svc->restart_after_stop = false;
        svc->start_after_cleanup = false;
    }

    if (event == NX_EVENT_RESET_REQUESTED) {
        svc->desired = NX_DESIRED_STOPPED;
        svc->failure_stage = NX_FAILURE_NONE;
        svc->failure_code = 0;
        svc->restart_after_stop = false;
        svc->start_after_cleanup = false;
    }

    if (nx_event_is_failure(event)) {
        svc->failure_stage = nx_failure_stage_for(event);
        svc->failure_code = error_code;
        /* A failed stop cannot honour a restart queued while the stop was in
         * flight; leaving the flag set would describe a transition that will
         * never happen and violate the state invariant. */
        svc->restart_after_stop = false;
        svc->start_after_cleanup = false;
        svc->cleanup_pending = true;
    }
}

static nx_status nx_select_rule(const nx_service *svc, nx_service_event event,
                                const nx_rule **out_rule)
{
    *out_rule = nullptr;
    if (svc == nullptr || (unsigned)event >= NX_EVENT_COUNT) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if ((unsigned)svc->current >= NX_SERVICE_STATE_COUNT) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!nx_service_invariant_holds(svc)) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (svc->transition_count == UINT64_MAX) {
        /* Do not wrap the audit counter and make old transitions look new. */
        return NX_ERR_ILLEGAL_TRANSITION;
    }

    bool cleanup_guard_blocked = false;
    const nx_rule *rule =
        nx_find_rule(svc->current, event, svc, &cleanup_guard_blocked);
    if (rule == nullptr) {
        return cleanup_guard_blocked ? NX_ERR_CLEANUP_PENDING : NX_ERR_ILLEGAL_TRANSITION;
    }
    if ((unsigned)rule->to >= NX_SERVICE_STATE_COUNT) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (nx_event_is_failure(event) && rule->to != NX_SERVICE_FAILED) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *out_rule = rule;
    return NX_STATUS_OK;
}

nx_status nx_service_transition_check(const nx_service *svc, nx_service_event event)
{
    const nx_rule *rule = nullptr;
    return nx_select_rule(svc, event, &rule);
}

nx_status nx_service_apply(nx_service *svc, nx_service_event event, int32_t error_code)
{
    const nx_rule *rule = nullptr;
    const nx_status checked = nx_select_rule(svc, event, &rule);
    if (checked != NX_STATUS_OK) {
        return checked;
    }

    /* Apply to a candidate and publish only after the postcondition holds.
     * Callers use the state and intent flags as a fence, so a half-applied
     * failure side effect would be worse than a rejected request. */
    nx_service next = *svc;
    next.current = rule->to;
    nx_apply_side_effects(&next, rule, event, error_code);
    next.transition_count = svc->transition_count + 1;
    if (!nx_service_invariant_holds(&next)) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *svc = next;
    return NX_STATUS_OK;
}
