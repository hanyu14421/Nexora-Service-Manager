#include <stddef.h>
#include <string.h>

#include <nx/service.h>

void nx_service_init(nx_service *svc)
{
    if (svc == NULL) {
        return;
    }
    memset(svc, 0, sizeof(*svc));
    svc->current = NX_SERVICE_STOPPED;
    svc->desired = NX_DESIRED_STOPPED;
    svc->failure_stage = NX_FAILURE_NONE;
    svc->failure_code = 0;
    svc->cleanup_pending = false;
    svc->restart_after_stop = false;
    svc->transition_count = 0;
}

bool nx_service_invariant_holds(const nx_service *svc)
{
    if (svc == NULL) {
        return false;
    }
    if ((int)svc->current < 0 || (int)svc->current >= NX_SERVICE_STATE_COUNT) {
        return false;
    }
    if ((int)svc->desired < 0 || (int)svc->desired >= NX_DESIRED_COUNT) {
        return false;
    }
    if ((int)svc->failure_stage < 0 || (int)svc->failure_stage >= NX_FAILURE_STAGE_COUNT) {
        return false;
    }

    /* FAILED 必须保留失败阶段；其它状态不得带失败阶段。 */
    if (svc->current == NX_SERVICE_FAILED) {
        if (svc->failure_stage == NX_FAILURE_NONE) {
            return false;
        }
    } else if (svc->failure_stage != NX_FAILURE_NONE) {
        return false;
    }

    /* 活动态（STARTING/RUNNING）期望必须是 RUNNING。 */
    if ((svc->current == NX_SERVICE_STARTING || svc->current == NX_SERVICE_RUNNING) &&
        svc->desired != NX_DESIRED_RUNNING) {
        return false;
    }

    /* 非 FAILED 状态不应带残留资源标记。 */
    if (svc->current != NX_SERVICE_FAILED && svc->cleanup_pending) {
        return false;
    }

    return true;
}
