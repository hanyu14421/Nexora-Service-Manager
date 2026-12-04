#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include <nx/instance.h>

#include "test_util.h"

static const char *const sleep_argv[] = {"/bin/sleep", "30", nullptr};
static const char *const true_argv[] = {"/bin/true", nullptr};
static const char *const missing_argv[] = {"/definitely/not/a/program", nullptr};
static const char *const fail_reload_argv[] = {"/bin/sh", "-c", "exit 9", nullptr};

static const nx_spawn_config sleep_command = {
    .argv = sleep_argv,
    .new_process_group = true,
    .target_uid = -1,
    .target_gid = -1,
};
static const nx_spawn_config true_command = {
    .argv = true_argv,
    .target_uid = -1,
    .target_gid = -1,
};
static const nx_spawn_config missing_command = {
    .argv = missing_argv,
    .target_uid = -1,
    .target_gid = -1,
};
static const nx_spawn_config fail_reload_command = {
    .argv = fail_reload_argv,
    .target_uid = -1,
    .target_gid = -1,
};

static void pause_briefly(void)
{
    const struct timespec pause = {0, 1000000L};
    (void)nanosleep(&pause, nullptr);
}

static int64_t monotonic_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return -1;
    }
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static bool drive_start(nx_service_instance *instance, int timeout_ms)
{
    const int64_t deadline = monotonic_ms() + timeout_ms;
    while (monotonic_ms() < deadline) {
        if (nx_service_instance_start_step(instance)) {
            return true;
        }
        pause_briefly();
    }
    return false;
}

static bool drive_stop(nx_service_instance *instance, int timeout_ms)
{
    const int64_t deadline = monotonic_ms() + timeout_ms;
    while (monotonic_ms() < deadline) {
        if (nx_service_instance_stop_step(instance)) {
            return true;
        }
        pause_briefly();
    }
    return false;
}

static bool drive_reload(nx_service_instance *instance, int timeout_ms)
{
    const int64_t deadline = monotonic_ms() + timeout_ms;
    while (monotonic_ms() < deadline) {
        if (nx_service_instance_reload_step(instance)) {
            return true;
        }
        pause_briefly();
    }
    return false;
}

static nx_start_params simple_start_params(const nx_spawn_config *command)
{
    const nx_start_params params = {
        .type = NX_SVC_TYPE_SIMPLE,
        .exec_start = command,
        .ready_timeout_ms = 0,
        .kill_mode = NX_KILL_CONTROL_GROUP,
    };
    return params;
}

static nx_stop_params default_stop_params(void)
{
    const nx_stop_params params = {
        .exec_stop = nullptr,
        .stop_timeout_ms = 1000,
        .kill_signal = SIGTERM,
        .kill_mode = NX_KILL_CONTROL_GROUP,
    };
    return params;
}

static void test_simple_start_stop_and_generation(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    const nx_start_params start = simple_start_params(&sleep_command);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(drive_start(&instance, 2000));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(service.desired == NX_DESIRED_RUNNING);
    NX_CHECK(instance.has_process);
    NX_CHECK(instance.operation.generation == 1);
    NX_CHECK(nx_service_invariant_holds(&service));

    const nx_stop_params stop = default_stop_params();
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPING);
    NX_CHECK(drive_stop(&instance, 3000));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(!instance.has_process);
    NX_CHECK(instance.operation.generation == 2);
    NX_CHECK(instance.operation.phase == NX_PHASE_STOP_COMPLETE);
    NX_CHECK(nx_service_invariant_holds(&service));
}

static const char *const ignore_term_argv[] = {
    "/bin/sh", "-c", "trap '' TERM; while :; do sleep 1; done", nullptr,
};
static const nx_spawn_config ignore_term_command = {
    .argv = ignore_term_argv,
    .new_process_group = true,
    .target_uid = -1,
    .target_gid = -1,
};

static void test_stop_escalates_to_kill_for_term_ignoring_group(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    const nx_start_params start = simple_start_params(&ignore_term_command);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance, 2000));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    const int process_group = instance.pgid;
    NX_CHECK(process_group > 1);
    NX_CHECK(nx_runtime_group_alive(process_group));

    nx_stop_params stop = default_stop_params();
    stop.stop_timeout_ms = 100;
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance, 3000));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(!instance.has_process);
    NX_CHECK(!nx_runtime_group_alive(process_group));
    NX_CHECK(instance.operation.phase == NX_PHASE_STOP_COMPLETE);
}

static void test_start_exec_failure_is_terminal(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    const nx_start_params start = simple_start_params(&missing_command);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_ERR_EXEC_FAILED);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(service.failure_stage == NX_FAILURE_START);
    NX_CHECK(!instance.has_process);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
}

static void test_oneshot_remain_after_exit(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    nx_start_params start = simple_start_params(&true_command);
    start.type = NX_SVC_TYPE_ONESHOT;
    start.remain_after_exit = true;

    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance, 2000));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(!instance.has_process);

    const nx_stop_params stop = default_stop_params();
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance, 2000));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(!instance.has_process);
}

static void test_oneshot_without_remain_stops_automatically(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    nx_start_params start = simple_start_params(&true_command);
    start.type = NX_SVC_TYPE_ONESHOT;
    start.remain_after_exit = false;

    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance, 2000));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(service.desired == NX_DESIRED_STOPPED);
    NX_CHECK(instance.operation.kind == NX_OP_KIND_STOP);
    NX_CHECK(instance.operation.generation == 2);
    NX_CHECK(instance.operation.phase == NX_PHASE_STOP_COMPLETE);
}

static void test_start_and_stop_hooks(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    nx_start_params start = simple_start_params(&sleep_command);
    start.exec_start_pre = &true_command;
    start.exec_start_pre_count = 1;
    start.exec_start_post = &true_command;
    start.ready_timeout_ms = 1000;

    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance, 3000));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.has_process);

    nx_stop_params stop = default_stop_params();
    stop.exec_stop = &true_command;
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance, 3000));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(!instance.has_process);
}

static void test_reload_does_not_change_lifecycle_or_generation(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    const nx_start_params start = simple_start_params(&sleep_command);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance, 2000));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    const uint64_t generation = instance.operation.generation;

    const nx_reload_params reload = {
        .exec_reload = &true_command,
        .timeout_ms = 1000,
    };
    NX_CHECK(nx_service_instance_reload_begin(&instance, &reload) == NX_STATUS_OK);
    NX_CHECK(drive_reload(&instance, 2000));
    NX_CHECK(instance.reload_result == 2);
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.operation.generation == generation);

    const nx_reload_params failed_reload = {
        .exec_reload = &fail_reload_command,
        .timeout_ms = 1000,
    };
    NX_CHECK(nx_service_instance_reload_begin(&instance, &failed_reload) == NX_STATUS_OK);
    NX_CHECK(drive_reload(&instance, 2000));
    NX_CHECK(instance.reload_result == 3);
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(instance.operation.generation == generation);

    const nx_stop_params stop = default_stop_params();
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance, 3000));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
}

static void test_stop_cancels_starting_service(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    const nx_start_params start = simple_start_params(&sleep_command);
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STARTING);

    const nx_stop_params stop = default_stop_params();
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPING);
    NX_CHECK(drive_stop(&instance, 3000));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(!instance.has_process);
}

static void test_stop_cancels_pre_hook(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    nx_start_params start = simple_start_params(&sleep_command);
    start.exec_start_pre = &sleep_command;
    start.exec_start_pre_count = 1;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(nx_service_instance_job_pending(&instance));
    NX_CHECK(instance.hook_active);

    const nx_stop_params stop = default_stop_params();
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(service.current == NX_SERVICE_STOPPING);
    NX_CHECK(!instance.hook_active);
    NX_CHECK(drive_stop(&instance, 3000));
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(!nx_service_instance_job_pending(&instance));
}

static const char *const fork_child_argv[] = {
    "/bin/sh", "-c", "sleep 30 & exit 0", nullptr,
};
static const nx_spawn_config fork_child_command = {
    .argv = fork_child_argv,
    .new_process_group = true,
    .target_uid = -1,
    .target_gid = -1,
};

/* KillMode=mixed stops the main pid gracefully and then kills the whole
 * group. The main pid exiting must not make the group's survivors unowned. */
static void test_mixed_keeps_ownership_after_main_exits(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    nx_start_params start = simple_start_params(&fork_child_command);
    start.type = NX_SVC_TYPE_ONESHOT;
    start.remain_after_exit = true;
    start.kill_mode = NX_KILL_MIXED;
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance, 2000));
    NX_CHECK(service.current == NX_SERVICE_RUNNING);
    NX_CHECK(!instance.has_process);
    const int process_group = instance.pgid;
    NX_CHECK(process_group > 1);
    NX_CHECK(nx_runtime_group_alive(process_group));

    nx_stop_params stop = default_stop_params();
    stop.kill_mode = NX_KILL_MIXED;
    stop.stop_timeout_ms = 200;
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance, 3000));

    /* A completed stop is a public lifecycle boundary: the owned group must
     * be gone, not merely accompanied by a stale positive pgid field. */
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(!instance.has_process);
    NX_CHECK(!nx_runtime_group_alive(process_group));
}

int main(void)
{
    test_simple_start_stop_and_generation();
    test_stop_escalates_to_kill_for_term_ignoring_group();
    test_start_exec_failure_is_terminal();
    test_oneshot_remain_after_exit();
    test_oneshot_without_remain_stops_automatically();
    test_start_and_stop_hooks();
    test_reload_does_not_change_lifecycle_or_generation();
    test_stop_cancels_starting_service();
    test_stop_cancels_pre_hook();
    test_mixed_keeps_ownership_after_main_exits();
    return nx_test_result();
}
