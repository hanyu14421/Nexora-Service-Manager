#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include <nx/instance.h>

#include "../src/service/driver_internal.h"

#include "support/fake_runtime.h"
#include "test_util.h"

static const char *const service_argv[] = {"/fake/service", nullptr};
static const char *const hook_argv[] = {"/fake/reload", nullptr};

static const nx_spawn_config service_command = {
    .argv = service_argv,
    .new_process_group = true,
    .target_uid = -1,
    .target_gid = -1,
};

static const nx_spawn_config hook_command = {
    .argv = hook_argv,
    .target_uid = -1,
    .target_gid = -1,
};

static nx_start_params make_start(void)
{
    const nx_start_params params = {
        .type = NX_SVC_TYPE_SIMPLE,
        .exec_start = &service_command,
        .kill_mode = NX_KILL_CONTROL_GROUP,
    };
    return params;
}

static nx_stop_params make_stop(void)
{
    const nx_stop_params params = {
        .stop_timeout_ms = 100,
        .kill_signal = SIGTERM,
        .kill_mode = NX_KILL_CONTROL_GROUP,
    };
    return params;
}

static bool drive_start(nx_service_instance *instance)
{
    for (unsigned i = 0; i < 400; ++i) {
        if (nx_service_instance_start_step(instance)) {
            return true;
        }
        const struct timespec pause = {0, 1000000L};
        (void)nanosleep(&pause, nullptr);
    }
    return false;
}

static void init_pair(nx_service *service, nx_service_instance *instance)
{
    nx_fake_runtime_reset();
    nx_service_init(service);
    nx_service_instance_init(instance, service);
}

/* Advance a start until the selected hook stage is reached. Returns false if
 * the start settled before the stage was observed. */
static bool drive_to_stage(nx_service_instance *instance, int stage)
{
    for (unsigned i = 0; i < 300; ++i) {
        if (instance->job_stage == stage) {
            return true;
        }
        if (nx_service_instance_start_step(instance)) {
            return false;
        }
        const struct timespec pause = {0, 1000000L};
        (void)nanosleep(&pause, nullptr);
    }
    return false;
}

static void test_stale_start_with_pre_hook_keeps_hook_owned(void)
{
    nx_service service;
    nx_service_instance instance;
    init_pair(&service, &instance);

    nx_start_params start = make_start();
    start.exec_start_pre = &hook_command;
    start.exec_start_pre_count = 1;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    const uint64_t generation = instance.operation.generation;
    NX_CHECK(instance.hook_active);
    NX_CHECK(instance.job_generation == generation);

    instance.job_generation = generation - 1;
    NX_CHECK(nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(instance.job_status == NX_ERR_STALE_GENERATION);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
    NX_CHECK(instance.hook_active);

    NX_CHECK(nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(service.failure_code == NX_ERR_STALE_GENERATION);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
    NX_CHECK(instance.hook_active);

    NX_CHECK(nx_service_instance_cleanup_step(&instance) == NX_STATUS_OK);
    NX_CHECK(!instance.hook_active);
    NX_CHECK(!nx_service_instance_owns_resources(&instance));
    NX_CHECK(nx_service_invariant_holds(&service));
}

static void test_stale_start_with_post_hook_keeps_hook_owned(void)
{
    nx_service service;
    nx_service_instance instance;
    init_pair(&service, &instance);

    nx_start_params start = make_start();
    start.exec_start_post = &hook_command;
    start.ready_timeout_ms = 100;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    const uint64_t generation = instance.operation.generation;
    NX_CHECK(drive_to_stage(&instance, NX_JS_POST_HOOK));
    NX_CHECK(instance.has_process);
    NX_CHECK(instance.hook_active);
    NX_CHECK(instance.job_generation == generation);

    instance.job_generation = generation - 1;
    NX_CHECK(nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(instance.job_status == NX_ERR_STALE_GENERATION);
    NX_CHECK(instance.hook_active);

    NX_CHECK(!nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(service.failure_code == NX_ERR_STALE_GENERATION);
    NX_CHECK(instance.job_stage == NX_JS_CLEANUP);
    NX_CHECK(instance.has_process);
    NX_CHECK(instance.hook_active);

    nx_status cleanup = nx_service_instance_cleanup_step(&instance);
    for (unsigned i = 0; i < 4 && cleanup == NX_ERR_CLEANUP_PENDING; ++i) {
        cleanup = nx_service_instance_cleanup_step(&instance);
    }
    NX_CHECK(cleanup == NX_STATUS_OK);
    NX_CHECK(!instance.has_process);
    NX_CHECK(!instance.hook_active);
    NX_CHECK(!nx_service_instance_owns_resources(&instance));
    NX_CHECK(nx_service_invariant_holds(&service));
}

static void test_stale_start_is_settled_and_resources_are_reaped(void)
{
    nx_service service;
    nx_service_instance instance;
    init_pair(&service, &instance);

    const nx_start_params start = make_start();
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    const uint64_t generation = instance.operation.generation;
    NX_CHECK(instance.has_process);
    NX_CHECK(instance.pgid > 0);
    NX_CHECK(instance.job_generation == generation);

    instance.job_generation = generation - 1;
    NX_CHECK(nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(instance.job_stage == NX_JOB_IDLE);
    NX_CHECK(instance.job_status == NX_ERR_STALE_GENERATION);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
    NX_CHECK(instance.has_process);

    NX_CHECK(!nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(service.failure_code == NX_ERR_STALE_GENERATION);
    NX_CHECK(service.cleanup_pending);
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
    NX_CHECK(instance.job_stage == NX_JS_CLEANUP);
    NX_CHECK(instance.has_process);

    NX_CHECK(nx_service_instance_start_step(&instance));
    NX_CHECK(!instance.has_process);
    NX_CHECK(instance.pgid == 0);
    NX_CHECK(!nx_service_instance_owns_resources(&instance));
    NX_CHECK(!nx_service_instance_job_pending(&instance));
    NX_CHECK(nx_service_invariant_holds(&service));

    NX_CHECK(nx_service_apply(&service, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(!service.cleanup_pending);
    NX_CHECK(nx_service_apply(&service, NX_EVENT_RESET_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPED);

    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(instance.operation.generation == generation + 1);
    NX_CHECK(instance.job_generation == instance.operation.generation);
    NX_CHECK(instance.job_status == NX_STATUS_OK);
    NX_CHECK(instance.job_code == 0);
}

static void test_stale_stop_fails_without_losing_process_ownership(void)
{
    nx_service service;
    nx_service_instance instance;
    init_pair(&service, &instance);

    const nx_start_params start = make_start();
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.has_process);

    const nx_stop_params stop = make_stop();
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    const uint64_t generation = instance.operation.generation;
    NX_CHECK(service.current == NX_SERVICE_STOPPING);
    NX_CHECK(instance.job_generation == generation);

    instance.job_generation = generation - 1;
    NX_CHECK(nx_service_instance_stop_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_STOPPING);
    NX_CHECK(instance.job_status == NX_ERR_STALE_GENERATION);
    NX_CHECK(instance.has_process);

    NX_CHECK(nx_service_instance_stop_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_STOP_CLEANUP);
    NX_CHECK(service.failure_code == NX_ERR_STALE_GENERATION);
    NX_CHECK(service.cleanup_pending);
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
    NX_CHECK(instance.has_process);
    NX_CHECK(instance.pgid > 0);
    NX_CHECK(!nx_service_instance_job_pending(&instance));

    NX_CHECK(nx_service_instance_cleanup_step(&instance) == NX_STATUS_OK);
    NX_CHECK(!nx_service_instance_owns_resources(&instance));
    NX_CHECK(!instance.has_process);
    NX_CHECK(instance.pgid == 0);
    NX_CHECK(nx_service_invariant_holds(&service));

    NX_CHECK(nx_service_apply(&service, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(!service.cleanup_pending);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(nx_service_invariant_holds(&service));
}

static void test_stale_reload_fails_and_retains_hook_until_reaped(void)
{
    nx_service service;
    nx_service_instance instance;
    init_pair(&service, &instance);

    const nx_start_params start = make_start();
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);

    const nx_reload_params reload = {
        .exec_reload = &hook_command,
        .timeout_ms = 100,
    };
    NX_CHECK(nx_service_instance_reload_begin(&instance, &reload) == NX_STATUS_OK);
    const uint64_t generation = instance.operation.generation;
    NX_CHECK(instance.hook_active);
    NX_CHECK(instance.job_generation == generation);

    instance.job_generation = generation - 1;
    NX_CHECK(nx_service_instance_reload_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.job_stage == NX_JOB_IDLE);
    NX_CHECK(instance.job_status == NX_ERR_STALE_GENERATION);
    NX_CHECK(instance.hook_active);
    NX_CHECK(!nx_operation_is_terminal(&instance.operation));

    NX_CHECK(nx_service_instance_reload_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.reload_result == 3);
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
    NX_CHECK(instance.hook_active);
    NX_CHECK(nx_service_instance_owns_resources(&instance));
    NX_CHECK(nx_service_invariant_holds(&service));

    NX_CHECK(nx_service_instance_hook_cleanup_step(&instance) == NX_STATUS_OK);
    NX_CHECK(!instance.hook_active);
    NX_CHECK(instance.has_process);
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(nx_service_invariant_holds(&service));
}

int main(void)
{
    test_stale_start_is_settled_and_resources_are_reaped();
    test_stale_start_with_pre_hook_keeps_hook_owned();
    test_stale_start_with_post_hook_keeps_hook_owned();
    test_stale_stop_fails_without_losing_process_ownership();
    test_stale_reload_fails_and_retains_hook_until_reaped();
    return nx_test_result();
}
