#include <stddef.h>

#include <nx/phase_policy.h>

#define NX_ARRAY_LEN(a) ((size_t)(sizeof(a) / sizeof((a)[0])))

static const nx_phase_policy policies[] = {
    /* Start readiness gates: pre/post hooks, notify, forking PIDFile. */
    {NX_PHASE_WAIT_READY, 60000, 60000, true},
    /* Stop hooks and the ExecStopPost budget share the stop timeout. */
    {NX_PHASE_EXEC_STOP, 60000, 60000, true},
    /* Graceful exit after SIGTERM. */
    {NX_PHASE_WAIT_EXIT, 60000, 60000, true},
    /* ExecReload is a distinct operation phase, not a start phase. */
    {NX_PHASE_RELOAD_EXEC, 30000, 60000, true},
    /* Fixed kill/reap grace; callers cannot extend it through config. */
    {NX_PHASE_REAP, 500, 500, false},
};

static_assert(sizeof policies / sizeof policies[0] == 5,
              "phase policy table must stay in sync with documented phases");

const nx_phase_policy *nx_phase_policy_for(nx_operation_phase phase)
{
    for (size_t i = 0; i < NX_ARRAY_LEN(policies); ++i) {
        if (policies[i].phase == phase) {
            return &policies[i];
        }
    }
    return nullptr;
}

uint32_t nx_phase_timeout_ms(nx_operation_phase phase, uint32_t configured_ms)
{
    const nx_phase_policy *policy = nx_phase_policy_for(phase);
    if (policy == nullptr) {
        return 0;
    }
    if (!policy->configurable || configured_ms == 0) {
        return policy->default_ms;
    }
    return configured_ms > policy->max_ms ? policy->max_ms : configured_ms;
}

bool nx_phase_policy_table_valid(void)
{
    for (size_t i = 0; i < NX_ARRAY_LEN(policies); ++i) {
        const nx_phase_policy *policy = &policies[i];
        if (policy->phase == NX_PHASE_NONE || policy->phase == NX_PHASE_FAILED ||
            policy->default_ms == 0 || policy->max_ms < policy->default_ms) {
            return false;
        }
        for (size_t j = i + 1; j < NX_ARRAY_LEN(policies); ++j) {
            if (policies[j].phase == policy->phase) {
                return false;
            }
        }
    }
    return true;
}
