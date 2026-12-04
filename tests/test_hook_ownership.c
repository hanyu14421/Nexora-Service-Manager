#include <signal.h>
#include <time.h>

#include <nx/instance.h>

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

static void pause_one_ms(void)
{
    const struct timespec pause = {0, 1000000L};
    (void)nanosleep(&pause, nullptr);
}

static bool start_running(nx_service *service, nx_service_instance *instance)
{
    nx_fake_runtime_reset();
    nx_service_init(service);
    nx_service_instance_init(instance, service);
    const nx_start_params params = {
        .type = NX_SVC_TYPE_SIMPLE,
        .exec_start = &service_command,
        .ready_timeout_ms = 1,
        .kill_mode = NX_KILL_CONTROL_GROUP,
    };
    if (nx_service_instance_start_begin(instance, &params) != NX_STATUS_OK) {
        return false;
    }
    for (unsigned i = 0; i < 100; ++i) {
        if (nx_service_instance_start_step(instance)) {
            break;
        }
        pause_one_ms();
    }
    return service->current == NX_SERVICE_RUNNING;
}

static void test_stop_does_not_replace_unreaped_start_post_handle(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_fake_runtime_reset();
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    const nx_start_params start = {
        .type = NX_SVC_TYPE_SIMPLE,
        .exec_start = &service_command,
        .exec_start_post = &hook_command,
        .ready_timeout_ms = 1,
        .kill_mode = NX_KILL_CONTROL_GROUP,
    };
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    for (unsigned i = 0; i < 100 && !instance.hook_active; ++i) {
        (void)nx_service_instance_start_step(&instance);
        pause_one_ms();
    }
    NX_CHECK(service.current == NX_SERVICE_STARTING);
    NX_CHECK(instance.hook_active);
    if (!instance.hook_active) {
        return;
    }

    const int old_hook_pid = instance.hook.pid;
    const unsigned old_spawn_count = nx_fake_runtime_spawn_count();
    nx_fake_runtime_hold_reap_after_signal(true);
    nx_stop_params stop = {
        .stop_timeout_ms = 100,
        .kill_signal = SIGTERM,
        .kill_mode = NX_KILL_CONTROL_GROUP,
        .exec_stop = &hook_command,
    };
    (void)nx_service_instance_stop_begin(&instance, &stop);

    NX_CHECK(instance.hook_active);
    NX_CHECK(instance.hook.pid == old_hook_pid);
    NX_CHECK(nx_fake_runtime_spawn_count() == old_spawn_count);
}

static void test_reload_cannot_replace_unreaped_timed_out_handle(void)
{
    nx_service service;
    nx_service_instance instance;
    NX_CHECK(start_running(&service, &instance));

    nx_fake_runtime_hold_reap_after_signal(true);
    nx_reload_params reload = {
        .exec_reload = &hook_command,
        .timeout_ms = 1,
    };
    NX_CHECK(nx_service_instance_reload_begin(&instance, &reload) == NX_STATUS_OK);
    const int old_hook_pid = instance.hook.pid;

    for (unsigned i = 0; i < 150 && nx_service_instance_job_pending(&instance); ++i) {
        (void)nx_service_instance_reload_step(&instance);
        pause_one_ms();
    }
    NX_CHECK(!nx_service_instance_job_pending(&instance));
    NX_CHECK(nx_operation_is_terminal(&instance.operation));
    NX_CHECK(instance.hook_active);
    NX_CHECK(instance.hook.pid == old_hook_pid);
    const unsigned old_spawn_count = nx_fake_runtime_spawn_count();

    const nx_status second = nx_service_instance_reload_begin(&instance, &reload);
    NX_CHECK(second != NX_STATUS_OK);
    NX_CHECK(instance.hook_active);
    NX_CHECK(instance.hook.pid == old_hook_pid);
    NX_CHECK(nx_fake_runtime_spawn_count() == old_spawn_count);
}

int main(void)
{
    test_stop_does_not_replace_unreaped_start_post_handle();
    test_reload_cannot_replace_unreaped_timed_out_handle();
    return nx_test_result();
}
