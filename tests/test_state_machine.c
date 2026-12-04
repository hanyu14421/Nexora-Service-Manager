#include <string.h>

#include <nx/service.h>

#include "test_util.h"

static void expect_state(const nx_service *svc, nx_service_state state, nx_desired_state desired)
{
    if (svc->current != state || svc->desired != desired) {
        (void)fprintf(stderr, "state mismatch: current=%s desired=%s, wanted=%s/%s\n",
                      nx_service_state_name(svc->current),
                      nx_service_desired_name(svc->desired), nx_service_state_name(state),
                      nx_service_desired_name(desired));
        nx_test_failures++;
    }
    NX_CHECK(nx_service_invariant_holds(svc));
}

static void expect_ok(nx_service *svc, nx_service_event event, nx_service_state state,
                      nx_desired_state desired)
{
    const nx_status status = nx_service_apply(svc, event, 0);
    NX_CHECK(status == NX_STATUS_OK);
    expect_state(svc, state, desired);
}

static void expect_failure(nx_service *svc, nx_service_event event, nx_failure_stage stage,
                           nx_service_state state, nx_desired_state desired)
{
    const nx_status status = nx_service_apply(svc, event, 7);
    NX_CHECK(status == NX_STATUS_OK);
    expect_state(svc, state, desired);
    NX_CHECK(svc->failure_stage == stage);
    NX_CHECK(svc->failure_code == 7);
    NX_CHECK(svc->cleanup_pending);
}

static bool same_service_state(const nx_service *left, const nx_service *right);

static void test_start_path(void)
{
    nx_service svc;
    nx_service_init(&svc);
    expect_state(&svc, NX_SERVICE_STOPPED, NX_DESIRED_STOPPED);

    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_READY_CONFIRMED, NX_SERVICE_RUNNING, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_RUNNING, NX_DESIRED_RUNNING);

    expect_failure(&svc, NX_EVENT_RUNTIME_EXIT, NX_FAILURE_RUNTIME, NX_SERVICE_FAILED, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_CLEANUP_COMPLETED, NX_SERVICE_FAILED, NX_DESIRED_RUNNING);
    NX_CHECK(!svc.cleanup_pending);
    expect_ok(&svc, NX_EVENT_RETRY_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);

    expect_failure(&svc, NX_EVENT_START_FAILED, NX_FAILURE_START, NX_SERVICE_FAILED, NX_DESIRED_RUNNING);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_RETRY_REQUESTED, 0) == NX_ERR_CLEANUP_PENDING);
    expect_state(&svc, NX_SERVICE_FAILED, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_CLEANUP_COMPLETED, NX_SERVICE_FAILED, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_RESET_REQUESTED, NX_SERVICE_STOPPED, NX_DESIRED_STOPPED);
}

static void test_start_failures(void)
{
    nx_service svc;

    nx_service_init(&svc);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);
    expect_failure(&svc, NX_EVENT_START_TIMEOUT, NX_FAILURE_START, NX_SERVICE_FAILED, NX_DESIRED_RUNNING);

    nx_service_init(&svc);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);
    expect_failure(&svc, NX_EVENT_DEPENDENCY_FAILED, NX_FAILURE_DEPENDENCY, NX_SERVICE_FAILED, NX_DESIRED_RUNNING);
}

static void test_stop_path(void)
{
    nx_service svc;

    nx_service_init(&svc);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING, NX_DESIRED_STOPPED);
    expect_ok(&svc, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING, NX_DESIRED_STOPPED);
    expect_ok(&svc, NX_EVENT_STOP_COMPLETED, NX_SERVICE_STOPPED, NX_DESIRED_STOPPED);

    nx_service_init(&svc);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_READY_CONFIRMED, NX_SERVICE_RUNNING, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_CLEAN_EXIT, NX_SERVICE_STOPPED, NX_DESIRED_RUNNING);

    nx_service_init(&svc);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING, NX_DESIRED_STOPPED);
    expect_failure(&svc, NX_EVENT_CLEANUP_FAILED, NX_FAILURE_STOP_CLEANUP, NX_SERVICE_FAILED, NX_DESIRED_STOPPED);
}

static void test_stop_then_start(void)
{
    nx_service svc;
    nx_service_init(&svc);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING, NX_DESIRED_STOPPED);

    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STOPPING, NX_DESIRED_RUNNING);
    NX_CHECK(svc.restart_after_stop);
    expect_ok(&svc, NX_EVENT_STOP_COMPLETED, NX_SERVICE_STOPPED, NX_DESIRED_RUNNING);
    NX_CHECK(!svc.restart_after_stop);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);

    nx_service_init(&svc);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING, NX_DESIRED_STOPPED);
    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STOPPING, NX_DESIRED_RUNNING);
    expect_ok(&svc, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPING, NX_DESIRED_STOPPED);
    NX_CHECK(!svc.restart_after_stop);
}

static void test_illegal_events(void)
{
    nx_service svc;
    nx_service_init(&svc);
    /* STOPPED + STOP is the "cancel desired=RUNNING after a clean exit" path. */
    expect_ok(&svc, NX_EVENT_STOP_REQUESTED, NX_SERVICE_STOPPED, NX_DESIRED_STOPPED);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_READY_CONFIRMED, 0) == NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(nx_service_apply(&svc, (nx_service_event)NX_EVENT_COUNT, 0) ==
             NX_ERR_INVALID_ARGUMENT);
    expect_state(&svc, NX_SERVICE_STOPPED, NX_DESIRED_STOPPED);

    expect_ok(&svc, NX_EVENT_START_REQUESTED, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_CLEAN_EXIT, 0) == NX_ERR_ILLEGAL_TRANSITION);
    expect_state(&svc, NX_SERVICE_STARTING, NX_DESIRED_RUNNING);

    NX_CHECK(nx_service_apply(nullptr, NX_EVENT_START_REQUESTED, 0) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(!nx_service_invariant_holds(nullptr));
}

static void test_failed_invariants(void)
{
    nx_service svc;
    nx_service_init(&svc);
    svc.current = NX_SERVICE_FAILED;
    NX_CHECK(!nx_service_invariant_holds(&svc));
    svc.failure_stage = NX_FAILURE_START;
    NX_CHECK(nx_service_invariant_holds(&svc));
    svc.cleanup_pending = true;
    NX_CHECK(nx_service_invariant_holds(&svc));
    svc.current = NX_SERVICE_STOPPED;
    NX_CHECK(!nx_service_invariant_holds(&svc));

    /* restart_after_stop is only meaningful while the stop is in flight. */
    nx_service_init(&svc);
    svc.current = NX_SERVICE_RUNNING;
    svc.desired = NX_DESIRED_RUNNING;
    svc.restart_after_stop = true;
    NX_CHECK(!nx_service_invariant_holds(&svc));
}

static void test_transition_counter_does_not_wrap(void)
{
    nx_service svc;
    nx_service_init(&svc);
    svc.transition_count = UINT64_MAX;
    const nx_service before = svc;

    NX_CHECK(nx_service_transition_check(&svc, NX_EVENT_START_REQUESTED) ==
             NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) ==
             NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(same_service_state(&svc, &before));
    NX_CHECK(svc.transition_count == UINT64_MAX);
}

static void test_names(void)
{
    NX_CHECK_STR(nx_service_state_name(NX_SERVICE_RUNNING), "RUNNING");
    NX_CHECK_STR(nx_service_event_name(NX_EVENT_START_TIMEOUT), "START_TIMEOUT");
    NX_CHECK_STR(nx_service_status_name(NX_ERR_CLEANUP_PENDING), "CLEANUP_PENDING");
}

static nx_service make_service_state(nx_service_state state)
{
    nx_service service;
    nx_service_init(&service);

    if (state == NX_SERVICE_STARTING || state == NX_SERVICE_RUNNING ||
        state == NX_SERVICE_STOPPING || state == NX_SERVICE_FAILED) {
        NX_CHECK(nx_service_apply(&service, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    }
    if (state == NX_SERVICE_RUNNING || state == NX_SERVICE_STOPPING) {
        NX_CHECK(nx_service_apply(&service, NX_EVENT_READY_CONFIRMED, 0) == NX_STATUS_OK);
    }
    if (state == NX_SERVICE_STOPPING) {
        NX_CHECK(nx_service_apply(&service, NX_EVENT_STOP_REQUESTED, 0) == NX_STATUS_OK);
    }
    if (state == NX_SERVICE_FAILED) {
        NX_CHECK(nx_service_apply(&service, NX_EVENT_START_FAILED, 17) == NX_STATUS_OK);
        NX_CHECK(nx_service_apply(&service, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    }

    NX_CHECK(service.current == state);
    NX_CHECK(nx_service_invariant_holds(&service));
    return service;
}

static bool same_service_state(const nx_service *left, const nx_service *right)
{
    return left->current == right->current &&
           left->desired == right->desired &&
           left->failure_stage == right->failure_stage &&
           left->failure_code == right->failure_code &&
           left->cleanup_pending == right->cleanup_pending &&
           left->restart_after_stop == right->restart_after_stop &&
           left->start_after_cleanup == right->start_after_cleanup &&
           left->transition_count == right->transition_count;
}

static void test_cleanup_guards_are_atomic(void)
{
    nx_service svc;
    nx_service_init(&svc);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_FAILED, 23) == NX_STATUS_OK);
    NX_CHECK(svc.current == NX_SERVICE_FAILED);
    NX_CHECK(svc.cleanup_pending);

    const nx_service before_retry = svc;
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_RETRY_REQUESTED, 0) == NX_ERR_CLEANUP_PENDING);
    NX_CHECK(same_service_state(&svc, &before_retry));

    const nx_service before_reset = svc;
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_RESET_REQUESTED, 0) == NX_ERR_CLEANUP_PENDING);
    NX_CHECK(same_service_state(&svc, &before_reset));

    NX_CHECK(nx_service_apply(&svc, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(svc.current == NX_SERVICE_FAILED);
    NX_CHECK(!svc.cleanup_pending);
    NX_CHECK(svc.failure_stage == NX_FAILURE_START);
    NX_CHECK(svc.failure_code == 23);

    const uint64_t transitions_before_retry = svc.transition_count;
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_RETRY_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(svc.current == NX_SERVICE_STARTING);
    NX_CHECK(svc.desired == NX_DESIRED_RUNNING);
    NX_CHECK(svc.transition_count == transitions_before_retry + 1);

    nx_service_init(&svc);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_FAILED, 31) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_RESET_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(svc.current == NX_SERVICE_STOPPED);
    NX_CHECK(svc.desired == NX_DESIRED_STOPPED);
    NX_CHECK(svc.failure_stage == NX_FAILURE_NONE);
    NX_CHECK(svc.failure_code == 0);
    NX_CHECK(!svc.cleanup_pending);
}

static void test_invalid_service_values_are_atomic(void)
{
    nx_service svc;
    nx_service_init(&svc);
    const nx_service initial = svc;

    NX_CHECK(nx_service_apply(&svc, (nx_service_event)-1, 0) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(same_service_state(&svc, &initial));
    NX_CHECK(nx_service_apply(&svc, (nx_service_event)NX_EVENT_COUNT, 0) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(same_service_state(&svc, &initial));

    svc.desired = (nx_desired_state)NX_DESIRED_COUNT;
    const nx_service invalid_desired = svc;
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(same_service_state(&svc, &invalid_desired));

    nx_service_init(&svc);
    svc.failure_stage = (nx_failure_stage)NX_FAILURE_STAGE_COUNT;
    const nx_service invalid_failure_stage = svc;
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(same_service_state(&svc, &invalid_failure_stage));

    nx_service_init(&svc);
    svc.current = (nx_service_state)NX_SERVICE_STATE_COUNT;
    const nx_service invalid_state = svc;
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(same_service_state(&svc, &invalid_state));
}

static void test_deferred_start_after_cleanup(void)
{
    nx_service svc;
    nx_service_init(&svc);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_FAILED, 19) == NX_STATUS_OK);
    NX_CHECK(svc.current == NX_SERVICE_FAILED);
    NX_CHECK(svc.cleanup_pending);

    /* A START while cleanup is in flight is recorded, not rejected. */
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(svc.current == NX_SERVICE_FAILED);
    NX_CHECK(svc.desired == NX_DESIRED_RUNNING);
    NX_CHECK(svc.start_after_cleanup);
    NX_CHECK(svc.cleanup_pending);
    NX_CHECK(nx_service_invariant_holds(&svc));

    NX_CHECK(nx_service_apply(&svc, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(!svc.cleanup_pending);
    NX_CHECK(svc.current == NX_SERVICE_FAILED);
    NX_CHECK(svc.start_after_cleanup);

    NX_CHECK(nx_service_apply(&svc, NX_EVENT_RESET_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(svc.current == NX_SERVICE_STOPPED);
    NX_CHECK(!svc.start_after_cleanup);
    NX_CHECK(nx_service_invariant_holds(&svc));

    /* STOP cancels the queued start but preserves FAILED until cleanup. */
    nx_service_init(&svc);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_FAILED, 29) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(svc.start_after_cleanup);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_STOP_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(svc.current == NX_SERVICE_FAILED);
    NX_CHECK(svc.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!svc.start_after_cleanup);

    /* The same request with no cleanup debt is not silently accepted. */
    nx_service_init(&svc);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_FAILED, 37) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_ERR_ILLEGAL_TRANSITION);
}


static void test_stopping_running_desire_requires_queued_restart(void)
{
    nx_service svc;
    nx_service_init(&svc);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_STOP_REQUESTED, 0) == NX_STATUS_OK);

    /* STOPPING + desired RUNNING is valid only when an accepted START/RESTART
     * owns the deferred restart. A manually corrupted half-state is invalid. */
    svc.desired = NX_DESIRED_RUNNING;
    NX_CHECK(!nx_service_invariant_holds(&svc));
    svc.restart_after_stop = true;
    NX_CHECK(nx_service_invariant_holds(&svc));

    const nx_service before = svc;
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_STOP_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(svc.current == NX_SERVICE_STOPPING);
    NX_CHECK(svc.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!svc.restart_after_stop);
    NX_CHECK(nx_service_invariant_holds(&svc));

    /* Rejected state must not leak into subsequent operations. */
    svc = before;
    svc.restart_after_stop = false;
    const nx_service invalid = svc;
    NX_CHECK(nx_service_apply(&svc, NX_EVENT_START_REQUESTED, 0) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(same_service_state(&svc, &invalid));
}

static void test_complete_transition_matrix(void)
{
    static const int expected[NX_SERVICE_STATE_COUNT][NX_EVENT_COUNT] = {
        {
            NX_SERVICE_STARTING, NX_SERVICE_STOPPED, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
        },
        {
            NX_SERVICE_STARTING, NX_SERVICE_STOPPING, NX_SERVICE_RUNNING,
            NX_SERVICE_FAILED, NX_SERVICE_FAILED, NX_SERVICE_FAILED,
            -1, -1, -1, -1, -1, -1, -1,
        },
        {
            NX_SERVICE_RUNNING, NX_SERVICE_STOPPING, -1, -1, -1, -1,
            NX_SERVICE_FAILED, -1, -1, -1, -1, -1, NX_SERVICE_STOPPED,
        },
        {
            NX_SERVICE_STOPPING, NX_SERVICE_STOPPING, -1, -1, -1, -1,
            -1, NX_SERVICE_STOPPED, NX_SERVICE_FAILED, -1, -1, -1, -1,
        },
        {
            -1, NX_SERVICE_FAILED, -1, -1, -1, -1, -1, -1, -1,
            NX_SERVICE_FAILED, NX_SERVICE_STARTING, NX_SERVICE_STOPPED, -1,
        },
    };

    for (int state = 0; state < NX_SERVICE_STATE_COUNT; ++state) {
        const nx_service baseline = make_service_state((nx_service_state)state);
        for (int event = 0; event < NX_EVENT_COUNT; ++event) {
            nx_service candidate = baseline;
            const nx_service before = candidate;
            const int expected_state = expected[state][event];
            const nx_status checked =
                nx_service_transition_check(&candidate, (nx_service_event)event);
            NX_CHECK(same_service_state(&candidate, &before));
            const nx_status status =
                nx_service_apply(&candidate, (nx_service_event)event, 42);
            NX_CHECK(checked == status);

            if (expected_state < 0) {
                NX_CHECK(status == NX_ERR_ILLEGAL_TRANSITION);
                NX_CHECK(same_service_state(&candidate, &before));
                continue;
            }

            NX_CHECK(status == NX_STATUS_OK);
            NX_CHECK(candidate.current == (nx_service_state)expected_state);
            NX_CHECK(candidate.transition_count == before.transition_count + 1);

            /* Side effects are asserted by named contract tests above, not inferred here. */
            NX_CHECK(nx_service_invariant_holds(&candidate));
            NX_CHECK(nx_service_invariant_holds(&candidate));
        }
    }
}

int main(void)
{
    test_start_path();
    test_start_failures();
    test_stop_path();
    test_stop_then_start();
    test_illegal_events();
    test_failed_invariants();
    test_transition_counter_does_not_wrap();
    test_names();
    test_cleanup_guards_are_atomic();
    test_deferred_start_after_cleanup();
    test_invalid_service_values_are_atomic();
    test_stopping_running_desire_requires_queued_restart();
    test_complete_transition_matrix();
    return nx_test_result();
}
