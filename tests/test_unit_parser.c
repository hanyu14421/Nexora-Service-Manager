#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nx/unit.h>

#include "test_util.h"

static char test_root[128];

static int write_file(const char *path, const char *content)
{
    FILE *file = fopen(path, "w");
    if (file == nullptr) {
        return -1;
    }
    const size_t length = strlen(content);
    const int ok = fwrite(content, 1, length, file) == length;
    (void)fclose(file);
    return ok ? 0 : -1;
}

static void test_valid_service(void)
{
    char path[192];
    (void)snprintf(path, sizeof(path), "%s/worker.service", test_root);
    const char *content =
        "[Unit]\n"
        "Description=Worker\n"
        "Requires=base\n"
        "Wants=metrics\n"
        "After=base\n"
        "Before=guard\n"
        "\n"
        "[Service]\n"
        "Type=simple\n"
        "ExecStart=/bin/sleep 5\n"
        "Restart=on-failure\n"
        "Environment=A=1 B=2\n"
        "TimeoutStartSec=1s\n"
        "KillMode=mixed\n";
    NX_CHECK(write_file(path, content) == 0);

    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    char error[256] = {0};
    NX_CHECK(nx_unit_parse_service_file(&registry, path, error, sizeof(error)) == NX_STATUS_OK);
    NX_CHECK(registry.count == 1);
    const nx_unit_definition *def = &registry.units[0].definition;
    NX_CHECK_STR(def->name, "worker");
    NX_CHECK_STR(def->description, "Worker");
    NX_CHECK(def->type == NX_SVC_TYPE_SIMPLE);
    NX_CHECK(def->exec_start.argc == 2);
    NX_CHECK_STR(def->exec_start.argv[0], "/bin/sleep");
    NX_CHECK_STR(def->exec_start.argv[1], "5");
    NX_CHECK(def->restart_policy == NX_RESTART_ON_FAILURE);
    NX_CHECK(def->envc == 2);
    NX_CHECK_STR(def->env[0], "A=1");
    NX_CHECK(def->requires_count == 1);
    NX_CHECK_STR(def->requires_names[0], "base");
    NX_CHECK(def->wants_count == 1);
    NX_CHECK(def->after_count == 1);
    NX_CHECK(def->before_count == 1);
    NX_CHECK(def->kill_mode == NX_KILL_MIXED);
}

static void test_rejects(void)
{
    const char *bad_cases[] = {
        "[Service]\nType=simple\n",
        "[Service]\nType=magic\nExecStart=/bin/true\n",
        "[Service]\nExecStart=relative\n",
        "[Unit]\nUnknown=1\n[Service]\nExecStart=/bin/true\n",
        "[Service]\nExecStart=/bin/true\nKillMode=neighbourhood\n",
    };
    for (size_t i = 0; i < sizeof(bad_cases) / sizeof(bad_cases[0]); ++i) {
        char path[192];
        (void)snprintf(path, sizeof(path), "%s/bad%zu.service", test_root, i);
        NX_CHECK(write_file(path, bad_cases[i]) == 0);
        nx_unit_registry registry;
        nx_unit_registry_init(&registry);
        char error[256] = {0};
        NX_CHECK(nx_unit_parse_service_file(&registry, path, error, sizeof(error)) != NX_STATUS_OK);
        NX_CHECK(registry.count == 0);
        NX_CHECK(error[0] != '\0');
    }
}

static void test_atomic_directory(void)
{
    char dir[160];
    (void)snprintf(dir, sizeof(dir), "%s/atomic", test_root);
    NX_CHECK(mkdir(dir, 0700) == 0);

    char good[192];
    char bad[192];
    (void)snprintf(good, sizeof(good), "%s/good.service", dir);
    (void)snprintf(bad, sizeof(bad), "%s/bad.service", dir);
    NX_CHECK(write_file(good, "[Service]\nExecStart=/bin/true\n") == 0);
    NX_CHECK(write_file(bad, "[Service]\nExecStart=no-absolute-path\n") == 0);

    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    char error[256] = {0};
    NX_CHECK(nx_unit_load_path(&registry, dir, error, sizeof(error)) != NX_STATUS_OK);
    NX_CHECK(registry.count == 0);
    NX_CHECK(error[0] != '\0');

    NX_CHECK(unlink(bad) == 0);
    nx_unit_registry_init(&registry);
    NX_CHECK(nx_unit_load_path(&registry, dir, error, sizeof(error)) == NX_STATUS_OK);
    NX_CHECK(registry.count == 1);
    NX_CHECK_STR(registry.units[0].definition.name, "good");
}

int main(void)
{
    (void)snprintf(test_root, sizeof(test_root), "/tmp/nx-parser-XXXXXX");
    NX_CHECK(mkdtemp(test_root) != nullptr);

    test_valid_service();
    test_rejects();
    test_atomic_directory();

    char command[192];
    (void)snprintf(command, sizeof(command), "rm -rf '%s'", test_root);
    NX_CHECK(system(command) == 0);
    return nx_test_result();
}
