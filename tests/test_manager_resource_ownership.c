#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nx/control.h>
#include <nx/runtime.h>

#include "../src/manager/orchestrate_internal.h"
#include "manager_arbitration_support.h"
#include "support/fake_runtime.h"

static const char *const hook_argv[] = {"/fake/hook", nullptr};
static const nx_spawn_config hook_command = {
    .argv = hook_argv,
    .target_uid = -1,
    .target_gid = -1,
};
static const char *const group_argv[] = {"/fake/group", nullptr};
static const nx_spawn_config group_command = {
    .argv = group_argv,
    .new_process_group = true,
    .target_uid = -1,
    .target_gid = -1,
};

static bool install_unreaped_hook(nx_unit *unit, nx_process_handle *saved)
{
    int32_t child_errno = 0;
    nx_fake_runtime_reset();
    if (nx_runtime_spawn(&hook_command, 1, &unit->instance.hook, &child_errno) !=
        NX_STATUS_OK) {
        return false;
    }
    unit->instance.hook_active = true;
    *saved = unit->instance.hook;
    nx_fake_runtime_hold_reap_after_signal(true);
    return true;
}

static void test_reset_failed_preserves_unreaped_hook_ownership(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "failed");
    nx_unit *unit = ma_unit_of(&control, "failed");

    NX_CHECK(nx_service_apply(&unit->service, NX_EVENT_START_REQUESTED, 0) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&unit->service, NX_EVENT_START_FAILED, 17) == NX_STATUS_OK);
    NX_CHECK(nx_service_apply(&unit->service, NX_EVENT_CLEANUP_COMPLETED, 0) == NX_STATUS_OK);
    NX_CHECK(unit->service.current == NX_SERVICE_FAILED);
    NX_CHECK(!unit->service.cleanup_pending);

    nx_process_handle saved;
    NX_CHECK(install_unreaped_hook(unit, &saved));
    const uint64_t generation = unit->instance.generation_counter;

    const nx_status status = nx_manager_reset_failed(&control, unit);
    NX_CHECK(status == NX_ERR_CLEANUP_PENDING);
    NX_CHECK(unit->service.current == NX_SERVICE_FAILED);
    NX_CHECK(unit->instance.hook_active);
    NX_CHECK(unit->instance.hook.pid == saved.pid);
    NX_CHECK(unit->instance.generation_counter == generation);
}

static bool make_reload_directory(char *directory, size_t cap)
{
    char pattern[] = "/tmp/nx-resource-reload-XXXXXX";
    char *created = mkdtemp(pattern);
    if (created == nullptr || strlen(created) >= cap) {
        return false;
    }
    (void)snprintf(directory, cap, "%s", created);
    char path[256];
    (void)snprintf(path, sizeof path, "%s/replacement.service", directory);
    FILE *file = fopen(path, "w");
    if (file == nullptr) {
        return false;
    }
    (void)fputs("[Service]\nType=simple\nExecStart=/bin/true\n", file);
    return fclose(file) == 0;
}

static void test_cgroup_release_keeps_path_on_destroy_failure(void)
{
    char root[] = "/tmp/nx-cgroup-release-XXXXXX";
    NX_CHECK(mkdtemp(root) != nullptr);

    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "cgroup-owned");
    nx_unit *unit = ma_unit_of(&control, "cgroup-owned");

    char path[128];
    (void)snprintf(path, sizeof path, "%s/group", root);
    NX_CHECK(mkdir(path, 0700) == 0);
    char procs[160];
    (void)snprintf(procs, sizeof procs, "%s/cgroup.procs", path);
    FILE *file = fopen(procs, "w");
    NX_CHECK(file != nullptr);
    if (file == nullptr) {
        (void)rmdir(path);
        (void)rmdir(root);
        return;
    }
    NX_CHECK(fclose(file) == 0);
    char child[160];
    (void)snprintf(child, sizeof child, "%s/child", path);
    NX_CHECK(mkdir(child, 0700) == 0);
    (void)snprintf(unit->cgroup_path, sizeof unit->cgroup_path, "%s", path);
    unit->cgroup_attached = true;

    NX_CHECK(!nx_orch_cgroup_release(unit, "test-release"));
    NX_CHECK_STR(unit->cgroup_path, path);
    NX_CHECK(!unit->cgroup_attached);
    NX_CHECK_STR(unit->degrade, "cgroup-release");

    NX_CHECK(rmdir(child) == 0);
    NX_CHECK(unlink(procs) == 0);
    NX_CHECK(rmdir(path) == 0);
    NX_CHECK(rmdir(root) == 0);
}

static void test_daemon_reload_does_not_drop_stopped_unit_hook(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "owned");
    nx_unit *unit = ma_unit_of(&control, "owned");
    unit->service.current = NX_SERVICE_STOPPED;

    nx_process_handle saved;
    NX_CHECK(install_unreaped_hook(unit, &saved));

    char directory[128] = {0};
    NX_CHECK(make_reload_directory(directory, sizeof directory));
    if (directory[0] == '\0') {
        return;
    }
    (void)snprintf(control.unit_source, sizeof control.unit_source, "%s", directory);
    control.unit_source_is_dir = true;

    char summary[128] = {0};
    char error[128] = {0};
    const nx_status status = nx_manager_daemon_reload(
        &control, summary, sizeof summary, error, sizeof error);
    NX_CHECK(status == NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(nx_unit_find(&control.registry, "owned") != nullptr);
    NX_CHECK(control.registry.count == 1);

    nx_reap_result reap = NX_REAP_EXITED;
    int32_t code = 0;
    NX_CHECK(nx_runtime_reap(&saved, &reap, &code) == NX_STATUS_OK);
    NX_CHECK(reap == NX_REAP_RUNNING);

    char path[256];
    (void)snprintf(path, sizeof path, "%s/replacement.service", directory);
    (void)unlink(path);
    (void)rmdir(directory);
}


static void test_daemon_reload_does_not_drop_stopped_unit_process_group(void)
{
    nx_manager_control control;
    nx_manager_control_init(&control);
    ma_add_unit(&control, "group-owned");
    nx_unit *unit = ma_unit_of(&control, "group-owned");
    unit->service.current = NX_SERVICE_STOPPED;

    nx_fake_runtime_reset();
    nx_process_handle saved;
    int32_t child_errno = 0;
    NX_CHECK(nx_runtime_spawn(&group_command, 1, &saved, &child_errno) == NX_STATUS_OK);
    unit->instance.pgid = saved.pid;
    NX_CHECK(nx_runtime_group_alive(saved.pid));

    char pattern[] = "/tmp/nx-resource-group-reload-XXXXXX";
    char *directory = mkdtemp(pattern);
    NX_CHECK(directory != nullptr);
    if (directory == nullptr) {
        return;
    }
    char path[256];
    (void)snprintf(path, sizeof path, "%s/replacement.service", directory);
    FILE *file = fopen(path, "w");
    NX_CHECK(file != nullptr);
    if (file == nullptr) {
        (void)rmdir(directory);
        return;
    }
    (void)fputs("[Service]\nType=simple\nExecStart=/bin/true\n", file);
    NX_CHECK(fclose(file) == 0);
    (void)snprintf(control.unit_source, sizeof control.unit_source, "%s", directory);
    control.unit_source_is_dir = true;

    char summary[128] = {0};
    char error[128] = {0};
    const nx_status status = nx_manager_daemon_reload(
        &control, summary, sizeof summary, error, sizeof error);
    NX_CHECK(status == NX_ERR_ILLEGAL_TRANSITION);
    NX_CHECK(nx_unit_find(&control.registry, "group-owned") != nullptr);
    NX_CHECK(nx_runtime_group_alive(saved.pid));

    (void)unlink(path);
    (void)rmdir(directory);
}

int main(void)
{
    test_reset_failed_preserves_unreaped_hook_ownership();
    test_cgroup_release_keeps_path_on_destroy_failure();
    test_daemon_reload_does_not_drop_stopped_unit_hook();
    test_daemon_reload_does_not_drop_stopped_unit_process_group();
    return nx_test_result();
}
