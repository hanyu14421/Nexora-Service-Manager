#include <cstdio>
#include <cstring>

extern "C" {
#include <nx/unit.h>
}

#include <nx/graph.h>

#include "test_util.h"

static void init_definition(nx_unit_definition *definition, const char *name)
{
    std::memset(definition, 0, sizeof *definition);
    (void)std::snprintf(definition->name, sizeof definition->name, "%s", name);
    (void)std::snprintf(definition->exec_start.args[0],
                        sizeof definition->exec_start.args[0], "/bin/true");
    definition->exec_start.argv[0] = definition->exec_start.args[0];
    definition->exec_start.argv[1] = nullptr;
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

static void add_name(char destination[][NX_UNIT_NAME_MAX], int *count, const char *name)
{
    (void)std::snprintf(destination[*count], NX_UNIT_NAME_MAX, "%s", name);
    *count += 1;
}

static void expect_invalid_root_rejected_atomically(const nx_unit_registry *registry,
                                                    const nx_unit *root)
{
    const char *const sentinel = "unchanged";
    const char *ordered[NX_GRAPH_MAX_DEPS];
    bool required[NX_GRAPH_MAX_DEPS];
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        ordered[i] = sentinel;
        required[i] = true;
    }
    unsigned count = 41;
    char error[128] = {0};
    const nx_status status = nx_graph_order_deps(
        registry, root, ordered, required, &count, error, sizeof error);
    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(count == 41);
    NX_CHECK(error[0] != '\0');
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        NX_CHECK(ordered[i] == sentinel);
        NX_CHECK(required[i]);
    }
}

static void test_validate_zero_capacity_does_not_read_diagnostic_buffer(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    (void)add_unit(&registry, "valid");

    char error[1] = {'X'};
    NX_CHECK(nx_graph_validate(&registry, error, 0) == NX_STATUS_OK);
    NX_CHECK(error[0] == 'X');
}

static void test_external_root_rejects_negative_dependency_counts(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    (void)add_unit(&registry, "dependency");

    nx_unit root{};
    init_definition(&root.definition, "external");
    root.definition.requires_count = -1;
    expect_invalid_root_rejected_atomically(&registry, &root);
    root.definition.requires_count = 0;
    root.definition.wants_count = -1;
    expect_invalid_root_rejected_atomically(&registry, &root);
    root.definition.wants_count = 0;
    root.definition.before_count = -1;
    expect_invalid_root_rejected_atomically(&registry, &root);
    root.definition.before_count = 0;
    root.definition.after_count = -1;
    expect_invalid_root_rejected_atomically(&registry, &root);
}

static void test_external_root_rejects_oversized_dependency_counts(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    (void)add_unit(&registry, "dependency");

    nx_unit root{};
    init_definition(&root.definition, "external");
    root.definition.requires_count = NX_UNIT_DEPS_MAX + 1;
    expect_invalid_root_rejected_atomically(&registry, &root);
    root.definition.requires_count = 0;
    root.definition.wants_count = NX_UNIT_DEPS_MAX + 1;
    expect_invalid_root_rejected_atomically(&registry, &root);
    root.definition.wants_count = 0;
    root.definition.before_count = NX_UNIT_DEPS_MAX + 1;
    expect_invalid_root_rejected_atomically(&registry, &root);
    root.definition.before_count = 0;
    root.definition.after_count = NX_UNIT_DEPS_MAX + 1;
    expect_invalid_root_rejected_atomically(&registry, &root);
}

static void test_ordering_cycle_preserves_output_arrays(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *first = add_unit(&registry, "first");
    nx_unit *second = add_unit(&registry, "second");
    nx_unit *root = add_unit(&registry, "root");
    if (first == nullptr || second == nullptr || root == nullptr) {
        return;
    }

    add_name(root->definition.requires_names, &root->definition.requires_count, "first");
    add_name(root->definition.requires_names, &root->definition.requires_count, "second");
    add_name(first->definition.after, &first->definition.after_count, "second");
    add_name(second->definition.after, &second->definition.after_count, "first");

    const char *const sentinel = "unchanged";
    const char *ordered[NX_GRAPH_MAX_DEPS];
    bool required[NX_GRAPH_MAX_DEPS];
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        ordered[i] = sentinel;
        required[i] = true;
    }
    unsigned count = 41;
    char error[128] = {0};
    NX_CHECK(nx_graph_order_deps(&registry, root, ordered, required, &count,
                                 error, sizeof error) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(count == 0);
    NX_CHECK(error[0] != '\0');
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        NX_CHECK(ordered[i] == sentinel);
        NX_CHECK(required[i]);
    }
}

static void test_equivalent_constraints_add_only_one_ordering_edge(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *first = add_unit(&registry, "first");
    nx_unit *second = add_unit(&registry, "second");
    nx_unit *root = add_unit(&registry, "root");
    if (first == nullptr || second == nullptr || root == nullptr) {
        return;
    }

    add_name(root->definition.requires_names, &root->definition.requires_count, "first");
    add_name(root->definition.requires_names, &root->definition.requires_count, "second");

    // All four declarations encode the same edge: second -> first.
    add_name(first->definition.requires_names, &first->definition.requires_count, "second");
    add_name(first->definition.wants, &first->definition.wants_count, "second");
    add_name(second->definition.before, &second->definition.before_count, "first");
    add_name(first->definition.after, &first->definition.after_count, "second");

    const char *ordered[NX_GRAPH_MAX_DEPS] = {};
    bool required[NX_GRAPH_MAX_DEPS] = {};
    unsigned count = 0;
    char error[128] = {0};
    NX_CHECK(nx_graph_order_deps(&registry, root, ordered, required, &count,
                                 error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(count == 2);
    if (count == 2) {
        NX_CHECK(std::strcmp(ordered[0], "second") == 0);
        NX_CHECK(std::strcmp(ordered[1], "first") == 0);
        NX_CHECK(required[0]);
        NX_CHECK(required[1]);
    }
}

static void test_registry_root_rejects_negative_dependency_counts(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    if (root == nullptr) {
        return;
    }

    root->definition.requires_count = -1;
    expect_invalid_root_rejected_atomically(&registry, root);
    root->definition.requires_count = 0;
    root->definition.wants_count = -1;
    expect_invalid_root_rejected_atomically(&registry, root);
    root->definition.wants_count = 0;
    root->definition.before_count = -1;
    expect_invalid_root_rejected_atomically(&registry, root);
    root->definition.before_count = 0;
    root->definition.after_count = -1;
    expect_invalid_root_rejected_atomically(&registry, root);
}


static void expect_validate_rejects_invalid_counts(nx_unit_registry *registry,
                                                   nx_unit *unit)
{
    char error[128] = {0};
    NX_CHECK(nx_graph_validate(registry, error, sizeof error) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(error[0] != '\\0');
}

static void test_validate_rejects_negative_and_oversized_counts_for_all_fields(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *unit = add_unit(&registry, "unit");
    if (unit == nullptr) {
        return;
    }

    unit->definition.requires_count = -1;
    expect_validate_rejects_invalid_counts(&registry, unit);
    unit->definition.requires_count = NX_UNIT_DEPS_MAX + 1;
    expect_validate_rejects_invalid_counts(&registry, unit);
    unit->definition.requires_count = 0;

    unit->definition.wants_count = -1;
    expect_validate_rejects_invalid_counts(&registry, unit);
    unit->definition.wants_count = NX_UNIT_DEPS_MAX + 1;
    expect_validate_rejects_invalid_counts(&registry, unit);
    unit->definition.wants_count = 0;

    unit->definition.before_count = -1;
    expect_validate_rejects_invalid_counts(&registry, unit);
    unit->definition.before_count = NX_UNIT_DEPS_MAX + 1;
    expect_validate_rejects_invalid_counts(&registry, unit);
    unit->definition.before_count = 0;

    unit->definition.after_count = -1;
    expect_validate_rejects_invalid_counts(&registry, unit);
    unit->definition.after_count = NX_UNIT_DEPS_MAX + 1;
    expect_validate_rejects_invalid_counts(&registry, unit);
}

int main()
{
    test_validate_zero_capacity_does_not_read_diagnostic_buffer();
    test_external_root_rejects_negative_dependency_counts();
    test_external_root_rejects_oversized_dependency_counts();
    test_ordering_cycle_preserves_output_arrays();
    test_equivalent_constraints_add_only_one_ordering_edge();
    test_registry_root_rejects_negative_dependency_counts();
    test_validate_rejects_negative_and_oversized_counts_for_all_fields();
    return nx_test_result();
}
