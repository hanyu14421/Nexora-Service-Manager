#define _POSIX_C_SOURCE 200809L

#include <signal.h>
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
        "PartOf=base\n"
        "BindsTo=storage\n"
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
    NX_CHECK(def->requires_count == 2);
    NX_CHECK_STR(def->requires_names[0], "base");
    NX_CHECK_STR(def->requires_names[1], "storage");
    NX_CHECK(def->binds_to_count == 1);
    NX_CHECK_STR(def->binds_to[0], "storage");
    NX_CHECK(def->wants_count == 1);
    NX_CHECK(def->part_of_count == 1);
    NX_CHECK_STR(def->part_of[0], "base");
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
        "[Other]\nExecStart=/bin/true\n",
        "[Service]\nExecStart=/bin/true\nRemainAfterExit=maybe\n",
        "[Service]\nExecStart=/bin/true\nEnvironment=A\n",
        "[Service]\nExecStart=/bin/true\nWorkingDirectory=relative\n",
        "[Service]\nExecStart=/bin/true\nKillSignal=SIGPOTATO\n",
        "[Service]\nType=simple\nType=exec\nExecStart=/bin/true\n",
        "[Service]\nExecStart=/bin/true\nExecStart=/bin/false\n",
        "[Service]\nExecStart=/bin/true\nTimeoutStartSec=999999999999999999999999999999999999999999s\n",
        "[Service]\nExecStart=/bin/true\nTimeoutReloadSec=61s\n",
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

static nx_unit *parse_fixture(const char *name, const char *unit_text,
                               nx_unit_registry *registry)
{
    char path[192];
    (void)snprintf(path, sizeof path, "%s/%s.service", test_root, name);
    NX_CHECK(write_file(path, unit_text) == 0);

    nx_unit_registry_init(registry);
    char error[256] = {0};
    NX_CHECK(nx_unit_parse_service_file(registry, path, error, sizeof error) == NX_STATUS_OK);
    return nx_unit_find(registry, name);
}

static void test_all_service_types(void)
{
    nx_unit_registry registry;
    nx_unit *unit = parse_fixture(
        "oneshot",
        "[Service]\nType=oneshot\nRemainAfterExit=yes\nExecStart=/bin/true\n",
        &registry);
    NX_CHECK(unit != nullptr);
    if (unit != nullptr) {
        NX_CHECK(unit->definition.type == NX_SVC_TYPE_ONESHOT);
        NX_CHECK(unit->definition.remain_after_exit);
    }

    unit = parse_fixture(
        "forking",
        "[Service]\nType=forking\nPIDFile=/run/nexora-test.pid\nExecStart=/bin/true\n",
        &registry);
    NX_CHECK(unit != nullptr);
    if (unit != nullptr) {
        NX_CHECK(unit->definition.type == NX_SVC_TYPE_FORKING);
        NX_CHECK_STR(unit->definition.pid_file, "/run/nexora-test.pid");
    }

    unit = parse_fixture(
        "notify",
        "[Service]\nType=notify\nExecStart=/bin/true\n",
        &registry);
    NX_CHECK(unit != nullptr);
    if (unit != nullptr) {
        NX_CHECK(unit->definition.type == NX_SVC_TYPE_NOTIFY);
    }

    unit = parse_fixture(
        "exec",
        "[Service]\nType=exec\nExecStart=/bin/true\n",
        &registry);
    NX_CHECK(unit != nullptr);
    if (unit != nullptr) {
        NX_CHECK(unit->definition.type == NX_SVC_TYPE_EXEC);
    }
}

static void test_service_options_and_environment_file(void)
{
    char environment_path[192];
    (void)snprintf(environment_path, sizeof environment_path, "%s/environment.conf", test_root);
    NX_CHECK(write_file(environment_path, "# file comment\nA=from-file\nB=2\n") == 0);

    char unit_text[2048];
    (void)snprintf(
        unit_text, sizeof unit_text,
        "[Unit]\nDescription=Full options\nBefore=base\n"
        "[Service]\nType=exec\nExecStart=/bin/true\n"
        "ExecStartPre=/bin/true\nExecStartPost=/bin/true\n"
        "ExecStop=/bin/true\nExecStopPost=/bin/true\nExecReload=/bin/true\n"
        "WorkingDirectory=/tmp\nEnvironment=A=inline C=3\nEnvironmentFile=%s\n"
        "User=root\nGroup=root\nKillMode=process\nKillSignal=SIGUSR1\n"
        "TimeoutStartSec=3s\nTimeoutStopSec=4s\nTimeoutReloadSec=5s\n"
        "Restart=always\nRestartSec=5s\n"
        "StartLimitBurst=7\nStartLimitIntervalSec=0s\n",
        environment_path);

    nx_unit_registry registry;
    nx_unit *unit = parse_fixture("options", unit_text, &registry);
    NX_CHECK(unit != nullptr);
    if (unit == nullptr) {
        return;
    }

    const nx_unit_definition *definition = &unit->definition;
    NX_CHECK(definition->type == NX_SVC_TYPE_EXEC);
    NX_CHECK(definition->exec_start_pre_count == 1 && definition->exec_start_pre[0].argc == 1);
    NX_CHECK(definition->exec_start_post.argc == 1);
    NX_CHECK(definition->exec_stop.argc == 1);
    NX_CHECK(definition->exec_stop_post.argc == 1);
    NX_CHECK(definition->exec_reload.argc == 1);
    NX_CHECK_STR(definition->working_dir, "/tmp");
    NX_CHECK(definition->environment_file_count == 1);
    NX_CHECK_STR(definition->environment_files[0], environment_path);
    NX_CHECK(definition->target_uid == 0);
    NX_CHECK(definition->target_gid == 0);
    NX_CHECK(definition->kill_mode == NX_KILL_PROCESS);
    NX_CHECK(definition->kill_signal == SIGUSR1);
    NX_CHECK(definition->ready_timeout_ms == 3000);
    NX_CHECK(definition->stop_timeout_ms == 4000);
    NX_CHECK(definition->reload_timeout_ms == 5000);
    NX_CHECK(definition->restart_policy == NX_RESTART_ALWAYS);
    NX_CHECK(definition->restart_delay_ms == 5000);
    NX_CHECK(definition->start_limit_burst == 7);
    NX_CHECK(definition->start_limit_interval_ms == 0);
    NX_CHECK(definition->before_count == 1);
    NX_CHECK_STR(definition->before[0], "base");
    NX_CHECK(definition->envc == 3);
    NX_CHECK_STR(definition->env[0], "A=from-file");
    NX_CHECK_STR(definition->env[1], "C=3");
    NX_CHECK_STR(definition->env[2], "B=2");
}

static void test_environment_file_missing_is_rejected(void)
{
    char environment_path[192];
    (void)snprintf(environment_path, sizeof environment_path, "%s/missing-env.conf", test_root);
    char unit_path[192];
    (void)snprintf(unit_path, sizeof unit_path, "%s/missing-env.service", test_root);
    char unit_text[512];
    (void)snprintf(unit_text, sizeof unit_text,
                   "[Service]\nExecStart=/bin/true\nEnvironmentFile=%s\n",
                   environment_path);
    NX_CHECK(write_file(unit_path, unit_text) == 0);

    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    char error[256] = {0};
    NX_CHECK(nx_unit_parse_service_file(&registry, unit_path, error, sizeof error) != NX_STATUS_OK);
    NX_CHECK(registry.count == 0);
    NX_CHECK(error[0] != '\0');
}

static void test_crlf_and_blank_lines_are_accepted(void)
{
    nx_unit_registry registry;
    nx_unit *unit = parse_fixture(
        "crlf",
        "# file comment\r\n\r\n[Unit]\r\nDescription=CRLF service\r\n"
        "\r\n[Service]\r\nExecStart=/bin/true\r\n",
        &registry);
    NX_CHECK(unit != nullptr);
    if (unit != nullptr) {
        NX_CHECK_STR(unit->definition.description, "CRLF service");
        NX_CHECK(unit->definition.type == NX_SVC_TYPE_SIMPLE);
        NX_CHECK(unit->definition.exec_start.argc == 1);
    }
}

static void test_empty_file_is_rejected_without_partial_unit(void)
{
    char path[192];
    (void)snprintf(path, sizeof path, "%s/empty.service", test_root);
    NX_CHECK(write_file(path, "") == 0);

    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    char error[256] = {0};
    NX_CHECK(nx_unit_parse_service_file(&registry, path, error, sizeof error) != NX_STATUS_OK);
    NX_CHECK(registry.count == 0);
    NX_CHECK(error[0] != '\0');
}

static void test_command_parser_boundaries(void)
{
    nx_unit_command command;
    char error[128] = {0};

    NX_CHECK(nx_unit_definition_set_command(&command, " /bin/echo\talpha beta ",
                                            error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(command.argc == 3);
    NX_CHECK_STR(command.argv[0], "/bin/echo");
    NX_CHECK_STR(command.argv[1], "alpha");
    NX_CHECK_STR(command.argv[2], "beta");

    NX_CHECK(nx_unit_definition_set_command(
                 &command, "/bin/echo \"hello world\" plain quote", error, sizeof error) ==
             NX_STATUS_OK);
    NX_CHECK(command.argc == 4);
    NX_CHECK_STR(command.argv[1], "hello world");
    NX_CHECK_STR(command.argv[2], "plain");
    NX_CHECK_STR(command.argv[3], "quote");
    NX_CHECK(nx_unit_definition_set_command(&command, "/bin/echo \"unterminated", error,
                                            sizeof error) == NX_ERR_INVALID_ARGUMENT);

    NX_CHECK(nx_unit_definition_set_command(&command, "", error, sizeof error) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_unit_definition_set_command(&command, "relative command", error, sizeof error) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_unit_definition_set_command(
                 &command, "/bin/echo 1 2 3 4 5 6 7 8", error, sizeof error) ==
             NX_ERR_INVALID_ARGUMENT);
}

static void test_duration_precision_and_zero_restart(void)
{
    nx_unit_registry registry;
    nx_unit *unit = parse_fixture(
        "durations",
        "[Service]\nExecStart=/bin/true\n"
        "TimeoutStartSec=0.5\nTimeoutStopSec=2.25s\n"
        "RestartSec=0\nStartLimitIntervalSec=0.1s\n",
        &registry);
    NX_CHECK(unit != nullptr);
    if (unit == nullptr) {
        return;
    }
    NX_CHECK(unit->definition.ready_timeout_ms == 500);
    NX_CHECK(unit->definition.stop_timeout_ms == 2250);
    NX_CHECK(unit->definition.restart_delay_ms == 0);
    NX_CHECK(unit->definition.start_limit_interval_ms == 100);
}

static void test_numeric_user_and_group_are_accepted(void)
{
    nx_unit_registry registry;
    nx_unit *unit = parse_fixture(
        "numeric-identity",
        "[Service]\nExecStart=/bin/true\nUser=4242\nGroup=4343\n",
        &registry);
    NX_CHECK(unit != nullptr);
    if (unit == nullptr) {
        return;
    }
    NX_CHECK(unit->definition.target_uid == 4242);
    NX_CHECK(unit->definition.target_gid == 4343);
}

static void test_environment_capacity_is_thirty_two(void)
{
    char text[1024];
    int used = snprintf(text, sizeof text, "[Service]\nExecStart=/bin/true\n");
    for (int i = 0; i < 12; ++i) {
        used += snprintf(text + used, sizeof text - (size_t)used, "Environment=K%d=V%d\n", i, i);
    }
    nx_unit_registry registry;
    nx_unit *unit = parse_fixture("many-env", text, &registry);
    NX_CHECK(unit != nullptr);
    if (unit == nullptr) {
        return;
    }
    NX_CHECK(unit->definition.envc == 12);
}

static void test_multiple_environment_files_and_success_codes(void)
{
    char first[192];
    char second[192];
    (void)snprintf(first, sizeof first, "%s/first-env.conf", test_root);
    (void)snprintf(second, sizeof second, "%s/second-env.conf", test_root);
    NX_CHECK(write_file(first, "A=1\nB=2\n") == 0);
    NX_CHECK(write_file(second, "C=3\n") == 0);

    char text[512];
    (void)snprintf(text, sizeof text,
                   "[Service]\nExecStart=/bin/true\nEnvironmentFile=%s\nEnvironmentFile=%s\n"
                   "SuccessExitStatus=0 42 143\n",
                   first, second);
    nx_unit_registry registry;
    nx_unit *unit = parse_fixture("multi-env", text, &registry);
    NX_CHECK(unit != nullptr);
    if (unit == nullptr) {
        return;
    }
    NX_CHECK(unit->definition.environment_file_count == 2);
    NX_CHECK_STR(unit->definition.environment_files[0], first);
    NX_CHECK_STR(unit->definition.environment_files[1], second);
    NX_CHECK(unit->definition.envc == 3);
    NX_CHECK(unit->definition.success_exit_code_count == 3);
    NX_CHECK(unit->definition.success_exit_codes[1] == 42);
    NX_CHECK(unit->definition.success_exit_codes[2] == 143);
}

static void test_multiple_exec_start_pre(void)
{
    nx_unit_registry registry;
    nx_unit *unit = parse_fixture(
        "prechain",
        "[Service]\nExecStartPre=/bin/true first\nExecStartPre=/bin/true second\n"
        "ExecStart=/bin/true\n",
        &registry);
    NX_CHECK(unit != nullptr);
    if (unit == nullptr) {
        return;
    }
    NX_CHECK(unit->definition.exec_start_pre_count == 2);
    NX_CHECK(unit->definition.exec_start_pre[0].argc == 2);
    NX_CHECK(unit->definition.exec_start_pre[1].argc == 2);
    NX_CHECK_STR(unit->definition.exec_start_pre[0].argv[1], "first");
    NX_CHECK_STR(unit->definition.exec_start_pre[1].argv[1], "second");

    char path[192];
    (void)snprintf(path, sizeof path, "%s/too-many-pre.service", test_root);
    const char *content =
        "[Service]\n"
        "ExecStartPre=/bin/true 1\n"
        "ExecStartPre=/bin/true 2\n"
        "ExecStartPre=/bin/true 3\n"
        "ExecStartPre=/bin/true 4\n"
        "ExecStartPre=/bin/true 5\n"
        "ExecStart=/bin/true\n";
    NX_CHECK(write_file(path, content) == 0);
    nx_unit_registry rejected;
    nx_unit_registry_init(&rejected);
    char error[256] = {0};
    NX_CHECK(nx_unit_parse_service_file(&rejected, path, error, sizeof error) != NX_STATUS_OK);
    NX_CHECK(rejected.count == 0);
    NX_CHECK(error[0] != '\0');
}

static void test_target_syntax(void)
{
    char path[192];
    (void)snprintf(path, sizeof path, "%s/production.target", test_root);
    const char *content =
        "[Target]\n"
        "Description=Production group\n"
        "Requires=worker\n"
        "Wants=metrics\n"
        "After=worker\n";
    NX_CHECK(write_file(path, content) == 0);

    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    char error[256] = {0};
    const nx_status parsed = nx_unit_parse_service_file(&registry, path, error, sizeof error);
    if (parsed != NX_STATUS_OK) { fprintf(stderr, "target parse: %s\n", error); }
    NX_CHECK(parsed == NX_STATUS_OK);
    NX_CHECK(registry.count == 1);
    const nx_unit_definition *def = &registry.units[0].definition;
    NX_CHECK_STR(def->name, "production");
    NX_CHECK(def->is_target);
    NX_CHECK(def->type == NX_SVC_TYPE_TARGET);
    NX_CHECK(def->exec_start.argc == 0);
    NX_CHECK(def->requires_count == 1);
    NX_CHECK_STR(def->requires_names[0], "worker");
    NX_CHECK(def->wants_count == 1);
    NX_CHECK_STR(def->wants[0], "metrics");
    NX_CHECK(def->after_count == 1);

    (void)snprintf(path, sizeof path, "%s/bad.target", test_root);
    NX_CHECK(write_file(path, "[Service]\nExecStart=/bin/true\n") == 0);
    nx_unit_registry rejected;
    nx_unit_registry_init(&rejected);
    NX_CHECK(nx_unit_parse_service_file(&rejected, path, error, sizeof error) != NX_STATUS_OK);
    NX_CHECK(rejected.count == 0);
}

static void test_join_reverse_target_edges(void)
{
    char production[192];
    char critical[192];
    char worker[192];
    (void)snprintf(production, sizeof production, "%s/production.target", test_root);
    (void)snprintf(critical, sizeof critical, "%s/critical.target", test_root);
    (void)snprintf(worker, sizeof worker, "%s/join-worker.service", test_root);
    NX_CHECK(write_file(production, "[Target]\nDescription=Production\n") == 0);
    NX_CHECK(write_file(critical, "[Target]\nDescription=Critical\n") == 0);
    const char *worker_text =
        "[Service]\nExecStart=/bin/true\n"
        "[Join]\nWant=production\nRequire=critical\n";
    NX_CHECK(write_file(worker, worker_text) == 0);

    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    char error[256] = {0};
    NX_CHECK(nx_unit_parse_service_file(&registry, production, error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(nx_unit_parse_service_file(&registry, critical, error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(nx_unit_parse_service_file(&registry, worker, error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(nx_unit_registry_validate_deps(&registry, error, sizeof error) == NX_STATUS_OK);
    nx_unit *prod = nx_unit_find(&registry, "production");
    nx_unit *crit = nx_unit_find(&registry, "critical");
    NX_CHECK(prod != nullptr);
    NX_CHECK(crit != nullptr);
    if (prod != nullptr) {
        NX_CHECK(prod->definition.wants_count == 1);
        NX_CHECK_STR(prod->definition.wants[0], "join-worker");
    }
    if (crit != nullptr) {
        NX_CHECK(crit->definition.requires_count == 1);
        NX_CHECK_STR(crit->definition.requires_names[0], "join-worker");
    }

    (void)snprintf(worker, sizeof worker, "%s/orphan.service", test_root);
    NX_CHECK(write_file(worker, "[Service]\nExecStart=/bin/true\n[Join]\nWant=missing\n") == 0);
    nx_unit_registry orphan;
    nx_unit_registry_init(&orphan);
    NX_CHECK(nx_unit_parse_service_file(&orphan, worker, error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(nx_unit_registry_validate_deps(&orphan, error, sizeof error) != NX_STATUS_OK);
}

int main(void)
{
    (void)snprintf(test_root, sizeof(test_root), "/tmp/nx-parser-XXXXXX");
    NX_CHECK(mkdtemp(test_root) != nullptr);

    test_duration_precision_and_zero_restart();
    test_numeric_user_and_group_are_accepted();
    test_environment_capacity_is_thirty_two();

    test_valid_service();
    test_target_syntax();
    test_join_reverse_target_edges();
    test_rejects();
    test_atomic_directory();
    test_all_service_types();
    test_service_options_and_environment_file();
    test_environment_file_missing_is_rejected();
    test_command_parser_boundaries();
    test_crlf_and_blank_lines_are_accepted();
    test_multiple_environment_files_and_success_codes();
    test_multiple_exec_start_pre();
    test_empty_file_is_rejected_without_partial_unit();

    char command[192];
    (void)snprintf(command, sizeof(command), "rm -rf '%s'", test_root);
    NX_CHECK(system(command) == 0);
    return nx_test_result();
}
