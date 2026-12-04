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

static void test_merge_rejects_duplicate_names_inside_source_atomically(void)
{
    nx_unit_registry destination;
    nx_unit_registry source;
    nx_unit_registry_init(&destination);
    nx_unit_registry_init(&source);

    (void)add_unit(&destination, "existing");
    nx_unit *alpha = add_unit(&source, "alpha");
    (void)add_unit(&source, "beta");
    if (alpha == NULL) {
        return;
    }

    /*
     * A caller can supply a populated public registry directly. Construct a
     * malformed source with two individually valid definitions sharing a name.
     * Merge must detect this during preflight, before changing destination.
     */
    memcpy(&source.units[2].definition, &alpha->definition,
           sizeof source.units[2].definition);
    nx_unit_definition_rebind(&source.units[2].definition);
    source.count = 3;

    const unsigned destination_count = destination.count;
    char error[128] = {0};
    const nx_status status = nx_unit_registry_merge(
        &destination, &source, error, sizeof error);

    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(destination.count == destination_count);
    NX_CHECK(nx_unit_find(&destination, "existing") != NULL);
    NX_CHECK(nx_unit_find(&destination, "alpha") == NULL);
    NX_CHECK(nx_unit_find(&destination, "beta") == NULL);
    NX_CHECK(error[0] != '\0');
}

static void test_merge_exact_capacity_succeeds_without_losing_units(void)
{
    nx_unit_registry destination;
    nx_unit_registry source;
    nx_unit_registry_init(&destination);
    nx_unit_registry_init(&source);

    char name[32];
    for (unsigned i = 0; i < NX_UNIT_MAX / 2; ++i) {
        (void)snprintf(name, sizeof name, "dst-%02u", i);
        if (add_unit(&destination, name) == NULL) {
            return;
        }
        (void)snprintf(name, sizeof name, "src-%02u", i);
        if (add_unit(&source, name) == NULL) {
            return;
        }
    }

    char error[128] = {0};
    NX_CHECK(nx_unit_registry_merge(&destination, &source, error, sizeof error) ==
             NX_STATUS_OK);
    NX_CHECK(destination.count == NX_UNIT_MAX);

    for (unsigned i = 0; i < NX_UNIT_MAX / 2; ++i) {
        (void)snprintf(name, sizeof name, "dst-%02u", i);
        NX_CHECK(nx_unit_find(&destination, name) != NULL);
        (void)snprintf(name, sizeof name, "src-%02u", i);
        NX_CHECK(nx_unit_find(&destination, name) != NULL);
    }
}

static void test_add_rejects_unterminated_fixed_width_unit_name(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit_definition definition;
    init_definition(&definition, "valid");
    memset(definition.name, 'n', sizeof definition.name);

    char error[128] = {0};
    const nx_status status =
        nx_unit_registry_add(&registry, &definition, error, sizeof error);
    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(registry.count == 0);
    NX_CHECK(error[0] != '\0');
}

int main(void)
{
    test_add_rejects_unterminated_fixed_width_unit_name();
    test_merge_rejects_duplicate_names_inside_source_atomically();
    test_merge_exact_capacity_succeeds_without_losing_units();
    return nx_test_result();
}
