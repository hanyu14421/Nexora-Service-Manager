#include <stdio.h>
#include <string.h>

#include <nx/unit.h>

#include "test_util.h"

static void init_definition(nx_unit_definition *definition, const char *name)
{
    memset(definition, 0, sizeof *definition);
    (void)snprintf(definition->name, sizeof definition->name, "%s", name);
    (void)snprintf(definition->exec_start.args[0],
                   sizeof definition->exec_start.args[0], "/bin/true");
    definition->exec_start.argv[0] = definition->exec_start.args[0];
    definition->exec_start.argv[1] = NULL;
    definition->exec_start.argc = 1;
    definition->stop_timeout_ms = 2000;
    definition->start_limit_burst = NX_UNIT_DEFAULT_START_LIMIT_BURST;
    definition->start_limit_interval_ms = NX_UNIT_DEFAULT_START_LIMIT_INTERVAL_MS;
}

static nx_unit *add_unit(nx_unit_registry *registry, const char *name)
{
    nx_unit_definition definition;
    init_definition(&definition, name);
    char error[128] = {0};
    NX_CHECK(nx_unit_registry_add(registry, &definition, error, sizeof error) ==
             NX_STATUS_OK);
    return nx_unit_find(registry, name);
}

static void test_add_rejects_command_argc_above_fixed_capacity(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    nx_unit_definition definition;
    init_definition(&definition, "bad-argc");
    definition.exec_start.argc = NX_UNIT_ARGV_MAX + 1;

    char error[128] = {0};
    const nx_status status =
        nx_unit_registry_add(&registry, &definition, error, sizeof error);

    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(registry.count == 0);
    NX_CHECK(error[0] != '\0');
}

static void test_add_rejects_unterminated_dependency_field(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    nx_unit_definition definition;
    init_definition(&definition, "bad-dependency");
    definition.requires_count = 1;
    memset(definition.requires_names[0], 'x',
           sizeof definition.requires_names[0]);

    char error[128] = {0};
    const nx_status status =
        nx_unit_registry_add(&registry, &definition, error, sizeof error);

    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(registry.count == 0);
    NX_CHECK(error[0] != '\0');
}


static void test_add_rejects_invalid_before_name(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    nx_unit_definition definition;
    init_definition(&definition, "bad-before");
    definition.before_count = 1;
    (void)snprintf(definition.before[0], NX_UNIT_NAME_MAX, "bad name");

    char error[128] = {0};
    const nx_status status =
        nx_unit_registry_add(&registry, &definition, error, sizeof error);

    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(registry.count == 0);
    NX_CHECK(error[0] != '\\0');
}

static void test_validate_deps_checks_shape_before_reading_dependency_arrays(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *consumer = add_unit(&registry, "consumer");
    (void)add_unit(&registry, "target");
    if (consumer == NULL) {
        return;
    }

    for (int i = 0; i < NX_UNIT_DEPS_MAX; ++i) {
        (void)snprintf(consumer->definition.requires_names[i],
                       NX_UNIT_NAME_MAX, "target");
    }
    /*
     * requires_names[4] is outside its fixed array. In the public struct its
     * address aliases the following wants[0] field. A shape check must reject
     * the count before the dependency walk can interpret that adjacent field.
     */
    (void)snprintf(consumer->definition.wants[0], NX_UNIT_NAME_MAX, "missing");
    consumer->definition.requires_count = NX_UNIT_DEPS_MAX + 1;

    char error[128] = {0};
    const nx_status status =
        nx_unit_registry_validate_deps(&registry, error, sizeof error);

    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(strstr(error, "dependency count") != NULL);
}

static void test_merge_rejects_malformed_destination_atomically(void)
{
    nx_unit_registry destination;
    nx_unit_registry source;
    nx_unit_registry_init(&destination);
    nx_unit_registry_init(&source);

    destination.count = 1;
    memset(destination.units[0].definition.name, 'x',
           sizeof destination.units[0].definition.name);
    char original_name[NX_UNIT_NAME_MAX];
    memcpy(original_name, destination.units[0].definition.name,
           sizeof original_name);

    (void)add_unit(&source, "new-unit");
    char error[128] = {0};
    const nx_status status =
        nx_unit_registry_merge(&destination, &source, error, sizeof error);

    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(destination.count == 1);
    NX_CHECK(memcmp(destination.units[0].definition.name, original_name,
                    sizeof original_name) == 0);
    NX_CHECK(nx_unit_find(&destination, "new-unit") == NULL);
    NX_CHECK(error[0] != '\0');
}

int main(void)
{
    test_add_rejects_command_argc_above_fixed_capacity();
    test_add_rejects_unterminated_dependency_field();
    test_add_rejects_invalid_before_name();
    test_validate_deps_checks_shape_before_reading_dependency_arrays();
    test_merge_rejects_malformed_destination_atomically();
    return nx_test_result();
}
