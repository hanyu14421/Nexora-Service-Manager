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

static bool drive_start(nx_service_instance *instance)
{
    for (unsigned i = 0; i < 400; ++i) {
        if (nx_service_instance_start_step(instance)) {
            return true;
        }
        const struct timespec pause = {0, 1 * 1000000L};
        (void)nanosleep(&pause, nullptr);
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

static bool drive_stop(nx_service_instance *instance)
{
    for (unsigned i = 0; i < 100; ++i) {
        if (nx_service_instance_stop_step(instance)) {
            return true;
        }
    }
    return false;
}

int main(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_fake_runtime_reset();
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    const nx_start_params start = {
        .type = NX_SVC_TYPE_SIMPLE,
        .exec_start = &service_command,
        .notify_fd = 77,
        .ready_timeout_ms = 0,
        .kill_mode = NX_KILL_CONTROL_GROUP,
    };
    NX_CHECK(nx_service_instance_start_begin(&instance, &start) == NX_STATUS_OK);
    NX_CHECK(drive_start(&instance));
    const uint64_t start_job = instance.job_id;
    NX_CHECK(start_job != 0);

    nx_fake_runtime_next_spawn_exit(0, 0);
    const nx_reload_params reload = {
        .exec_reload = &hook_command,
        .timeout_ms = 100,
    };
    NX_CHECK(nx_service_instance_reload_begin(&instance, &reload) == NX_STATUS_OK);
    NX_CHECK(drive_reload(&instance));
    const uint64_t reload_job = instance.job_id;
    NX_CHECK(reload_job > start_job);

    const nx_stop_params stop = {
        .stop_timeout_ms = 100,
        .kill_signal = SIGTERM,
        .kill_mode = NX_KILL_CONTROL_GROUP,
    };
    NX_CHECK(nx_service_instance_stop_begin(&instance, &stop) == NX_STATUS_OK);
    NX_CHECK(drive_stop(&instance));
    NX_CHECK(instance.job_id > reload_job);

    instance.job_counter = UINT64_MAX - 1;
    NX_CHECK(nx_driver_job_bind(&instance));
    NX_CHECK(instance.job_id == UINT64_MAX);
    NX_CHECK(!nx_driver_job_bind(&instance));
    NX_CHECK(instance.job_id == UINT64_MAX);
    return nx_test_result();
}
