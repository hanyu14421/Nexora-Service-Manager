#include <stddef.h>
#include <string.h>

#include <nx/activation.h>

#define NX_ARRAY_LEN(a) ((size_t)(sizeof(a) / sizeof((a)[0])))

static const nx_activation_policy policies[NX_ACTIVATION_SOURCE_COUNT] = {
    /* Manual retriggers collapse onto the pending unit request. */
    [NX_ACTIVATION_MANUAL] = {true, false, false, false, 2},
    /* A dependency activation is keyed by the requesting parent generation. */
    [NX_ACTIVATION_DEPENDENCY] = {true, true, false, false, 0},
    /* Each socket trigger keeps its own identity; one unit may have several. */
    [NX_ACTIVATION_SOCKET] = {true, true, false, false, 1},
    /* Timer slots are deadline-gated and coalesced by timer identity. */
    [NX_ACTIVATION_TIMER] = {true, true, true, true, 3},
};

const nx_activation_policy *nx_activation_policy_for(nx_activation_source source)
{
    if ((unsigned)source >= NX_ACTIVATION_SOURCE_COUNT) {
        return NULL;
    }
    return &policies[source];
}

const char *nx_activation_source_name(nx_activation_source source)
{
    static const char *const names[] = {"manual", "dependency", "socket", "timer"};
    if ((unsigned)source >= NX_ARRAY_LEN(names)) {
        return "<invalid>";
    }
    return names[source];
}

bool nx_activation_request_valid(const nx_activation_request *request)
{
    if (request == NULL || (unsigned)request->source >= NX_ACTIVATION_SOURCE_COUNT) {
        return false;
    }
    if (request->unit[0] == '\0' || request->unit[NX_ACTIVATION_UNIT_MAX - 1] != '\0') {
        return false;
    }
    const nx_activation_policy *policy = nx_activation_policy_for(request->source);
    if (request->repeat_ms != 0 && !policy->repeatable) {
        return false;
    }
    return true;
}

void nx_activation_scheduler_init(nx_activation_scheduler *scheduler)
{
    if (scheduler == NULL) {
        return;
    }
    memset(scheduler, 0, sizeof *scheduler);
}

size_t nx_activation_pending(const nx_activation_scheduler *scheduler)
{
    return scheduler != NULL ? scheduler->pending : 0;
}

bool nx_activation_scheduler_valid(const nx_activation_scheduler *scheduler)
{
    if (scheduler == NULL) {
        return false;
    }
    size_t occupied = 0;
    for (size_t i = 0; i < NX_ACTIVATION_CAP; ++i) {
        if (!scheduler->slots[i].occupied) {
            continue;
        }
        occupied++;
        if (!nx_activation_request_valid(&scheduler->slots[i].request) ||
            scheduler->slots[i].token == 0) {
            return false;
        }
    }
    return occupied == scheduler->pending;
}

static bool nx_activation_matches(const nx_activation_request *slot,
                                  const nx_activation_request *request,
                                  const nx_activation_policy *policy)
{
    if (slot->source != request->source) {
        return false;
    }
    if (policy->coalesce_unit && strcmp(slot->unit, request->unit) != 0) {
        return false;
    }
    if (policy->coalesce_trigger && slot->trigger_id != request->trigger_id) {
        return false;
    }
    return true;
}

static bool nx_activation_merge(nx_activation_request *slot, const nx_activation_request *request,
                                const nx_activation_policy *policy)
{
    if (policy->deadline_gated) {
        /* An earlier timer keeps its deadline; a later one does not delay it. */
        if (request->deadline_ms < slot->deadline_ms) {
            slot->deadline_ms = request->deadline_ms;
        }
        if (request->repeat_ms != 0) {
            slot->repeat_ms = request->repeat_ms;
        }
    } else {
        *slot = *request;
    }
    return true;
}

nx_activation_decision nx_activation_submit(nx_activation_scheduler *scheduler,
                                            const nx_activation_request *request,
                                            uint64_t *out_token)
{
    if (scheduler == NULL || !nx_activation_request_valid(request)) {
        return NX_ACTIVATION_INVALID;
    }
    const nx_activation_policy *policy = nx_activation_policy_for(request->source);
    for (size_t i = 0; i < NX_ACTIVATION_CAP; ++i) {
        nx_activation_slot *slot = &scheduler->slots[i];
        if (slot->occupied && nx_activation_matches(&slot->request, request, policy)) {
            (void)nx_activation_merge(&slot->request, request, policy);
            if (out_token != NULL) {
                *out_token = slot->token;
            }
            return NX_ACTIVATION_COALESCED;
        }
    }
    size_t free_index = NX_ACTIVATION_CAP;
    for (size_t i = 0; i < NX_ACTIVATION_CAP; ++i) {
        if (!scheduler->slots[i].occupied) {
            free_index = i;
            break;
        }
    }
    if (free_index == NX_ACTIVATION_CAP) {
        return NX_ACTIVATION_FULL;
    }
    if (scheduler->next_token == UINT64_MAX) {
        return NX_ACTIVATION_EXHAUSTED;
    }
    scheduler->next_token++;
    scheduler->next_sequence++;
    nx_activation_slot *slot = &scheduler->slots[free_index];
    slot->request = *request;
    slot->token = scheduler->next_token;
    slot->sequence = scheduler->next_sequence;
    slot->occupied = true;
    scheduler->pending++;
    if (out_token != NULL) {
        *out_token = slot->token;
    }
    return NX_ACTIVATION_READY;
}

bool nx_activation_contains(const nx_activation_scheduler *scheduler, const char *unit,
                            nx_activation_source source)
{
    if (scheduler == NULL || unit == NULL) {
        return false;
    }
    for (size_t i = 0; i < NX_ACTIVATION_CAP; ++i) {
        const nx_activation_slot *slot = &scheduler->slots[i];
        if (slot->occupied && slot->request.source == source &&
            strcmp(slot->request.unit, unit) == 0) {
            return true;
        }
    }
    return false;
}

nx_activation_decision nx_activation_take(nx_activation_scheduler *scheduler, uint64_t now_ms,
                                          nx_activation_request *out, uint64_t *out_token)
{
    if (scheduler == NULL || out == NULL) {
        return NX_ACTIVATION_INVALID;
    }
    nx_activation_slot *best = NULL;
    const nx_activation_policy *best_policy = NULL;
    for (size_t i = 0; i < NX_ACTIVATION_CAP; ++i) {
        nx_activation_slot *slot = &scheduler->slots[i];
        if (!slot->occupied) {
            continue;
        }
        const nx_activation_policy *policy = nx_activation_policy_for(slot->request.source);
        if (policy->deadline_gated && now_ms < slot->request.deadline_ms) {
            continue;
        }
        if (best == NULL || policy->priority < best_policy->priority ||
            (policy->priority == best_policy->priority && slot->sequence < best->sequence)) {
            best = slot;
            best_policy = policy;
        }
    }
    if (best == NULL) {
        return NX_ACTIVATION_NONE;
    }
    *out = best->request;
    if (out_token != NULL) {
        *out_token = best->token;
    }
    best->occupied = false;
    memset(best, 0, sizeof *best);
    scheduler->pending--;
    return NX_ACTIVATION_READY;
}
