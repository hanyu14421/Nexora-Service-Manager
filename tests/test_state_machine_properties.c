#include <stdint.h>
#include <string.h>

#include <nx/service.h>

#include "test_util.h"

static uint64_t next_random(uint64_t *state)
{
    uint64_t value = *state;
    value ^= value << 13;
    value ^= value >> 7;
    value ^= value << 17;
    *state = value;
    return value;
}

static void test_generated_event_sequences_preserve_contracts(void)
{
    enum { SEEDS = 64, STEPS_PER_SEED = 8192 };
    for (uint64_t seed = 1; seed <= (uint64_t)SEEDS; ++seed) {
        uint64_t random = UINT64_C(0x9e3779b97f4a7c15) ^ seed;
        nx_service service;
        nx_service_init(&service);

        for (unsigned step = 0; step < (unsigned)STEPS_PER_SEED; ++step) {
            const uint64_t bits = next_random(&random);
            const nx_service_event event =
                (nx_service_event)(bits % (uint64_t)(NX_EVENT_COUNT + 4));
            const int32_t error_code = (int32_t)(((bits >> 32) % (uint64_t)INT32_MAX) + 1u);
            const nx_service before = service;
            nx_service probe = before;
            nx_service replay = before;

            const nx_status checked = nx_service_transition_check(&probe, event);
            NX_CHECK(memcmp(&probe, &before, sizeof before) == 0);

            const nx_status applied = nx_service_apply(&service, event, error_code);
            const nx_status replayed = nx_service_apply(&replay, event, error_code);
            NX_CHECK(applied == checked);
            NX_CHECK(replayed == applied);
            NX_CHECK(memcmp(&replay, &service, sizeof service) == 0);

            if (applied == NX_STATUS_OK) {
                NX_CHECK(nx_service_invariant_holds(&service));
                NX_CHECK(service.transition_count == before.transition_count + 1);
            } else {
                NX_CHECK(memcmp(&service, &before, sizeof service) == 0);
            }
        }
    }
}

static void test_invalid_initial_state_is_rejected_atomically(void)
{
    nx_service service;
    nx_service_init(&service);
    service.current = (nx_service_state)NX_SERVICE_STATE_COUNT;
    const nx_service before = service;

    NX_CHECK(nx_service_transition_check(&service, NX_EVENT_START_REQUESTED) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(memcmp(&service, &before, sizeof service) == 0);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_START_REQUESTED, 1) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(memcmp(&service, &before, sizeof service) == 0);
}

int main(void)
{
    NX_CHECK(nx_service_transition_table_valid());
    test_generated_event_sequences_preserve_contracts();
    test_invalid_initial_state_is_rejected_atomically();
    return nx_test_result();
}
