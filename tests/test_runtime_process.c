#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>

#include <nx/capability.h>
#include <nx/runtime.h>

#include "test_util.h"

static bool wait_for_exit(const nx_process_handle *handle, nx_reap_result *result,
                          int32_t *exit_code)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return false;
    }
    const int64_t deadline =
        (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 + 3000;

    for (;;) {
        const nx_status status = nx_runtime_reap(handle, result, exit_code);
        if (status != NX_STATUS_OK) {
            return false;
        }
        if (*result != NX_REAP_RUNNING) {
            return true;
        }

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            return false;
        }
        const int64_t current =
            (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
        if (current >= deadline) {
            return false;
        }

        const struct timespec pause = {0, 1000000L};
        (void)nanosleep(&pause, nullptr);
    }
}

static nx_status spawn_argv(const char *const argv[], bool new_group,
                            uint64_t generation, nx_process_handle *handle,
                            int32_t *child_errno)
{
    const nx_spawn_config config = {
        .argv = argv,
        .envp = nullptr,
        .working_dir = nullptr,
        .new_process_group = new_group,
        .target_uid = -1,
        .target_gid = -1,
        .target_user = nullptr,
    };
    return nx_runtime_spawn(&config, generation, handle, child_errno);
}


static bool wait_for_exit_observable(const nx_process_handle *handle)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return false;
    }
    const int64_t deadline =
        (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 + 3000;

    for (;;) {
        siginfo_t info = {0};
        errno = 0;
        if (waitid(P_PID, (id_t)handle->pid, &info,
                   WEXITED | WNOHANG | WNOWAIT) == 0 &&
            info.si_pid == handle->pid) {
            return true;
        }
        if (errno != 0 && errno != EINTR) {
            return false;
        }
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            return false;
        }
        const int64_t current =
            (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
        if (current >= deadline) {
            return false;
        }
        const struct timespec pause = {0, 1000000L};
        (void)nanosleep(&pause, nullptr);
    }
}

static void test_reap_rejects_nonpositive_pid_without_consuming_child(void)
{
    const char *const argv[] = {"/bin/sh", "-c", "exit 29", nullptr};
    nx_process_handle handle = {0};
    int32_t child_errno = 0;
    NX_CHECK(spawn_argv(argv, false, 41, &handle, &child_errno) == NX_STATUS_OK);
    if (handle.pid <= 0 || !wait_for_exit_observable(&handle)) {
        NX_CHECK(false);
        return;
    }

    nx_process_handle invalid = handle;
    invalid.pid = 0;
    nx_reap_result result = NX_REAP_RUNNING;
    int32_t exit_code = -1;
    NX_CHECK(nx_runtime_reap(&invalid, &result, &exit_code) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_runtime_reap(&handle, &result, &exit_code) == NX_STATUS_OK);
    NX_CHECK(result == NX_REAP_EXITED);
    NX_CHECK(exit_code == 29);
}

static void test_reap_rejects_stale_identity_without_consuming_child(void)
{
    if (!nx_capabilities_get()->proc_starttime) {
        (void)fprintf(stderr,
                      "SKIP test_reap_rejects_stale_identity_without_consuming_child: "
                      "procfs starttime identity is unavailable\\n");
        return;
    }

    const char *const argv[] = {"/bin/sh", "-c", "exit 31", nullptr};
    nx_process_handle handle = {0};
    int32_t child_errno = 0;
    NX_CHECK(spawn_argv(argv, false, 43, &handle, &child_errno) == NX_STATUS_OK);
    if (handle.pid <= 0 || !wait_for_exit_observable(&handle)) {
        NX_CHECK(false);
        return;
    }

    nx_process_handle stale = handle;
    stale.start_ticks += 1;
    nx_reap_result result = NX_REAP_RUNNING;
    int32_t exit_code = -1;
    NX_CHECK(nx_runtime_reap(&stale, &result, &exit_code) ==
             NX_ERR_STALE_INSTANCE);
    NX_CHECK(nx_runtime_reap(&handle, &result, &exit_code) == NX_STATUS_OK);
    NX_CHECK(result == NX_REAP_EXITED);
    NX_CHECK(exit_code == 31);
}

static void test_spawn_and_reap_exit_code(void)
{
    const char *const argv[] = {"/bin/sh", "-c", "exit 23", nullptr};
    nx_process_handle handle = {0};
    int32_t child_errno = -1;

    NX_CHECK(spawn_argv(argv, false, 7, &handle, &child_errno) == NX_STATUS_OK);
    NX_CHECK(handle.pid > 0);
    NX_CHECK(handle.generation == 7);
    NX_CHECK(child_errno == 0);

    nx_reap_result result = NX_REAP_RUNNING;
    int32_t exit_code = -1;
    NX_CHECK(wait_for_exit(&handle, &result, &exit_code));
    NX_CHECK(result == NX_REAP_EXITED);
    NX_CHECK(exit_code == 23);
    NX_CHECK(!nx_runtime_is_alive(&handle));

    nx_reap_result repeated_result = NX_REAP_RUNNING;
    int32_t repeated_code = -1;
    NX_CHECK(nx_runtime_reap(&handle, &repeated_result, &repeated_code) ==
             NX_ERR_NO_SUCH_PROCESS);
    NX_CHECK(!nx_runtime_is_alive(&handle));
    NX_CHECK(nx_runtime_signal(&handle, SIGTERM) == NX_ERR_NO_SUCH_PROCESS);
}

static void test_exec_failure_reports_child_errno(void)
{
    const char *const argv[] = {"/definitely/not/a/real/executable", nullptr};
    nx_process_handle handle = {0};
    int32_t child_errno = 0;

    NX_CHECK(spawn_argv(argv, false, 1, &handle, &child_errno) == NX_ERR_EXEC_FAILED);
    NX_CHECK(child_errno == ENOENT);
}

static void test_signal_and_process_identity(void)
{
    const char *const argv[] = {"/bin/sleep", "30", nullptr};
    nx_process_handle handle = {0};
    int32_t child_errno = 0;

    NX_CHECK(spawn_argv(argv, false, 11, &handle, &child_errno) == NX_STATUS_OK);
    if (handle.pid <= 0) {
        return;
    }
    NX_CHECK(nx_runtime_is_alive(&handle));

    const nx_capabilities *capabilities = nx_capabilities_get();
    nx_process_handle stale = handle;
    stale.start_ticks += 1;
    if (capabilities->proc_starttime) {
        NX_CHECK(!nx_runtime_is_alive(&stale));
        NX_CHECK(nx_runtime_signal(&stale, SIGTERM) == NX_ERR_STALE_INSTANCE);
        NX_CHECK(nx_runtime_is_alive(&handle));
    } else {
        (void)fprintf(stderr,
                      "SKIP stale process identity assertions: "
                      "procfs starttime identity is unavailable\\n");
    }

    NX_CHECK(nx_runtime_signal(&handle, SIGTERM) == NX_STATUS_OK);
    nx_reap_result result = NX_REAP_RUNNING;
    int32_t exit_code = 0;
    NX_CHECK(wait_for_exit(&handle, &result, &exit_code));
    NX_CHECK(result == NX_REAP_SIGNALED);
    NX_CHECK(exit_code == SIGTERM);
    NX_CHECK(nx_runtime_signal(&handle, SIGTERM) == NX_ERR_NO_SUCH_PROCESS);
}

static void test_adopt_preserves_process_identity(void)
{
    const char *const argv[] = {"/bin/sleep", "30", nullptr};
    nx_process_handle child = {0};
    int32_t child_errno = 0;

    NX_CHECK(spawn_argv(argv, false, 3, &child, &child_errno) == NX_STATUS_OK);
    if (child.pid <= 0) {
        return;
    }

    nx_process_handle adopted = {0};
    NX_CHECK(nx_runtime_adopt(child.pid, 19, &adopted) == NX_STATUS_OK);
    NX_CHECK(adopted.pid == child.pid);
    NX_CHECK(adopted.start_ticks == child.start_ticks);
    NX_CHECK(adopted.generation == 19);
    NX_CHECK(nx_runtime_is_alive(&adopted));

    NX_CHECK(nx_runtime_signal(&adopted, SIGTERM) == NX_STATUS_OK);
    nx_reap_result result = NX_REAP_RUNNING;
    int32_t exit_code = 0;
    NX_CHECK(wait_for_exit(&child, &result, &exit_code));
    NX_CHECK(result == NX_REAP_SIGNALED);
}

static void test_process_group_signal(void)
{
    const char *const argv[] = {"/bin/sleep", "30", nullptr};
    nx_process_handle handle = {0};
    int32_t child_errno = 0;

    NX_CHECK(spawn_argv(argv, true, 5, &handle, &child_errno) == NX_STATUS_OK);
    if (handle.pid <= 0) {
        return;
    }

    NX_CHECK(nx_runtime_group_alive(handle.pid));
    NX_CHECK(nx_runtime_kill_group(handle.pid, SIGTERM) == NX_STATUS_OK);

    nx_reap_result result = NX_REAP_RUNNING;
    int32_t exit_code = 0;
    NX_CHECK(wait_for_exit(&handle, &result, &exit_code));
    NX_CHECK(result == NX_REAP_SIGNALED);
    NX_CHECK(!nx_runtime_group_alive(handle.pid));
    NX_CHECK(nx_runtime_kill_group(1, SIGKILL) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(!nx_runtime_group_alive(1));
}

static void test_spawn_argument_validation(void)
{
    const char *const argv[] = {"/bin/true", nullptr};
    const nx_spawn_config config = {
        .argv = argv,
        .envp = nullptr,
        .working_dir = nullptr,
        .new_process_group = false,
        .target_uid = -1,
        .target_gid = -1,
        .target_user = nullptr,
    };
    nx_process_handle handle = {0};

    NX_CHECK(nx_runtime_spawn(nullptr, 1, &handle, nullptr) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_runtime_spawn(&config, 0, &handle, nullptr) == NX_ERR_INVALID_ARGUMENT);

    const nx_spawn_config no_argv = {
        .argv = nullptr,
        .envp = nullptr,
        .working_dir = nullptr,
        .new_process_group = false,
        .target_uid = -1,
        .target_gid = -1,
        .target_user = nullptr,
    };
    NX_CHECK(nx_runtime_spawn(&no_argv, 1, &handle, nullptr) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_runtime_adopt(0, 1, &handle) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_runtime_adopt(1, 0, &handle) == NX_ERR_INVALID_ARGUMENT);
}

static void test_exec_environment_and_working_directory(void)
{
    char root[] = "/tmp/nx-runtime-env-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    const char *const argv[] = {
        "/bin/sh", "-c",
        "test \"$NX_TEST_VALUE\" = expected && printf ok > marker",
        nullptr,
    };
    const char *const envp[] = {"NX_TEST_VALUE=expected", nullptr};
    const nx_spawn_config config = {
        .argv = argv,
        .envp = envp,
        .working_dir = root,
        .new_process_group = false,
        .target_uid = -1,
        .target_gid = -1,
        .target_user = nullptr,
    };
    nx_process_handle handle = {0};
    int32_t child_errno = 0;
    NX_CHECK(nx_runtime_spawn(&config, 31, &handle, &child_errno) == NX_STATUS_OK);

    nx_reap_result result = NX_REAP_RUNNING;
    int32_t exit_code = -1;
    NX_CHECK(wait_for_exit(&handle, &result, &exit_code));
    NX_CHECK(result == NX_REAP_EXITED);
    NX_CHECK(exit_code == 0);

    char marker[192];
    (void)snprintf(marker, sizeof marker, "%s/marker", root);
    FILE *file = fopen(marker, "r");
    NX_CHECK(file != nullptr);
    if (file != nullptr) {
        char value[8] = {0};
        const size_t count = fread(value, 1, sizeof value - 1, file);
        (void)fclose(file);
        value[count] = '\0';
        NX_CHECK_STR(value, "ok");
    }

    NX_CHECK(unlink(marker) == 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_working_directory_failure_reports_errno(void)
{
    const char *const argv[] = {"/bin/true", nullptr};
    const nx_spawn_config config = {
        .argv = argv,
        .envp = nullptr,
        .working_dir = "/tmp/nx-directory-that-does-not-exist-7f3c",
        .new_process_group = false,
        .target_uid = -1,
        .target_gid = -1,
        .target_user = nullptr,
    };
    nx_process_handle handle = {0};
    int32_t child_errno = 0;
    NX_CHECK(nx_runtime_spawn(&config, 37, &handle, &child_errno) == NX_ERR_EXEC_FAILED);
    NX_CHECK(child_errno == ENOENT);
}

static void test_pidfile_parsing(void)
{
    char path[] = "/tmp/nx-pidfile-XXXXXX";
    const int fd = mkstemp(path);
    NX_CHECK(fd >= 0);
    if (fd < 0) {
        return;
    }

    const char valid[] = "12345\n";
    NX_CHECK(write(fd, valid, sizeof valid - 1) == (ssize_t)(sizeof valid - 1));
    NX_CHECK(close(fd) == 0);

    int pid = 0;
    NX_CHECK(nx_runtime_read_pidfile(path, &pid) == NX_STATUS_OK);
    NX_CHECK(pid == 12345);

    FILE *file = fopen(path, "w");
    NX_CHECK(file != nullptr);
    if (file != nullptr) {
        (void)fputs("123x\n", file);
        (void)fclose(file);
        NX_CHECK(nx_runtime_read_pidfile(path, &pid) == NX_ERR_INVALID_ARGUMENT);
    }

    file = fopen(path, "w");
    NX_CHECK(file != nullptr);
    if (file != nullptr) {
        (void)fputs("2147483648\n", file);
        (void)fclose(file);
        NX_CHECK(nx_runtime_read_pidfile(path, &pid) == NX_ERR_INVALID_ARGUMENT);
    }

    file = fopen(path, "w");
    NX_CHECK(file != nullptr);
    if (file != nullptr) {
        (void)fclose(file);
        NX_CHECK(nx_runtime_read_pidfile(path, &pid) == NX_ERR_INVALID_ARGUMENT);
    }

    NX_CHECK(unlink(path) == 0);
    NX_CHECK(nx_runtime_read_pidfile(path, &pid) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_runtime_read_pidfile(nullptr, &pid) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_runtime_read_pidfile(path, nullptr) == NX_ERR_INVALID_ARGUMENT);
}

int main(void)
{
    test_reap_rejects_nonpositive_pid_without_consuming_child();
    test_reap_rejects_stale_identity_without_consuming_child();
    test_spawn_and_reap_exit_code();
    test_exec_failure_reports_child_errno();
    test_signal_and_process_identity();
    test_adopt_preserves_process_identity();
    test_process_group_signal();
    test_spawn_argument_validation();
    test_exec_environment_and_working_directory();
    test_working_directory_failure_reports_errno();
    test_pidfile_parsing();
    return nx_test_result();
}
