#ifndef NX_PHASE_POLICY_H
#define NX_PHASE_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#include <nx/operation.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One row in the compiled phase-timeout policy table. A zero configured value
 * means "use the policy default"; a non-configurable row always uses its
 * default even if a caller supplies something else. */
typedef struct {
    nx_operation_phase phase;
    uint32_t default_ms;
    uint32_t max_ms;
    bool configurable;
} nx_phase_policy;

const nx_phase_policy *nx_phase_policy_for(nx_operation_phase phase);

/* Resolve a configured timeout against the table. Returns 0 for phases that
 * have no timeout policy, or when the phase is unknown. Configured values
 * above max_ms are clamped to max_ms so callers cannot create an unbounded
 * phase wait. */
uint32_t nx_phase_timeout_ms(nx_operation_phase phase, uint32_t configured_ms);

/* Structural check used by Manager startup self-check and tests. */
bool nx_phase_policy_table_valid(void);

#ifdef __cplusplus
}
#endif

#endif
