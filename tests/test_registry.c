#include <stdio.h>
#include <string.h>

#include <nx/unit.h>

#include "test_util.h"

static void init_definition(nx_unit_definition *definition, const char *name)
{
    memset(definition, 0, sizeof *definition);
    (void)snprintf(definition->name, sizeof definition->name, "%s", name);
    definition->stop_timeout_ms = 2000;
    definition->start_limit_burst = NX_UNIT_DEFAULT_START_LIMIT_BURST;
    definition->start_limit_interval_ms = NX_UNIT_DEFAULT_START_LIMIT_INTERVAL_MS;

    char error[128] = {0};
    NX_CHECK(nx_unit_definition_set_command(&definition->exec_start, "/bin/true",
                                            error, sizeof error) == NX_STATUS_OK);
}

static nx_unit *add_unit(nx_unit_registry *registry, const char *name)
{
    nx_unit_definition definition;
    init_definition(&definition, name);
    char error[128] = {0};
    NX_CHECK(nx_unit_registry_add(registry, &definition, error, sizeof error) == NX_STATUS_OK);
    return nx_unit_find(registry, name);
}

static void test_registry_rebinds_owned_command_and_environment(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    nx_unit_definition definition;
    init_definition(&definition, "app");
    definition.envc = 1;
    (void)snprintf(definition.env[0], sizeof definition.env[0], "MODE=original");
    nx_unit_definition_rebind(&definition);

    char error[128] = {0};
    NX_CHECK(nx_unit_registry_add(&registry, &definition, error, sizeof error) == NX_STATUS_OK);
    nx_unit *unit = nx_unit_find(&registry, "app");
    NX_CHECK(unit != nullptr);
    if (unit == nullptr) {
        return;
    }

    NX_CHECK(unit->definition.exec_start.argv[0] == unit->definition.exec_start.args[0]);
    NX_CHECK(unit->definition.envp[0] == unit->definition.env[0]);
    (void)snprintf(definition.exec_start.args[0], sizeof definition.exec_start.args[0],
                   "/bin/false");
    (void)snprintf(definition.env[0], sizeof definition.env[0], "MODE=mutated");
    NX_CHECK_STR(unit->definition.exec_start.argv[0], "/bin/true");
    NX_CHECK_STR(unit->definition.envp[0], "MODE=original");
}

static void test_duplicate_names_are_rejected(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    NX_CHECK(add_unit(&registry, "same") != nullptr);

    nx_unit_definition duplicate;
    init_definition(&duplicate, "same");
    char error[128] = {0};
    NX_CHECK(nx_unit_registry_add(&registry, &duplicate, error, sizeof error) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(registry.count == 1);
    NX_CHECK(error[0] != '\0');
}

static void test_invalid_names_are_rejected(void)
{
    static const char *const names[] = {"", "has space", "../escape", "bad/name", "bad=name"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        nx_unit_registry registry;
        nx_unit_registry_init(&registry);
        nx_unit_definition definition;
        init_definition(&definition, names[i]);
        char error[128] = {0};
        NX_CHECK(nx_unit_registry_add(&registry, &definition, error, sizeof error) ==
                 NX_ERR_INVALID_ARGUMENT);
        NX_CHECK(registry.count == 0);
    }
}

static void test_merge_is_atomic_on_duplicate(void)
{
    nx_unit_registry destination;
    nx_unit_registry source;
    nx_unit_registry_init(&destination);
    nx_unit_registry_init(&source);
    (void)add_unit(&destination, "base");
    (void)add_unit(&source, "app");
    (void)add_unit(&source, "base");

    char error[128] = {0};
    NX_CHECK(nx_unit_registry_merge(&destination, &source, error, sizeof error) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(destination.count == 1);
    NX_CHECK(nx_unit_find(&destination, "base") != nullptr);
    NX_CHECK(nx_unit_find(&destination, "app") == nullptr);
}

static void test_merge_rebinds_copied_definitions(void)
{
    nx_unit_registry destination;
    nx_unit_registry source;
    nx_unit_registry_init(&destination);
    nx_unit_registry_init(&source);

    nx_unit_definition definition;
    init_definition(&definition, "app");
    definition.envc = 1;
    (void)snprintf(definition.env[0], sizeof definition.env[0], "K=V");
    nx_unit_definition_rebind(&definition);
    char error[128] = {0};
    NX_CHECK(nx_unit_registry_add(&source, &definition, error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(nx_unit_registry_merge(&destination, &source, error, sizeof error) == NX_STATUS_OK);

    nx_unit *unit = nx_unit_find(&destination, "app");
    NX_CHECK(unit != nullptr);
    if (unit != nullptr) {
        NX_CHECK(unit->definition.exec_start.argv[0] == unit->definition.exec_start.args[0]);
        NX_CHECK(unit->definition.envp[0] == unit->definition.env[0]);
        NX_CHECK_STR(unit->definition.envp[0], "K=V");
    }
}

static void test_merge_capacity_failure_is_atomic(void)
{
    nx_unit_registry destination;
    nx_unit_registry source;
    nx_unit_registry_init(&destination);
    nx_unit_registry_init(&source);

    char name[32];
    for (unsigned i = 0; i < NX_UNIT_MAX - 1; ++i) {
        (void)snprintf(name, sizeof name, "unit-%u", i);
        (void)add_unit(&destination, name);
    }
    (void)add_unit(&source, "extra-a");
    (void)add_unit(&source, "extra-b");

    const unsigned before = destination.count;
    char error[128] = {0};
    NX_CHECK(nx_unit_registry_merge(&destination, &source, error, sizeof error) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(destination.count == before);
    NX_CHECK(nx_unit_find(&destination, "extra-a") == nullptr);
}

static void test_before_dependency_count_is_bounded(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    nx_unit_definition definition;
    init_definition(&definition, "app");
    definition.before_count = NX_UNIT_DEPS_MAX + 1;

    char error[128] = {0};
    NX_CHECK(nx_unit_registry_add(&registry, &definition, error, sizeof error) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(registry.count == 0);
}

static void test_dependency_validation_rejects_unknown_and_self(void)
{
    static const char *const keys[] = {"Requires", "Wants", "Before", "After", "PartOf"};
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; ++i) {
        nx_unit_registry registry;
        nx_unit_registry_init(&registry);
        nx_unit *unit = add_unit(&registry, "app");
        if (unit == nullptr) {
            continue;
        }

        char error[128] = {0};
        if (strcmp(keys[i], "Requires") == 0) {
            (void)snprintf(unit->definition.requires_names[0], NX_UNIT_NAME_MAX, "missing");
            unit->definition.requires_count = 1;
        } else if (strcmp(keys[i], "Wants") == 0) {
            (void)snprintf(unit->definition.wants[0], NX_UNIT_NAME_MAX, "missing");
            unit->definition.wants_count = 1;
        } else if (strcmp(keys[i], "PartOf") == 0) {
            (void)snprintf(unit->definition.part_of[0], NX_UNIT_NAME_MAX, "missing");
            unit->definition.part_of_count = 1;
        } else if (strcmp(keys[i], "Before") == 0) {
            (void)snprintf(unit->definition.before[0], NX_UNIT_NAME_MAX, "missing");
            unit->definition.before_count = 1;
        } else {
            (void)snprintf(unit->definition.after[0], NX_UNIT_NAME_MAX, "missing");
            unit->definition.after_count = 1;
        }

        NX_CHECK(nx_unit_registry_validate_deps(&registry, error, sizeof error) ==
                 NX_ERR_INVALID_ARGUMENT);
        NX_CHECK(error[0] != '\0');
    }

    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *unit = add_unit(&registry, "self");
    if (unit != nullptr) {
        (void)snprintf(unit->definition.requires_names[0], NX_UNIT_NAME_MAX, "self");
        unit->definition.requires_count = 1;
        char error[128] = {0};
        NX_CHECK(nx_unit_registry_validate_deps(&registry, error, sizeof error) ==
                 NX_ERR_INVALID_ARGUMENT);
    }
}

int main(void)
{
    test_registry_rebinds_owned_command_and_environment();
    test_duplicate_names_are_rejected();
    test_invalid_names_are_rejected();
    test_merge_is_atomic_on_duplicate();
    test_merge_rebinds_copied_definitions();
    test_merge_capacity_failure_is_atomic();
    test_before_dependency_count_is_bounded();
    test_dependency_validation_rejects_unknown_and_self();
    return nx_test_result();
}
