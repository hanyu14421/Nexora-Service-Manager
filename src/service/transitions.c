#include <stddef.h>

#include <nx/service.h>

typedef enum {
    NX_GUARD_NONE = 0,
    NX_GUARD_NO_CLEANUP_PENDING,
    NX_GUARD_CLEANUP_PENDING,
} nx_guard;

/* Actions are table-owned, so a new transition must state its side effect
 * instead of relying on an event-name switch elsewhere in the file. */
typedef enum {
    NX_ACTION_NONE = 0,
    NX_ACTION_START,
    NX_ACTION_START_QUEUE_RESTART,
    NX_ACTION_START_QUEUE_CLEANUP,
    NX_ACTION_STOP,
    NX_ACTION_STOP_COMPLETED,
    NX_ACTION_CLEANUP_COMPLETED,
    NX_ACTION_RETRY,
    NX_ACTION_RESET,
    NX_ACTION_FAILURE,
    NX_ACTION_COUNT,
} nx_action;

typedef struct {
    nx_service_state from;
    nx_service_event event;
    nx_service_state to;
    nx_guard guard;
    nx_action action;
} nx_rule;

static const nx_rule nx_rules[] = {

    {NX_SERVICE_STOPPED, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING,
     NX_GUARD_NONE, NX_ACTION_START},
    /* A stop on an already-stopped unit must still clear desired, so a unit
     * that exited cleanly under Restart=always is not pulled up again. */
    {NX_SERVICE_STOPPED, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPED,
     NX_GUARD_NONE, NX_ACTION_STOP},
    {NX_SERVICE_STARTING, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING,
     NX_GUARD_NONE, NX_ACTION_START},
    {NX_SERVICE_STARTING, NX_EVENT_READY_CONFIRMED, NX_SERVICE_RUNNING,
     NX_GUARD_NONE, NX_ACTION_NONE},
    {NX_SERVICE_STARTING, NX_EVENT_START_FAILED, NX_SERVICE_FAILED,
     NX_GUARD_NONE, NX_ACTION_FAILURE},
    {NX_SERVICE_STARTING, NX_EVENT_START_TIMEOUT, NX_SERVICE_FAILED,
     NX_GUARD_NONE, NX_ACTION_FAILURE},
    {NX_SERVICE_STARTING, NX_EVENT_DEPENDENCY_FAILED, NX_SERVICE_FAILED,
     NX_GUARD_NONE, NX_ACTION_FAILURE},
    {NX_SERVICE_STARTING, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING,
     NX_GUARD_NONE, NX_ACTION_STOP},

    {NX_SERVICE_RUNNING, NX_EVENT_START_REQUESTED, NX_SERVICE_RUNNING,
     NX_GUARD_NONE, NX_ACTION_START},
    {NX_SERVICE_RUNNING, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING,
     NX_GUARD_NONE, NX_ACTION_STOP},
    {NX_SERVICE_RUNNING, NX_EVENT_RUNTIME_EXIT, NX_SERVICE_FAILED,
     NX_GUARD_NONE, NX_ACTION_FAILURE},
    {NX_SERVICE_RUNNING, NX_EVENT_CLEAN_EXIT, NX_SERVICE_STOPPED,
     NX_GUARD_NONE, NX_ACTION_NONE},

    {NX_SERVICE_STOPPING, NX_EVENT_START_REQUESTED, NX_SERVICE_STOPPING,
     NX_GUARD_NONE, NX_ACTION_START_QUEUE_RESTART},
    {NX_SERVICE_STOPPING, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING,
     NX_GUARD_NONE, NX_ACTION_STOP},
    {NX_SERVICE_STOPPING, NX_EVENT_STOP_COMPLETED, NX_SERVICE_STOPPED,
     NX_GUARD_NONE, NX_ACTION_STOP_COMPLETED},
    {NX_SERVICE_STOPPING, NX_EVENT_CLEANUP_FAILED, NX_SERVICE_FAILED,
     NX_GUARD_NONE, NX_ACTION_FAILURE},

    {NX_SERVICE_FAILED, NX_EVENT_CLEANUP_COMPLETED, NX_SERVICE_FAILED,
     NX_GUARD_NONE, NX_ACTION_CLEANUP_COMPLETED},
    {NX_SERVICE_FAILED, NX_EVENT_START_REQUESTED, NX_SERVICE_FAILED,
     NX_GUARD_CLEANUP_PENDING, NX_ACTION_START_QUEUE_CLEANUP},
    {NX_SERVICE_FAILED, NX_EVENT_STOP_REQUESTED, NX_SERVICE_FAILED,
     NX_GUARD_NONE, NX_ACTION_STOP},
    {NX_SERVICE_FAILED, NX_EVENT_RETRY_REQUESTED, NX_SERVICE_STARTING,
     NX_GUARD_NO_CLEANUP_PENDING, NX_ACTION_RETRY},
    {NX_SERVICE_FAILED, NX_EVENT_RESET_REQUESTED, NX_SERVICE_STOPPED,
     NX_GUARD_NO_CLEANUP_PENDING, NX_ACTION_RESET},
};

static_assert(sizeof(nx_rules) / sizeof(nx_rules[0]) == 21,
              "transition table locked to docs/semantics.md");

static bool nx_event_is_failure(nx_service_event event);

static bool nx_action_matches_rule(const nx_rule *rule)
{
    switch (rule->action) {
    case NX_ACTION_START:
        return rule->event == NX_EVENT_START_REQUESTED &&
               rule->to != NX_SERVICE_STOPPING && rule->to != NX_SERVICE_FAILED;
    case NX_ACTION_START_QUEUE_RESTART:
        return rule->from == NX_SERVICE_STOPPING &&
               rule->event == NX_EVENT_START_REQUESTED &&
               rule->to == NX_SERVICE_STOPPING;
    case NX_ACTION_START_QUEUE_CLEANUP:
        return rule->from == NX_SERVICE_FAILED &&
               rule->event == NX_EVENT_START_REQUESTED &&
               rule->to == NX_SERVICE_FAILED;
    case NX_ACTION_STOP:
        return rule->event == NX_EVENT_STOP_REQUESTED;
    case NX_ACTION_STOP_COMPLETED:
        return rule->from == NX_SERVICE_STOPPING &&
               rule->event == NX_EVENT_STOP_COMPLETED &&
               rule->to == NX_SERVICE_STOPPED;
    case NX_ACTION_CLEANUP_COMPLETED:
        return rule->from == NX_SERVICE_FAILED &&
               rule->event == NX_EVENT_CLEANUP_COMPLETED &&
               rule->to == NX_SERVICE_FAILED;
    case NX_ACTION_RETRY:
        return rule->from == NX_SERVICE_FAILED &&
               rule->event == NX_EVENT_RETRY_REQUESTED &&
               rule->to == NX_SERVICE_STARTING;
    case NX_ACTION_RESET:
        return rule->from == NX_SERVICE_FAILED &&
               rule->event == NX_EVENT_RESET_REQUESTED &&
               rule->to == NX_SERVICE_STOPPED;
    case NX_ACTION_FAILURE:
        return nx_event_is_failure(rule->event) && rule->to == NX_SERVICE_FAILED;
    case NX_ACTION_NONE:
        return rule->event == NX_EVENT_READY_CONFIRMED ||
               rule->event == NX_EVENT_CLEAN_EXIT;
    case NX_ACTION_COUNT:
    default:
        return false;
    }
}

static bool nx_guard_matches_rule(const nx_rule *rule)
{
    switch (rule->guard) {
    case NX_GUARD_CLEANUP_PENDING:
        return rule->from == NX_SERVICE_FAILED &&
               rule->event == NX_EVENT_START_REQUESTED;
    case NX_GUARD_NO_CLEANUP_PENDING:
        return rule->from == NX_SERVICE_FAILED &&
               (rule->event == NX_EVENT_RETRY_REQUESTED ||
                rule->event == NX_EVENT_RESET_REQUESTED);
    case NX_GUARD_NONE:
    default:
        return true;
    }
}

bool nx_service_transition_table_valid(void)
{
    bool seen[NX_SERVICE_STATE_COUNT][NX_EVENT_COUNT] = {{false}};
    for (size_t i = 0; i < sizeof(nx_rules) / sizeof(nx_rules[0]); ++i) {
        const nx_rule *rule = &nx_rules[i];
        if ((unsigned)rule->from >= NX_SERVICE_STATE_COUNT ||
            (unsigned)rule->event >= NX_EVENT_COUNT ||
            (unsigned)rule->to >= NX_SERVICE_STATE_COUNT ||
            (unsigned)rule->action >= NX_ACTION_COUNT ||
            (unsigned)rule->guard > NX_GUARD_CLEANUP_PENDING) {
            return false;
        }
        if (seen[rule->from][rule->event]) {
            return false;
        }
        seen[rule->from][rule->event] = true;
        if (!nx_action_matches_rule(rule) || !nx_guard_matches_rule(rule)) {
            return false;
        }
        if (nx_event_is_failure(rule->event) !=
            (rule->action == NX_ACTION_FAILURE)) {
            return false;
        }
    }
    return true;
}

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

static void nx_apply_action(nx_service *svc, nx_action action,
                            nx_service_event event, int32_t error_code)
{
    switch (action) {
    case NX_ACTION_START:
        svc->desired = NX_DESIRED_RUNNING;
        break;
    case NX_ACTION_START_QUEUE_RESTART:
        svc->desired = NX_DESIRED_RUNNING;
        svc->restart_after_stop = true;
        break;
    case NX_ACTION_START_QUEUE_CLEANUP:
        svc->desired = NX_DESIRED_RUNNING;
        svc->start_after_cleanup = true;
        break;
    case NX_ACTION_STOP:
        svc->desired = NX_DESIRED_STOPPED;
        svc->restart_after_stop = false;
        svc->start_after_cleanup = false;
        break;
    case NX_ACTION_STOP_COMPLETED:
        svc->cleanup_pending = false;
        svc->failure_stage = NX_FAILURE_NONE;
        svc->failure_code = 0;
        svc->restart_after_stop = false;
        svc->start_after_cleanup = false;
        break;
    case NX_ACTION_CLEANUP_COMPLETED:
        svc->cleanup_pending = false;
        break;
    case NX_ACTION_RETRY:
        svc->desired = NX_DESIRED_RUNNING;
        svc->failure_stage = NX_FAILURE_NONE;
        svc->failure_code = 0;
        svc->restart_after_stop = false;
        svc->start_after_cleanup = false;
        break;
    case NX_ACTION_RESET:
        svc->desired = NX_DESIRED_STOPPED;
        svc->failure_stage = NX_FAILURE_NONE;
        svc->failure_code = 0;
        svc->restart_after_stop = false;
        svc->start_after_cleanup = false;
        break;
    case NX_ACTION_FAILURE:
        svc->failure_stage = nx_failure_stage_for(event);
        svc->failure_code = error_code;
        /* A failed stop cannot honour a restart queued while the stop was in
         * flight; leaving the flag set would describe a transition that will
         * never happen and violate the state invariant. */
        svc->restart_after_stop = false;
        svc->start_after_cleanup = false;
        svc->cleanup_pending = true;
        break;
    case NX_ACTION_NONE:
    default:
        break;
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
    if ((rule->action == NX_ACTION_FAILURE) != nx_event_is_failure(event)) {
        /* The table must not record failure side effects on a non-failure event
         * or hide them on a failure event. */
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
    nx_apply_action(&next, rule->action, event, error_code);
    next.transition_count = svc->transition_count + 1;
    if (!nx_service_invariant_holds(&next)) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *svc = next;
    return NX_STATUS_OK;
}
