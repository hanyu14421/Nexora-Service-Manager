#include <stddef.h>
#include <string.h>

#include <nx/service.h>

void nx_service_init(nx_service *svc)
{
    if (svc == nullptr) {
        return;
    }
    memset(svc, 0, sizeof(*svc));
    svc->current = NX_SERVICE_STOPPED;
    svc->desired = NX_DESIRED_STOPPED;
    svc->failure_stage = NX_FAILURE_NONE;
    svc->failure_code = 0;
    svc->cleanup_pending = false;
    svc->restart_after_stop = false;
    svc->start_after_cleanup = false;
    svc->transition_count = 0;
}

bool nx_service_invariant_holds(const nx_service *svc)
{
    if (svc == nullptr) {
        return false;
    }
    if ((unsigned)svc->current >= NX_SERVICE_STATE_COUNT) {
        return false;
    }
    if ((unsigned)svc->desired >= NX_DESIRED_COUNT) {
        return false;
    }
    if ((unsigned)svc->failure_stage >= NX_FAILURE_STAGE_COUNT) {
        return false;
    }

    if (svc->current == NX_SERVICE_FAILED) {
        if (svc->failure_stage == NX_FAILURE_NONE) {
            return false;
        }
    } else if (svc->failure_stage != NX_FAILURE_NONE) {
        return false;
    }

    /* A failure record is a pair: no stage means no stale code from an older
     * failure generation. */
    if (svc->failure_stage == NX_FAILURE_NONE && svc->failure_code != 0) {
        return false;
    }

    if (svc->start_after_cleanup && svc->restart_after_stop) {
        return false;
    }

    if ((svc->current == NX_SERVICE_STARTING || svc->current == NX_SERVICE_RUNNING) &&
        svc->desired != NX_DESIRED_RUNNING) {
        return false;
    }

    if (svc->current != NX_SERVICE_FAILED && svc->cleanup_pending) {
        return false;
    }

    if (svc->start_after_cleanup &&
        (svc->current != NX_SERVICE_FAILED || svc->desired != NX_DESIRED_RUNNING)) {
        return false;
    }

    if (svc->restart_after_stop &&
        (svc->current != NX_SERVICE_STOPPING || svc->desired != NX_DESIRED_RUNNING)) {
        return false;
    }

    /* desired=RUNNING while STOPPING can only mean a START/RESTART was queued
     * behind the in-flight stop. Without that explicit intent the pair would
     * describe a start that no transition is allowed to produce. */
    if (svc->current == NX_SERVICE_STOPPING &&
        svc->desired == NX_DESIRED_RUNNING && !svc->restart_after_stop) {
        return false;
    }

    return true;
}
