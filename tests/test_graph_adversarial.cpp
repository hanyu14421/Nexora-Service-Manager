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
    const nx_status status =
        nx_unit_registry_add(registry, &definition, error, sizeof error);
    NX_CHECK(status == NX_STATUS_OK);
    return nx_unit_find(registry, name);
}

static void add_name(char destination[][NX_UNIT_NAME_MAX], int *count, const char *name)
{
    (void)std::snprintf(destination[*count], NX_UNIT_NAME_MAX, "%s", name);
    *count += 1;
}

static void expect_invalid_order_is_atomic(const nx_unit_registry *registry,
                                           const nx_unit *root)
{
    const char *const sentinel = "unchanged";
    const char *ordered[NX_GRAPH_MAX_DEPS];
    bool required[NX_GRAPH_MAX_DEPS];
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        ordered[i] = sentinel;
        required[i] = true;
    }
    unsigned count = 37;
    char error[128] = {0};

    const nx_status status = nx_graph_order_deps(
        registry, root, ordered, required, &count, error, sizeof error);
    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(count == 37);
    NX_CHECK(error[0] != '\0');
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        NX_CHECK(ordered[i] == sentinel);
        NX_CHECK(required[i]);
    }
}

static void test_maximum_ready_queue_is_sorted(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    if (root == nullptr) {
        return;
    }

    for (unsigned i = NX_GRAPH_MAX_DEPS; i > 0; --i) {
        char name[NX_UNIT_NAME_MAX];
        (void)std::snprintf(name, sizeof name, "node%02u", i - 1);
        if (add_unit(&registry, name) == nullptr) {
            return;
        }
    }
    const unsigned half = static_cast<unsigned>(NX_GRAPH_MAX_DEPS / 2);
    for (unsigned i = 0; i < half; ++i) {
        char name[NX_UNIT_NAME_MAX];
        (void)std::snprintf(name, sizeof name, "node%02u", i);
        add_name(root->definition.requires_names, &root->definition.requires_count, name);
    }
    for (unsigned i = half; i < NX_GRAPH_MAX_DEPS; ++i) {
        char name[NX_UNIT_NAME_MAX];
        (void)std::snprintf(name, sizeof name, "node%02u", i);
        add_name(root->definition.wants, &root->definition.wants_count, name);
    }

    const char *ordered[NX_GRAPH_MAX_DEPS] = {};
    bool required[NX_GRAPH_MAX_DEPS] = {};
    unsigned count = 0;
    char error[128] = {0};
    NX_CHECK(nx_graph_order_deps(&registry, root, ordered, required, &count,
                                 error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(count == NX_GRAPH_MAX_DEPS);
    for (unsigned i = 0; i < count; ++i) {
        char expected[NX_UNIT_NAME_MAX];
        (void)std::snprintf(expected, sizeof expected, "node%02u", i);
        NX_CHECK_STR(ordered[i], expected);
        NX_CHECK(required[i] == (i < half));
    }
}

static void test_dense_maximum_dag_uses_each_edge_slot_safely(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    nx_unit *nodes[NX_GRAPH_MAX_DEPS] = {};
    if (root == nullptr) {
        return;
    }

    for (unsigned i = NX_GRAPH_MAX_DEPS; i > 0; --i) {
        char name[NX_UNIT_NAME_MAX];
        (void)std::snprintf(name, sizeof name, "node%02u", i - 1);
        nodes[i - 1] = add_unit(&registry, name);
        if (nodes[i - 1] == nullptr) {
            return;
        }
    }
    const unsigned half = static_cast<unsigned>(NX_GRAPH_MAX_DEPS / 2);
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        char name[NX_UNIT_NAME_MAX];
        (void)std::snprintf(name, sizeof name, "node%02u", i);
        if (i < half) {
            add_name(root->definition.requires_names, &root->definition.requires_count, name);
        } else {
            add_name(root->definition.wants, &root->definition.wants_count, name);
        }
    }

    for (unsigned from = 0; from < NX_GRAPH_MAX_DEPS; ++from) {
        for (unsigned to = from + 1; to < NX_GRAPH_MAX_DEPS; ++to) {
            char name[NX_UNIT_NAME_MAX];
            (void)std::snprintf(name, sizeof name, "node%02u", to);
            if (to - from <= static_cast<unsigned>(NX_UNIT_DEPS_MAX)) {
                add_name(nodes[from]->definition.before,
                         &nodes[from]->definition.before_count, name);
            } else {
                (void)std::snprintf(name, sizeof name, "node%02u", from);
                add_name(nodes[to]->definition.after,
                         &nodes[to]->definition.after_count, name);
            }
        }
    }

    const char *ordered[NX_GRAPH_MAX_DEPS] = {};
    bool required[NX_GRAPH_MAX_DEPS] = {};
    unsigned count = 0;
    char error[128] = {0};
    NX_CHECK(nx_graph_order_deps(&registry, root, ordered, required, &count,
                                 error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(count == NX_GRAPH_MAX_DEPS);
    for (unsigned i = 0; i < count; ++i) {
        char expected[NX_UNIT_NAME_MAX];
        (void)std::snprintf(expected, sizeof expected, "node%02u", i);
        NX_CHECK_STR(ordered[i], expected);
        NX_CHECK(required[i] == (i < half));
    }
}

static void test_order_rejects_registry_count_over_capacity_atomically(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    if (root == nullptr) {
        return;
    }
    add_name(root->definition.requires_names, &root->definition.requires_count, "missing");
    registry.count = NX_UNIT_MAX + 1;
    expect_invalid_order_is_atomic(&registry, root);
}

static void test_validate_rejects_requires_count_over_capacity(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *unit = add_unit(&registry, "unit");
    if (unit == nullptr) {
        return;
    }
    unit->definition.requires_count = NX_UNIT_DEPS_MAX + 1;
    char error[128] = {0};
    NX_CHECK(nx_graph_validate(&registry, error, sizeof error) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(error[0] != '\0');
}

static void test_order_rejects_root_dependency_counts_over_capacity(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    if (root == nullptr) {
        return;
    }

    root->definition.requires_count = NX_UNIT_DEPS_MAX + 1;
    expect_invalid_order_is_atomic(&registry, root);
    root->definition.requires_count = 0;
    root->definition.wants_count = NX_UNIT_DEPS_MAX + 1;
    expect_invalid_order_is_atomic(&registry, root);
}

static void test_order_rejects_member_dependency_counts_over_capacity(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    nx_unit *member = add_unit(&registry, "member");
    if (root == nullptr || member == nullptr) {
        return;
    }
    add_name(root->definition.requires_names, &root->definition.requires_count, "member");

    member->definition.requires_count = NX_UNIT_DEPS_MAX + 1;
    expect_invalid_order_is_atomic(&registry, root);
    member->definition.requires_count = 0;
    member->definition.wants_count = NX_UNIT_DEPS_MAX + 1;
    expect_invalid_order_is_atomic(&registry, root);
    member->definition.wants_count = 0;
    member->definition.before_count = NX_UNIT_DEPS_MAX + 1;
    expect_invalid_order_is_atomic(&registry, root);
    member->definition.before_count = 0;
    member->definition.after_count = NX_UNIT_DEPS_MAX + 1;
    expect_invalid_order_is_atomic(&registry, root);
}

static void test_order_rejects_unterminated_dependency_name_atomically(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    if (root == nullptr) {
        return;
    }
    std::memset(root->definition.requires_names[0], 'x', NX_UNIT_NAME_MAX);
    root->definition.requires_count = 1;
    expect_invalid_order_is_atomic(&registry, root);
}

static void test_order_rejects_unterminated_registry_unit_name_atomically(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    nx_unit *member = add_unit(&registry, "member");
    if (root == nullptr || member == nullptr) {
        return;
    }
    add_name(root->definition.requires_names, &root->definition.requires_count, "member");
    std::memset(member->definition.name, 'm', NX_UNIT_NAME_MAX);
    expect_invalid_order_is_atomic(&registry, root);
}

static void test_validate_rejects_unterminated_dependency_name(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    if (root == nullptr) {
        return;
    }
    std::memset(root->definition.requires_names[0], 'd', NX_UNIT_NAME_MAX);
    root->definition.requires_count = 1;
    char error[128] = {0};
    NX_CHECK(nx_graph_validate(&registry, error, sizeof error) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(error[0] != '\0');
}

int main()
{
    test_order_rejects_unterminated_dependency_name_atomically();
    test_order_rejects_unterminated_registry_unit_name_atomically();
    test_validate_rejects_unterminated_dependency_name();
    test_maximum_ready_queue_is_sorted();
    test_dense_maximum_dag_uses_each_edge_slot_safely();
    test_order_rejects_registry_count_over_capacity_atomically();
    test_validate_rejects_requires_count_over_capacity();
    test_order_rejects_root_dependency_counts_over_capacity();
    test_order_rejects_member_dependency_counts_over_capacity();
    return nx_test_result();
}
