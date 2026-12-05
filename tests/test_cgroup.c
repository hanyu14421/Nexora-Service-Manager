#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <nx/cgroup.h>

#include "test_util.h"

static void write_text(const char *path, const char *value)
{
    FILE *file = fopen(path, "w");
    NX_CHECK(file != nullptr);
    if (file == nullptr) {
        return;
    }
    (void)fputs(value, file);
    NX_CHECK(fclose(file) == 0);
}

static void expect_file_text(const char *path, const char *expected)
{
    char buffer[64] = {0};
    FILE *file = fopen(path, "r");
    NX_CHECK(file != nullptr);
    if (file == nullptr) {
        return;
    }
    const size_t count = fread(buffer, 1, sizeof buffer - 1, file);
    (void)fclose(file);
    buffer[count] = '\0';
    NX_CHECK_STR(buffer, expected);
}

static void test_create_attach_empty_and_destroy(void)
{
    char root[] = "/tmp/nx-cgroup-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);
    NX_CHECK(setenv("NX_CGROUP_ROOT", root, 1) == 0);

    char path[256] = {0};
    NX_CHECK(nx_cgroup_create("worker", path, sizeof path) == NX_STATUS_OK);
    NX_CHECK(strstr(path, "/nexora/worker") != nullptr);

    char procs[320];
    char kill_file[320];
    (void)snprintf(procs, sizeof procs, "%s/cgroup.procs", path);
    (void)snprintf(kill_file, sizeof kill_file, "%s/cgroup.kill", path);
    write_text(procs, "");

    NX_CHECK(nx_cgroup_empty(path));
    NX_CHECK(nx_cgroup_attach(path, (int)getpid()) == NX_STATUS_OK);
    NX_CHECK(!nx_cgroup_empty(path));

    char expected[32];
    (void)snprintf(expected, sizeof expected, "%d", (int)getpid());
    expect_file_text(procs, expected);

    write_text(procs, "");
    NX_CHECK(nx_cgroup_empty(path));

    write_text(kill_file, "");
    NX_CHECK(nx_cgroup_kill(path) == NX_STATUS_OK);
    expect_file_text(kill_file, "1");

    NX_CHECK(unlink(kill_file) == 0);
    NX_CHECK(unlink(procs) == 0);
    nx_cgroup_destroy(path);
    char base[256];
    (void)snprintf(base, sizeof base, "%s/nexora", root);
    NX_CHECK(rmdir(base) == 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_kill_fallback_on_empty_group(void)
{
    char root[] = "/tmp/nx-cgroup-fallback-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);
    NX_CHECK(setenv("NX_CGROUP_ROOT", root, 1) == 0);

    char path[256] = {0};
    NX_CHECK(nx_cgroup_create("empty", path, sizeof path) == NX_STATUS_OK);
    char procs[320];
    (void)snprintf(procs, sizeof procs, "%s/cgroup.procs", path);
    write_text(procs, "");

    NX_CHECK(nx_cgroup_kill(path) == NX_STATUS_OK);
    NX_CHECK(nx_cgroup_empty(path));

    NX_CHECK(unlink(procs) == 0);
    nx_cgroup_destroy(path);
    char base[256];
    (void)snprintf(base, sizeof base, "%s/nexora", root);
    NX_CHECK(rmdir(base) == 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_destroy_reports_retained_directory(void)
{
    char root[] = "/tmp/nx-cgroup-destroy-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);
    NX_CHECK(setenv("NX_CGROUP_ROOT", root, 1) == 0);

    char path[256] = {0};
    NX_CHECK(nx_cgroup_create("retained", path, sizeof path) == NX_STATUS_OK);
    char child[320];
    (void)snprintf(child, sizeof child, "%s/child", path);
    NX_CHECK(mkdir(child, 0700) == 0);

    /* rmdir cannot remove a non-empty cgroup; the Manager must keep the path
     * instead of forgetting a resource it still owns. */
    NX_CHECK(nx_cgroup_destroy(path) == NX_ERR_REAP_FAILED);
    NX_CHECK(rmdir(child) == 0);
    NX_CHECK(nx_cgroup_destroy(path) == NX_STATUS_OK);
    char base[256];
    (void)snprintf(base, sizeof base, "%s/nexora", root);
    NX_CHECK(rmdir(base) == 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_kill_once_fallback_and_membership_read_failure(void)
{
    char root[] = "/tmp/nx-cgroup-kill-once-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);
    NX_CHECK(setenv("NX_CGROUP_ROOT", root, 1) == 0);

    char path[256] = {0};
    NX_CHECK(nx_cgroup_create("retry", path, sizeof path) == NX_STATUS_OK);
    char procs[320];
    (void)snprintf(procs, sizeof procs, "%s/cgroup.procs", path);
    write_text(procs, "");

    /* With no cgroup.kill file, an empty readable membership file is a
     * successful one-shot sweep. */
    NX_CHECK(nx_cgroup_kill_once(path) == NX_STATUS_OK);
    NX_CHECK(nx_cgroup_empty(path));

    NX_CHECK(unlink(procs) == 0);
    /* Missing membership data is not evidence that the cgroup is empty. */
    NX_CHECK(nx_cgroup_kill_once(path) == NX_ERR_SIGNAL_FAILED);
    NX_CHECK(!nx_cgroup_empty(path));

    nx_cgroup_destroy(path);
    char base[256];
    (void)snprintf(base, sizeof base, "%s/nexora", root);
    NX_CHECK(rmdir(base) == 0);
    NX_CHECK(rmdir(root) == 0);
}


static void test_kill_once_enumerates_more_than_sixty_four_members(void)
{
    enum { MEMBER_COUNT = 70 };
    char root[] = "/tmp/nx-cgroup-many-XXXXXX";
    if (mkdtemp(root) == nullptr) {
        NX_CHECK(false);
        return;
    }
    if (setenv("NX_CGROUP_ROOT", root, 1) != 0) {
        NX_CHECK(false);
        (void)rmdir(root);
        return;
    }

    char path[256] = {0};
    if (nx_cgroup_create("many", path, sizeof path) != NX_STATUS_OK) {
        NX_CHECK(false);
        char failed_base[256];
        (void)snprintf(failed_base, sizeof failed_base, "%s/nexora", root);
        (void)rmdir(failed_base);
        (void)rmdir(root);
        return;
    }
    char procs[320];
    char kill_file[320];
    (void)snprintf(procs, sizeof procs, "%s/cgroup.procs", path);
    (void)snprintf(kill_file, sizeof kill_file, "%s/cgroup.kill", path);
    NX_CHECK(access(kill_file, F_OK) != 0);

    pid_t children[MEMBER_COUNT] = {0};
    size_t started = 0;
    for (; started < (size_t)MEMBER_COUNT; ++started) {
        const pid_t child = fork();
        if (child == 0) {
            for (;;) {
                (void)pause();
            }
        }
        NX_CHECK(child > 0);
        if (child < 0) {
            break;
        }
        children[started] = child;
    }

    bool sweep_ok = false;
    NX_CHECK(started == (size_t)MEMBER_COUNT);
    if (started == MEMBER_COUNT) {
        FILE *file = fopen(procs, "w");
        NX_CHECK(file != nullptr);
        if (file != nullptr) {
            for (size_t i = 0; i < (size_t)MEMBER_COUNT; ++i) {
                (void)fprintf(file, "%ld\n", (long)children[i]);
            }
            NX_CHECK(fclose(file) == 0);
            const nx_status swept = nx_cgroup_kill_once(path);
            NX_CHECK(swept == NX_STATUS_OK);
            sweep_ok = swept == NX_STATUS_OK;
        }
    }

    int statuses[MEMBER_COUNT] = {0};
    bool reaped[MEMBER_COUNT] = {false};
    size_t remaining = started;
    if (!sweep_ok) {
        for (size_t i = 0; i < started; ++i) {
            (void)kill(children[i], SIGKILL);
        }
    }
    for (unsigned attempt = 0; attempt < 200u && remaining != 0; ++attempt) {
        for (size_t i = 0; i < started; ++i) {
            if (reaped[i]) {
                continue;
            }
            const pid_t waited = waitpid(children[i], &statuses[i], WNOHANG);
            if (waited == children[i]) {
                reaped[i] = true;
                --remaining;
            } else if (waited < 0 && errno != EINTR) {
                NX_CHECK(false);
                reaped[i] = true;
                --remaining;
            }
        }
        if (remaining != 0) {
            const struct timespec pause = {0, 10 * 1000000L};
            (void)nanosleep(&pause, nullptr);
        }
    }

    for (size_t i = 0; i < started; ++i) {
        if (!reaped[i]) {
            NX_CHECK(false);
            (void)kill(children[i], SIGKILL);
            pid_t waited;
            do {
                waited = waitpid(children[i], &statuses[i], 0);
            } while (waited < 0 && errno == EINTR);
            NX_CHECK(waited == children[i]);
            reaped[i] = waited == children[i];
        }
        if (reaped[i] && sweep_ok) {
            NX_CHECK(WIFSIGNALED(statuses[i]) &&
                     WTERMSIG(statuses[i]) == SIGKILL);
        }
    }

    if (access(procs, F_OK) == 0) {
        NX_CHECK(unlink(procs) == 0);
    }
    NX_CHECK(nx_cgroup_destroy(path) == NX_STATUS_OK);
    char base[256];
    (void)snprintf(base, sizeof base, "%s/nexora", root);
    NX_CHECK(rmdir(base) == 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_cgroup_names_cannot_escape_the_managed_root(void)
{
    char root[] = "/tmp/nx-cgroup-path-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);
    NX_CHECK(setenv("NX_CGROUP_ROOT", root, 1) == 0);

    char path[384] = {0};
    NX_CHECK(nx_cgroup_create("../escape", path, sizeof path) == NX_ERR_INVALID_ARGUMENT);

    char escaped[320];
    (void)snprintf(escaped, sizeof escaped, "%s/escape", root);
    const bool escaped_exists = access(escaped, F_OK) == 0;
    NX_CHECK(!escaped_exists);
    if (escaped_exists) {
        NX_CHECK(rmdir(escaped) == 0);
    }

    NX_CHECK(nx_cgroup_create("nested/name", path, sizeof path) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_cgroup_create("/absolute", path, sizeof path) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_cgroup_create("..", path, sizeof path) == NX_ERR_INVALID_ARGUMENT);

    char base[256];
    (void)snprintf(base, sizeof base, "%s/nexora", root);
    if (access(base, F_OK) == 0) {
        NX_CHECK(rmdir(base) == 0);
    }
    NX_CHECK(rmdir(root) == 0);
}

static void test_preexisting_cgroup_is_not_claimed_or_removed(void)
{
    char root[] = "/tmp/nx-cgroup-owned-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);
    NX_CHECK(setenv("NX_CGROUP_ROOT", root, 1) == 0);

    char base[256];
    char existing[320];
    (void)snprintf(base, sizeof base, "%s/nexora", root);
    NX_CHECK(mkdir(base, 0755) == 0);
    (void)snprintf(existing, sizeof existing, "%s/preexisting", base);
    NX_CHECK(mkdir(existing, 0755) == 0);

    char returned[384] = {0};
    NX_CHECK(nx_cgroup_create("preexisting", returned, sizeof returned) ==
             NX_ERR_SIGNAL_FAILED);
    NX_CHECK(returned[0] == '\0');

    struct stat metadata;
    NX_CHECK(stat(existing, &metadata) == 0);

    NX_CHECK(rmdir(existing) == 0);
    NX_CHECK(rmdir(base) == 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_attach_requires_existing_control_file(void)
{
    char root[] = "/tmp/nx-cgroup-no-procs-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);
    NX_CHECK(setenv("NX_CGROUP_ROOT", root, 1) == 0);

    char path[256] = {0};
    NX_CHECK(nx_cgroup_create("missing-procs", path, sizeof path) == NX_STATUS_OK);
    NX_CHECK(nx_cgroup_attach(path, (int)getpid()) == NX_ERR_SIGNAL_FAILED);
    NX_CHECK(!nx_cgroup_empty(path));

    nx_cgroup_destroy(path);
    char base[256];
    (void)snprintf(base, sizeof base, "%s/nexora", root);
    NX_CHECK(rmdir(base) == 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_invalid_arguments(void)
{
    char root[] = "/tmp/nx-cgroup-invalid-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);
    NX_CHECK(setenv("NX_CGROUP_ROOT", root, 1) == 0);

    char path[8] = {0};
    NX_CHECK(nx_cgroup_create(nullptr, path, sizeof path) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_cgroup_create("", path, sizeof path) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_cgroup_create("small", path, 1) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_cgroup_create("worker", nullptr, 8) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_cgroup_attach(nullptr, 1) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_cgroup_attach("/tmp/unused", 0) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_cgroup_kill(nullptr) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_cgroup_empty(nullptr));
    nx_cgroup_destroy(nullptr);

    char base[256];
    (void)snprintf(base, sizeof base, "%s/nexora", root);
    NX_CHECK(rmdir(base) == 0);
    NX_CHECK(rmdir(root) == 0);
}

int main(void)
{
    test_destroy_reports_retained_directory();
    test_create_attach_empty_and_destroy();
    test_kill_fallback_on_empty_group();
    test_kill_once_fallback_and_membership_read_failure();
    test_kill_once_enumerates_more_than_sixty_four_members();
    test_invalid_arguments();
    test_preexisting_cgroup_is_not_claimed_or_removed();
    test_cgroup_names_cannot_escape_the_managed_root();
    test_attach_requires_existing_control_file();
    return nx_test_result();
}
