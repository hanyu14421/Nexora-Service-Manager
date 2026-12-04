#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include <nx/instance.h>

#include "../src/service/driver_internal.h"

#include "support/fake_runtime.h"
#include "test_util.h"

static const char *const service_argv[] = {"/fake/service", nullptr};
static const char *const hook_argv[] = {"/fake/hook", nullptr};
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

static nx_start_params start_params(nx_service_type type)
{
    const nx_start_params params = {
        .type = type,
        .exec_start = &service_command,
        .notify_fd = 77,
        .ready_timeout_ms = 0,
        .kill_mode = NX_KILL_CONTROL_GROUP,
    };
    return params;
}

static nx_stop_params stop_params(nx_kill_mode mode)
{
    const nx_stop_params params = {
        .stop_timeout_ms = 100,
        .kill_signal = SIGTERM,
        .kill_mode = mode,
    };
    return params;
}

static bool drive_start(nx_service_instance *instance)
{
    /* Readiness for simple units now has a real probe window, so the driver
     * needs wall time, not just iteration count. */
    for (unsigned i = 0; i < 400; ++i) {
        if (nx_service_instance_start_step(instance)) {
            return true;
        }
        const struct timespec pause = {0, 1 * 1000000L};
        (void)nanosleep(&pause, nullptr);
    }
    return false;
}

static bool drive_stop(nx_service_instance *instance)
{
    for (unsigned i = 0; i < 100; ++i) {
        if (nx_service_instance_stop_step(instance)) {
            return true;
        }
    }
    return false;
}

static bool drive_reload(nx_service_instance *instance)
{
    for (unsigned i = 0; i < 100; ++i) {
        if (nx_service_instance_reload_step(instance)) {
            return true;
        }
    }
    return false;
}

static void init_instance(nx_service *service, nx_service_instance *instance)
{
    nx_fake_runtime_reset();
    nx_service_init(service);
    nx_service_instance_init(instance, service);
}

static void test_simple_start_stop_is_deterministic(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.operation.generation == 1);
    NX_CHECK(nx_fake_runtime_spawn_count() == 1);

    const nx_stop_params stop = stop_params(NX_KILL_CONTROL_GROUP);
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(instance.operation.generation == 2);
    NX_CHECK(nx_fake_runtime_last_signal() == SIGTERM);
    NX_CHECK(nx_service_invariant_holds(&service));
}

static void test_spawn_failure_transitions_to_failed(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);
    nx_fake_runtime_fail_next_spawn(ENOENT);

    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_ERR_EXEC_FAILED);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(service.failure_code == ENOENT);
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
}

static void test_simple_service_exiting_before_ready_is_start_failure(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);
    nx_fake_runtime_next_spawn_exit(17, 0);

    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(!instance.has_process);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
    NX_CHECK(instance.operation.generation == 1);
}

static void test_duplicate_start_does_not_replace_active_operation(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    const uint64_t generation = instance.operation.generation;
    const nx_operation_phase phase = instance.operation.phase;

    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(instance.operation.generation == generation);
    NX_CHECK(instance.operation.phase == phase);
    NX_CHECK(nx_fake_runtime_spawn_count() == 1);

    const nx_stop_params stop = stop_params(NX_KILL_CONTROL_GROUP);
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
}

static void test_stop_post_hook_failure_does_not_change_stop_result(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);

    nx_fake_runtime_next_spawn_exit(9, 0);
    nx_stop_params stop = stop_params(NX_KILL_CONTROL_GROUP);
    stop.exec_stop_post = &hook_command;
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(service.failure_stage == NX_FAILURE_NONE);
    NX_CHECK(!instance.has_process);
    NX_CHECK(instance.operation.phase == NX_PHASE_STOP_COMPLETE);
    NX_CHECK(nx_fake_runtime_spawn_count() == 2);
}

static void test_oneshot_remain_after_exit(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);
    nx_fake_runtime_next_spawn_exit(0, 0);

    nx_start_params start = start_params(NX_SVC_TYPE_ONESHOT);
    start.remain_after_exit = true;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(!instance.has_process);
}

static void test_oneshot_without_remain_stops(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);
    nx_fake_runtime_next_spawn_exit(0, 0);

    const nx_start_params start = start_params(NX_SVC_TYPE_ONESHOT);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(instance.operation.kind == NX_OP_KIND_STOP);
    NX_CHECK(instance.operation.generation == 2);
    NX_CHECK(instance.operation.phase == NX_PHASE_STOP_COMPLETE);
}

static void test_forking_adopts_pidfile_process(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    nx_process_handle daemon = {0};
    int32_t child_errno = 0;
    NX_CHECK(nx_runtime_spawn(&service_command, 99, &daemon, &child_errno) == NX_STATUS_OK);
    nx_fake_runtime_set_pidfile(daemon.pid);
    nx_fake_runtime_next_spawn_exit(0, 0);

    nx_start_params start = start_params(NX_SVC_TYPE_FORKING);
    start.pid_file = "/tmp/fake-nexora.pid";
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.has_process);
    NX_CHECK(instance.process.pid == daemon.pid);
    NX_CHECK(instance.process.generation == instance.operation.generation);

    const nx_stop_params stop = stop_params(NX_KILL_PROCESS);
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(!instance.has_process);
    NX_CHECK(nx_fake_runtime_last_signal() == SIGTERM);
}

static void test_start_pre_hook_success(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);
    nx_fake_runtime_next_spawn_exit(0, 0);

    nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    start.exec_start_pre = &hook_command;
    start.exec_start_pre_count = 1;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(nx_fake_runtime_spawn_count() == 2);
}

static void test_start_pre_hook_failure_is_reported(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);
    nx_fake_runtime_next_spawn_exit(17, 0);

    nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    start.exec_start_pre = &hook_command;
    start.exec_start_pre_count = 1;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(nx_fake_runtime_spawn_count() == 1);
}

static void test_start_pre_hook_spawn_failure_is_reported(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);
    nx_fake_runtime_fail_next_spawn(ENOENT);

    nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    start.exec_start_pre = &hook_command;
    start.exec_start_pre_count = 1;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_ERR_EXEC_FAILED);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(service.failure_code == ENOENT);
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
}

static void test_start_post_hook_failure_cleans_main_process(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    start.exec_start_post = &hook_command;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    nx_fake_runtime_next_spawn_exit(9, 0);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(!instance.has_process);
    NX_CHECK(nx_fake_runtime_last_signal() == SIGTERM);
}

static void test_notify_readiness_requires_expected_pid(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    nx_start_params start = start_params(NX_SVC_TYPE_NOTIFY);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    const int pid = instance.process.pid;
    nx_fake_runtime_set_notify_ready(pid + 1);
    NX_CHECK(!nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_STARTING);

    nx_fake_runtime_set_notify_ready(pid);
    NX_CHECK(nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);

    const nx_stop_params stop = stop_params(NX_KILL_CONTROL_GROUP);
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
}

static void test_stop_hook_failure_does_not_skip_cleanup(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);

    nx_fake_runtime_next_spawn_exit(9, 0);
    nx_stop_params stop = stop_params(NX_KILL_CONTROL_GROUP);
    stop.exec_stop = &hook_command;
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(!instance.has_process);
    NX_CHECK(nx_fake_runtime_last_signal() == SIGTERM);
}

static void test_reload_does_not_advance_generation(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    const uint64_t generation = instance.operation.generation;

    nx_fake_runtime_next_spawn_exit(0, 0);
    const nx_reload_params reload = {
        .exec_reload = &hook_command,
        .timeout_ms = 100,
    };
    NX_CHECK(nx_service_instance_reload_begin(&instance, &reload) == NX_STATUS_OK);
    NX_CHECK(drive_reload(&instance));
    NX_CHECK(instance.reload_result == 2);
    NX_CHECK(instance.operation.generation == generation);
    NX_CHECK(service.current == NX_SERVICE_RUNNING);

    const nx_stop_params stop = stop_params(NX_KILL_CONTROL_GROUP);
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance));
}

static void test_stop_cancels_pre_hook_and_reaps_it(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    start.exec_start_pre = &hook_command;
    start.exec_start_pre_count = 1;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(instance.hook_active);

    const nx_stop_params stop = stop_params(NX_KILL_CONTROL_GROUP);
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPING);
    NX_CHECK(!instance.hook_active);
    NX_CHECK(drive_stop(&instance));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
    NX_CHECK(nx_fake_runtime_last_signal() == SIGKILL);
}


static void test_hook_timeout_retains_ownership_until_reaped(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    start.exec_start_pre = &hook_command;
    start.exec_start_pre_count = 1;
    start.ready_timeout_ms = 1;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(instance.hook_active);
    NX_CHECK(nx_fake_runtime_spawn_count() == 1);

    nx_fake_runtime_hold_reap_after_signal(true);
    const struct timespec pause = {0, 5 * 1000000L};
    (void)nanosleep(&pause, nullptr);

    /* SIGKILL is a request; it is not proof that wait/reap has completed. */
    NX_CHECK(!nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(instance.hook_active);
    NX_CHECK(nx_service_instance_job_pending(&instance));
    NX_CHECK(nx_fake_runtime_last_signal() == SIGKILL);

    nx_fake_runtime_hold_reap_after_signal(false);
    NX_CHECK(nx_service_instance_start_step(&instance));
    NX_CHECK(!instance.hook_active);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
}

static void test_stale_process_generation_is_fenced(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(instance.has_process);
    NX_CHECK(instance.process.generation == instance.operation.generation);

    /* A completion delivered for an earlier generation must not be accepted
     * as evidence for the start that has just been accepted. */
    instance.process.generation = instance.operation.generation - 1;
    NX_CHECK(!nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(instance.job_status == NX_ERR_STALE_GENERATION);

    NX_CHECK(drive_start(&instance));
    NX_CHECK(!instance.has_process);
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
    NX_CHECK(nx_service_invariant_holds(&service));
}

static void test_stale_hook_generation_is_fenced(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    start.exec_start_pre = &hook_command;
    start.exec_start_pre_count = 1;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(instance.hook_active);
    NX_CHECK(instance.hook.generation == instance.operation.generation);

    instance.hook.generation = instance.operation.generation + 1;
    NX_CHECK(nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(instance.job_status == NX_ERR_STALE_GENERATION);
    NX_CHECK(instance.hook_active);

    nx_status cleanup = NX_ERR_CLEANUP_PENDING;
    for (unsigned i = 0; i < 100 && cleanup != NX_STATUS_OK; ++i) {
        cleanup = nx_service_instance_cleanup_step(&instance);
    }
    NX_CHECK(cleanup == NX_STATUS_OK);
    NX_CHECK(!instance.hook_active);
    NX_CHECK(nx_service_invariant_holds(&service));
}

static void test_stale_reload_hook_generation_is_fenced(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);

    const nx_reload_params reload = {
        .exec_reload = &hook_command,
        .timeout_ms = 100,
    };
    NX_CHECK(nx_service_instance_reload_begin(&instance, &reload) == NX_STATUS_OK);
    NX_CHECK(instance.hook_active);
    instance.hook.generation = instance.operation.generation + 1;

    NX_CHECK(nx_service_instance_reload_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.reload_result == 3);
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
    NX_CHECK(instance.hook_active);

    nx_status cleanup = NX_ERR_CLEANUP_PENDING;
    for (unsigned i = 0; i < 100 && cleanup != NX_STATUS_OK; ++i) {
        cleanup = nx_service_instance_hook_cleanup_step(&instance);
    }
    NX_CHECK(cleanup == NX_STATUS_OK);
    NX_CHECK(!instance.hook_active);
    NX_CHECK(nx_service_invariant_holds(&service));
}


static void test_start_post_hook_success_commits_only_after_hook(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    start.exec_start_post = &hook_command;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(instance.operation.phase != NX_PHASE_START_COMPLETE);

    /* The next spawn is the post hook. Until it exits successfully, neither
     * the service nor its operation may publish successful completion. */
    nx_fake_runtime_next_spawn_exit(0, 0);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.operation.phase == NX_PHASE_START_COMPLETE);
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
    NX_CHECK(!instance.hook_active);
    NX_CHECK(nx_service_invariant_holds(&service));
}

static void test_notify_timeout_closes_job_and_fails_start(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);

    nx_start_params start = start_params(NX_SVC_TYPE_NOTIFY);
    start.ready_timeout_ms = 1;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STARTING);

    const struct timespec pause = {0, 10 * 1000000L};
    (void)nanosleep(&pause, nullptr);
    /* Timeout first fails the operation and schedules process cleanup. The
     * next step reaps the signalled child and closes the job. */
    NX_CHECK(!nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(nx_service_instance_start_step(&instance));
    NX_CHECK(instance.job_status == NX_ERR_TIMEOUT);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
    NX_CHECK(nx_service_invariant_holds(&service));
}


static void test_stale_start_job_generation_is_dropped(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);
    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    const uint64_t generation = instance.operation.generation;
    const nx_operation_phase phase = instance.operation.phase;
    NX_CHECK(instance.job_generation == generation);
    instance.job_generation = 0;
    NX_CHECK(nx_service_instance_start_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(instance.operation.generation == generation);
    NX_CHECK(instance.operation.phase == phase);
    NX_CHECK(instance.operation.kind == NX_OP_KIND_START);
    NX_CHECK(instance.has_process);
    NX_CHECK(instance.job_stage == NX_JOB_IDLE);
    NX_CHECK(instance.job_generation == 0);
    NX_CHECK(instance.job_status == NX_ERR_STALE_GENERATION);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
}

static void test_stale_stop_job_generation_is_dropped(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);
    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    const nx_stop_params stop = stop_params(NX_KILL_CONTROL_GROUP);
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    const uint64_t generation = instance.operation.generation;
    const nx_operation_phase phase = instance.operation.phase;
    NX_CHECK(instance.job_generation == generation);
    instance.job_generation = generation - 1;
    NX_CHECK(nx_service_instance_stop_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_STOPPING);
    NX_CHECK(instance.operation.generation == generation);
    NX_CHECK(instance.operation.phase == phase);
    NX_CHECK(instance.operation.kind == NX_OP_KIND_STOP);
    NX_CHECK(instance.has_process);
    NX_CHECK(instance.job_stage == NX_JOB_IDLE);
    NX_CHECK(instance.job_generation == 0);
    NX_CHECK(instance.job_status == NX_ERR_STALE_GENERATION);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
}

static void test_stale_reload_job_generation_is_dropped(void)
{
    nx_service service;
    nx_service_instance instance;
    init_instance(&service, &instance);
    const nx_start_params start = start_params(NX_SVC_TYPE_SIMPLE);
    const nx_stop_params stop = stop_params(NX_KILL_CONTROL_GROUP);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance));
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    const uint64_t generation = instance.operation.generation;
    NX_CHECK(generation >= 2);
    const nx_reload_params reload = {
        .exec_reload = &hook_command,
        .timeout_ms = 100,
    };
    NX_CHECK(nx_service_instance_reload_begin(&instance, &reload) == NX_STATUS_OK);
    const nx_operation_phase phase = instance.operation.phase;
    const int reload_result = instance.reload_result;
    NX_CHECK(instance.hook_active);
    NX_CHECK(instance.job_generation == generation);
    instance.job_generation = generation - 1;
    NX_CHECK(nx_service_instance_reload_step(&instance));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.operation.generation == generation);
    NX_CHECK(instance.operation.phase == phase);
    NX_CHECK(instance.reload_result == reload_result);
    NX_CHECK(instance.hook_active);
    NX_CHECK(instance.job_stage == NX_JOB_IDLE);
    NX_CHECK(instance.job_generation == 0);
    NX_CHECK(instance.job_status == NX_ERR_STALE_GENERATION);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
}

int main(void)
{
    test_simple_start_stop_is_deterministic();
    test_spawn_failure_transitions_to_failed();
    test_simple_service_exiting_before_ready_is_start_failure();
    test_duplicate_start_does_not_replace_active_operation();
    test_stop_post_hook_failure_does_not_change_stop_result();
    test_oneshot_remain_after_exit();
    test_oneshot_without_remain_stops();
    test_forking_adopts_pidfile_process();
    test_start_pre_hook_success();
    test_start_pre_hook_failure_is_reported();
    test_start_pre_hook_spawn_failure_is_reported();
    test_start_post_hook_failure_cleans_main_process();
    test_start_post_hook_success_commits_only_after_hook();
    test_notify_timeout_closes_job_and_fails_start();
    test_stale_start_job_generation_is_dropped();
    test_stale_stop_job_generation_is_dropped();
    test_stale_reload_job_generation_is_dropped();
    test_notify_readiness_requires_expected_pid();
    test_stop_hook_failure_does_not_skip_cleanup();
    test_reload_does_not_advance_generation();
    test_stop_cancels_pre_hook_and_reaps_it();
    test_hook_timeout_retains_ownership_until_reaped();
    test_stale_process_generation_is_fenced();
    test_stale_hook_generation_is_fenced();
    test_stale_reload_hook_generation_is_fenced();
    return nx_test_result();
}
