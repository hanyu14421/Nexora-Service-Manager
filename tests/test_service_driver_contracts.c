#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <nx/instance.h>

#include "test_util.h"

static const char *const reload_argv[] = {"/bin/true", nullptr};
static const nx_spawn_config reload_command = {
    .argv = reload_argv,
    .target_uid = -1,
    .target_gid = -1,
};

static const char *const long_argv[] = {"/bin/sleep", "30", nullptr};
static const nx_spawn_config long_command = {
    .argv = long_argv,
    .target_uid = -1,
    .target_gid = -1,
};

static void pause_ms(long milliseconds)
{
    const struct timespec delay = {
        .tv_sec = milliseconds / 1000,
        .tv_nsec = (milliseconds % 1000) * 1000000L,
    };
    (void)nanosleep(&delay, nullptr);
}

static void reap_test_child(nx_service_instance *instance)
{
    if (instance->process.pid <= 0) {
        return;
    }
    (void)nx_runtime_signal(&instance->process, SIGKILL);
    for (int i = 0; i < 100; ++i) {
        nx_reap_result result = NX_REAP_RUNNING;
        int32_t code = 0;
        const nx_status status = nx_runtime_reap(&instance->process, &result, &code);
        if (status != NX_STATUS_OK || result != NX_REAP_RUNNING) {
            return;
        }
        pause_ms(2);
    }
}

static void test_reload_argument_rejection_is_atomic(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    const nx_reload_params missing_command = {
        .exec_reload = nullptr,
        .timeout_ms = 100,
    };
    NX_CHECK(nx_service_instance_reload_begin(nullptr, &missing_command) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_service_instance_reload_begin(&instance, nullptr) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_service_instance_reload_begin(&instance, &missing_command) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(instance.operation.kind == NX_OP_KIND_NONE);
    NX_CHECK(instance.operation.generation == 0);
    NX_CHECK(instance.job_stage == 0);
    NX_CHECK(service.current == NX_SERVICE_STOPPED);
    NX_CHECK(service.transition_count == 0);
}

static void test_reload_rejects_missing_service_without_dereference(void)
{
    const pid_t child = fork();
    NX_CHECK(child >= 0);
    if (child < 0) {
        return;
    }
    if (child == 0) {
        const struct rlimit no_core = {0, 0};
        (void)setrlimit(RLIMIT_CORE, &no_core);

        nx_service_instance instance;
        nx_service_instance_init(&instance, nullptr);
        const nx_reload_params params = {
            .exec_reload = &reload_command,
            .timeout_ms = 100,
        };

        const nx_status result = nx_service_instance_reload_begin(&instance, &params);
        if (result != NX_ERR_INVALID_ARGUMENT) {
            _exit(10);
        }
        if (instance.operation.kind != NX_OP_KIND_NONE ||
            instance.operation.generation != 0 || instance.job_stage != 0 ||
            instance.hook_active) {
            _exit(11);
        }
        _exit(0);
    }

    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);

    NX_CHECK(waited == child);
    NX_CHECK(WIFEXITED(status));
    if (WIFSIGNALED(status)) {
        (void)fprintf(stderr, "reload_begin child terminated by signal %d\\n", WTERMSIG(status));
    }
    if (WIFEXITED(status)) {
        NX_CHECK(WEXITSTATUS(status) == 0);
    }
}

static void test_forking_start_timeout_retains_process_until_reaped(void)
{
    nx_service service;
    nx_service_instance instance;
    nx_service_init(&service);
    nx_service_instance_init(&instance, &service);

    const nx_start_params params = {
        .type = NX_SVC_TYPE_FORKING,
        .exec_start = &long_command,
        .pid_file = "/tmp/nexora-test-forking-timeout-no-pidfile",
        .ready_timeout_ms = 5,
        .kill_mode = NX_KILL_PROCESS,
    };
    NX_CHECK(nx_service_instance_start_begin(&instance, &params) == NX_STATUS_OK);
    NX_CHECK(instance.has_process);
    pause_ms(20);

    const bool finished = nx_service_instance_start_step(&instance);
    NX_CHECK(!finished);
    NX_CHECK(service.current == NX_SERVICE_FAILED);
    NX_CHECK(instance.has_process);
    NX_CHECK(nx_service_instance_job_pending(&instance));

    bool cleanup_finished = false;
    for (int i = 0; i < 200 && !cleanup_finished; ++i) {
        cleanup_finished = nx_service_instance_start_step(&instance);
        if (!cleanup_finished) {
            pause_ms(5);
        }
    }
    NX_CHECK(cleanup_finished);
    NX_CHECK(!instance.has_process);
    NX_CHECK(!nx_service_instance_job_pending(&instance));

    /* Keep the test runner leak-free even when the regression is present. */
    reap_test_child(&instance);
}

int main(void)
{
    test_reload_argument_rejection_is_atomic();
    test_reload_rejects_missing_service_without_dereference();
    test_forking_start_timeout_retains_process_until_reaped();
    return nx_test_result();
}
