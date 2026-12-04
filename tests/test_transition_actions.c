#include <nx/service.h>

#include "test_util.h"

static void begin_running(nx_service *service)
{
    nx_service_init(service);
    NX_CHECK(nx_service_apply(service, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(service, NX_EVENT_READY_CONFIRMED, 0) == NX_STATUS_OK);
    NX_CHECK(service->current == NX_SERVICE_RUNNING);
}

static void test_start_and_ready_actions(void)
{
    nx_service service;
    nx_service_init(&service);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(!service.restart_after_stop);
    NX_CHECK(!service.start_after_cleanup);

    NX_CHECK(nx_service_apply(&service, NX_EVENT_READY_CONFIRMED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(service.failure_stage == NX_FAILURE_NONE);
    NX_CHECK(service.failure_code == 0);
}

static void test_stop_and_queued_restart_actions(void)
{
    nx_service service;
    begin_running(&service);

    NX_CHECK(nx_service_apply(&service, NX_EVENT_STOP_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPING);
    NX_CHECK(service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!service.restart_after_stop);
    NX_CHECK(!service.start_after_cleanup);

    NX_CHECK(nx_service_apply(&service, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPING);
    NX_CHECK(service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(service.restart_after_stop);
    NX_CHECK(!service.start_after_cleanup);

    NX_CHECK(nx_service_apply(&service, NX_EVENT_STOP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(!service.restart_after_stop);
    NX_CHECK(!service.start_after_cleanup);
    NX_CHECK(!service.cleanup_pending);
    NX_CHECK(service.failure_stage == NX_FAILURE_NONE);
    NX_CHECK(service.failure_code == 0);
    NX_CHECK(nx_service_invariant_holds(&service));
}

static void test_failure_and_deferred_cleanup_actions(void)
{
    nx_service service;
    nx_service_init(&service);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_START_FAILED, 71) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(service.failure_code == 71);
    NX_CHECK(service.cleanup_pending);
    NX_CHECK(!service.restart_after_stop);
    NX_CHECK(!service.start_after_cleanup);

    NX_CHECK(nx_service_apply(&service, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(service.start_after_cleanup);
    NX_CHECK(service.cleanup_pending);

    NX_CHECK(nx_service_apply(&service, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(!service.cleanup_pending);
    NX_CHECK(service.start_after_cleanup);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(service.failure_code == 71);

    NX_CHECK(nx_service_apply(&service, NX_EVENT_STOP_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!service.start_after_cleanup);
    NX_CHECK(!service.restart_after_stop);
    NX_CHECK(nx_service_invariant_holds(&service));
}

static void test_retry_reset_and_failure_stage_mapping(void)
{
    nx_service service;
    nx_service_init(&service);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_START_FAILED, 9) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_RETRY_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(service.failure_stage == NX_FAILURE_NONE);
    NX_CHECK(service.failure_code == 0);
    NX_CHECK(!service.cleanup_pending);

    NX_CHECK(nx_service_apply(&service, NX_EVENT_START_TIMEOUT, 23) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(service.failure_code == 23);
    NX_CHECK(service.cleanup_pending);

    NX_CHECK(nx_service_apply(&service, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_RESET_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(service.failure_stage == NX_FAILURE_NONE);
    NX_CHECK(service.failure_code == 0);
    NX_CHECK(!service.cleanup_pending);

    begin_running(&service);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_RUNTIME_EXIT, 44) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_RUNTIME);
    NX_CHECK(service.failure_code == 44);

    nx_service_init(&service);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_STOP_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_CLEANUP_FAILED, 55) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_STOP_CLEANUP);
    NX_CHECK(service.failure_code == 55);
    NX_CHECK(service.cleanup_pending);
}

static void test_clean_exit_preserves_intent_until_manager_clears_it(void)
{
    nx_service service;
    begin_running(&service);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_CLEAN_EXIT, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(service.failure_stage == NX_FAILURE_NONE);
    NX_CHECK(service.failure_code == 0);
    NX_CHECK(!service.cleanup_pending);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_STOP_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(nx_service_invariant_holds(&service));
}

static void test_table_structure_is_valid(void)
{
    NX_CHECK(nx_service_transition_table_valid());
}

int main(void)
{
    test_table_structure_is_valid();
    test_start_and_ready_actions();
    test_stop_and_queued_restart_actions();
    test_failure_and_deferred_cleanup_actions();
    test_retry_reset_and_failure_stage_mapping();
    test_clean_exit_preserves_intent_until_manager_clears_it();
    return nx_test_result();
}
