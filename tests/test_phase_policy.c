#include <stdint.h>

#include <nx/phase_policy.h>

#include "test_util.h"

int main(void)
{
    NX_CHECK(nx_phase_policy_table_valid());

    const nx_phase_policy *ready = nx_phase_policy_for(NX_PHASE_WAIT_READY);
    NX_CHECK(ready != nullptr);
    NX_CHECK(ready->default_ms == 60000);
    NX_CHECK(ready->max_ms == 60000);
    NX_CHECK(ready->configurable);
    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_WAIT_READY, 0) == 60000);
    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_WAIT_READY, 2500) == 2500);
    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_WAIT_READY, UINT32_MAX) == 60000);

    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_WAIT_EXIT, 0) == 60000);
    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_EXEC_STOP, 2000) == 2000);
    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_RELOAD_EXEC, 0) == 30000);
    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_RELOAD_EXEC, 7000) == 7000);

    /* Reap grace is intentionally fixed even when a caller supplies a value. */
    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_REAP, 0) == 500);
    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_REAP, 9999) == 500);

    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_NONE, 100) == 0);
    NX_CHECK(nx_phase_timeout_ms(NX_PHASE_START_COMPLETE, 100) == 0);
    return nx_test_result();
}
