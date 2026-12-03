#include <cstdio>
#include <cstring>

extern "C" {
#include <nx/unit.h>
}

#include <nx/graph.h>

#include "test_util.h"

using std::strcmp;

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

static void expect_order(const nx_unit_registry *registry, const nx_unit *unit,
                         const char *const expected[], unsigned expected_count)
{
    const char *ordered[NX_GRAPH_MAX_DEPS] = {};
    bool required[NX_GRAPH_MAX_DEPS] = {};
    unsigned count = 0;
    char error[128] = {0};

    const nx_status status = nx_graph_order_deps(
        registry, unit, ordered, required, &count, error, sizeof error);
    NX_CHECK(status == NX_STATUS_OK);
    NX_CHECK(count == expected_count);
    if (status != NX_STATUS_OK || count != expected_count) {
        return;
    }

    for (unsigned i = 0; i < count; ++i) {
        NX_CHECK_STR(ordered[i], expected[i]);
    }
}

static void test_requires_and_wants_are_both_in_closure(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    nx_unit *database = add_unit(&registry, "database");
    nx_unit *cache = add_unit(&registry, "cache");
    nx_unit *api = add_unit(&registry, "api");
    if (database == nullptr || cache == nullptr || api == nullptr) {
        return;
    }

    add_name(api->definition.requires_names, &api->definition.requires_count, "database");
    add_name(api->definition.wants, &api->definition.wants_count, "cache");

    const char *expected[] = {"cache", "database"};
    expect_order(&registry, api, expected, 2);

    const char *ordered[NX_GRAPH_MAX_DEPS] = {};
    bool required[NX_GRAPH_MAX_DEPS] = {};
    unsigned count = 0;
    char error[128] = {0};
    NX_CHECK(nx_graph_order_deps(&registry, api, ordered, required, &count,
                                 error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(count == 2);
    if (count == 2) {
        for (unsigned i = 0; i < count; ++i) {
            if (std::strcmp(ordered[i], "database") == 0) {
                NX_CHECK(required[i]);
            }
            if (std::strcmp(ordered[i], "cache") == 0) {
                NX_CHECK(!required[i]);
            }
        }
    }
}

static void test_before_and_after_edges(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    nx_unit *database = add_unit(&registry, "database");
    nx_unit *cache = add_unit(&registry, "cache");
    nx_unit *api = add_unit(&registry, "api");
    if (database == nullptr || cache == nullptr || api == nullptr) {
        return;
    }

    add_name(api->definition.requires_names, &api->definition.requires_count, "cache");
    add_name(api->definition.requires_names, &api->definition.requires_count, "database");
    add_name(database->definition.before, &database->definition.before_count, "cache");

    const char *expected[] = {"database", "cache"};
    expect_order(&registry, api, expected, 2);

    database->definition.before_count = 0;
    add_name(database->definition.after, &database->definition.after_count, "cache");
    const char *reversed[] = {"cache", "database"};
    expect_order(&registry, api, reversed, 2);
}

static void test_order_is_deterministic_without_edges(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    (void)add_unit(&registry, "zeta");
    (void)add_unit(&registry, "alpha");
    nx_unit *api = add_unit(&registry, "api");
    if (api == nullptr) {
        return;
    }

    add_name(api->definition.requires_names, &api->definition.requires_count, "zeta");
    add_name(api->definition.requires_names, &api->definition.requires_count, "alpha");

    const char *expected[] = {"alpha", "zeta"};
    expect_order(&registry, api, expected, 2);
}

static void test_multilevel_shared_dependency_and_registration_order(void)
{
    nx_unit_registry first;
    nx_unit_registry second;
    nx_unit_registry_init(&first);
    nx_unit_registry_init(&second);

    nx_unit *db1 = add_unit(&first, "db");
    nx_unit *api1 = add_unit(&first, "api");
    nx_unit *cache1 = add_unit(&first, "cache");
    nx_unit *app1 = add_unit(&first, "app");
    nx_unit *app2 = add_unit(&second, "app");
    nx_unit *cache2 = add_unit(&second, "cache");
    nx_unit *api2 = add_unit(&second, "api");
    nx_unit *db2 = add_unit(&second, "db");
    if (db1 == nullptr || api1 == nullptr || cache1 == nullptr || app1 == nullptr ||
        app2 == nullptr || cache2 == nullptr || api2 == nullptr || db2 == nullptr) {
        return;
    }

    add_name(api1->definition.requires_names, &api1->definition.requires_count, "db");
    add_name(cache1->definition.requires_names, &cache1->definition.requires_count, "db");
    add_name(app1->definition.requires_names, &app1->definition.requires_count, "api");
    add_name(app1->definition.requires_names, &app1->definition.requires_count, "cache");

    add_name(api2->definition.requires_names, &api2->definition.requires_count, "db");
    add_name(cache2->definition.requires_names, &cache2->definition.requires_count, "db");
    add_name(app2->definition.requires_names, &app2->definition.requires_count, "api");
    add_name(app2->definition.requires_names, &app2->definition.requires_count, "cache");

    const char *expected[] = {"db", "api", "cache"};
    expect_order(&first, app1, expected, 3);
    expect_order(&second, app2, expected, 3);

    const char *ordered[NX_GRAPH_MAX_DEPS] = {};
    bool required[NX_GRAPH_MAX_DEPS] = {};
    unsigned count = 0;
    char error[128] = {0};
    NX_CHECK(nx_graph_order_deps(&first, app1, ordered, required, &count,
                                 error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(count == 3);
    for (unsigned i = 0; i < count; ++i) {
        NX_CHECK(required[i]);
    }
}

static void test_indirect_requires_cycle_is_rejected(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *a = add_unit(&registry, "a");
    nx_unit *b = add_unit(&registry, "b");
    nx_unit *c = add_unit(&registry, "c");
    if (a == nullptr || b == nullptr || c == nullptr) {
        return;
    }

    add_name(a->definition.requires_names, &a->definition.requires_count, "b");
    add_name(b->definition.requires_names, &b->definition.requires_count, "c");
    add_name(c->definition.requires_names, &c->definition.requires_count, "a");

    char error[128] = {0};
    NX_CHECK(nx_graph_validate(&registry, error, sizeof error) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(error[0] != '\0');
}

static void test_requires_cycle_is_rejected(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    nx_unit *first = add_unit(&registry, "first");
    nx_unit *second = add_unit(&registry, "second");
    if (first == nullptr || second == nullptr) {
        return;
    }

    add_name(first->definition.requires_names, &first->definition.requires_count, "second");
    add_name(second->definition.requires_names, &second->definition.requires_count, "first");

    char error[128] = {0};
    NX_CHECK(nx_graph_validate(&registry, error, sizeof error) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(error[0] != '\0');
}

static void test_ordering_cycle_is_rejected(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    nx_unit *first = add_unit(&registry, "first");
    nx_unit *second = add_unit(&registry, "second");
    nx_unit *api = add_unit(&registry, "api");
    if (first == nullptr || second == nullptr || api == nullptr) {
        return;
    }

    add_name(api->definition.requires_names, &api->definition.requires_count, "first");
    add_name(api->definition.requires_names, &api->definition.requires_count, "second");
    add_name(first->definition.after, &first->definition.after_count, "second");
    add_name(second->definition.after, &second->definition.after_count, "first");

    const char *ordered[NX_GRAPH_MAX_DEPS] = {};
    bool required[NX_GRAPH_MAX_DEPS] = {};
    unsigned count = 0;
    char error[128] = {0};
    NX_CHECK(nx_graph_order_deps(&registry, api, ordered, required, &count,
                                 error, sizeof error) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(error[0] != '\0');
}

static void test_registry_rejects_unknown_dependency(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    nx_unit *api = add_unit(&registry, "api");
    if (api == nullptr) {
        return;
    }
    add_name(api->definition.requires_names, &api->definition.requires_count, "missing");

    char error[128] = {0};
    NX_CHECK(nx_unit_registry_validate_deps(&registry, error, sizeof error) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(error[0] != '\0');
}

static void test_ready_queue_is_reordered_after_each_insertion(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *alpha = add_unit(&registry, "alpha");
    nx_unit *zeta = add_unit(&registry, "zeta");
    nx_unit *aardvark = add_unit(&registry, "aardvark");
    nx_unit *root = add_unit(&registry, "root");
    if (alpha == nullptr || zeta == nullptr || aardvark == nullptr || root == nullptr) {
        return;
    }

    add_name(root->definition.requires_names, &root->definition.requires_count, "alpha");
    add_name(root->definition.requires_names, &root->definition.requires_count, "zeta");
    add_name(root->definition.requires_names, &root->definition.requires_count, "aardvark");
    add_name(aardvark->definition.requires_names, &aardvark->definition.requires_count, "alpha");

    const char *expected[] = {"alpha", "aardvark", "zeta"};
    expect_order(&registry, root, expected, 3);
}

static void test_dependency_closure_exactly_at_capacity(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    if (root == nullptr) {
        return;
    }

    char direct_names[4][NX_UNIT_NAME_MAX];
    char leaf_names[4][NX_UNIT_NAME_MAX];
    for (unsigned i = 0; i < 4; ++i) {
        (void)std::snprintf(direct_names[i], NX_UNIT_NAME_MAX, "dep%u", i);
        (void)std::snprintf(leaf_names[i], NX_UNIT_NAME_MAX, "leaf%u", i);
        nx_unit *direct = add_unit(&registry, direct_names[i]);
        nx_unit *leaf = add_unit(&registry, leaf_names[i]);
        if (direct == nullptr || leaf == nullptr) {
            return;
        }
        add_name(root->definition.requires_names, &root->definition.requires_count,
                 direct_names[i]);
        add_name(direct->definition.requires_names, &direct->definition.requires_count,
                 leaf_names[i]);
    }

    const char *ordered[NX_GRAPH_MAX_DEPS] = {};
    bool required[NX_GRAPH_MAX_DEPS] = {};
    unsigned count = 0;
    char error[128] = {0};
    NX_CHECK(nx_graph_order_deps(&registry, root, ordered, required, &count,
                                 error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(count == NX_GRAPH_MAX_DEPS);
    for (unsigned i = 0; i < count; ++i) {
        NX_CHECK(required[i]);
    }
}

static void test_dependency_closure_over_capacity_is_rejected_atomically(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    if (root == nullptr) {
        return;
    }

    for (unsigned i = 0; i < 4; ++i) {
        char direct_name[NX_UNIT_NAME_MAX];
        (void)std::snprintf(direct_name, sizeof direct_name, "dep%u", i);
        nx_unit *direct = add_unit(&registry, direct_name);
        if (direct == nullptr) {
            return;
        }
        add_name(root->definition.requires_names, &root->definition.requires_count,
                 direct_name);
        for (unsigned j = 0; j < 2; ++j) {
            char leaf_name[NX_UNIT_NAME_MAX];
            (void)std::snprintf(leaf_name, sizeof leaf_name, "leaf%u%u", i, j);
            nx_unit *leaf = add_unit(&registry, leaf_name);
            if (leaf == nullptr) {
                return;
            }
            add_name(direct->definition.requires_names, &direct->definition.requires_count,
                     leaf_name);
        }
    }

    const char *const sentinel = "untouched";
    const char *ordered[NX_GRAPH_MAX_DEPS];
    bool required[NX_GRAPH_MAX_DEPS];
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        ordered[i] = sentinel;
        required[i] = true;
    }
    unsigned count = 99;
    char error[128] = {0};
    const nx_status status = nx_graph_order_deps(
        &registry, root, ordered, required, &count, error, sizeof error);
    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(count == 0);
    NX_CHECK(error[0] != '\0');
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        NX_CHECK(ordered[i] == sentinel);
        NX_CHECK(required[i]);
    }
}


static void test_dependency_promotion_reaches_shared_transitive_closure(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    nx_unit *parent = add_unit(&registry, "parent");
    nx_unit *shared = add_unit(&registry, "shared");
    if (root == nullptr || parent == nullptr || shared == nullptr) {
        return;
    }

    add_name(root->definition.wants, &root->definition.wants_count, "shared");
    add_name(root->definition.requires_names, &root->definition.requires_count, "parent");
    add_name(parent->definition.requires_names, &parent->definition.requires_count, "shared");

    const char *ordered[NX_GRAPH_MAX_DEPS] = {};
    bool required[NX_GRAPH_MAX_DEPS] = {};
    unsigned count = 0;
    char error[128] = {0};
    NX_CHECK(nx_graph_order_deps(&registry, root, ordered, required, &count,
                                 error, sizeof error) == NX_STATUS_OK);
    NX_CHECK(count == 2);
    for (unsigned i = 0; i < count; ++i) {
        NX_CHECK(required[i]);
    }
}

static void test_maximum_dependency_chain_is_ordered_completely(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    nx_unit *nodes[NX_GRAPH_MAX_DEPS] = {};
    if (root == nullptr) {
        return;
    }

    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        char name[NX_UNIT_NAME_MAX];
        (void)std::snprintf(name, sizeof name, "node%u", i);
        nodes[i] = add_unit(&registry, name);
        if (nodes[i] == nullptr) {
            return;
        }
    }

    add_name(root->definition.requires_names, &root->definition.requires_count, "node0");
    for (unsigned i = 0; i + 1 < NX_GRAPH_MAX_DEPS; ++i) {
        char next[NX_UNIT_NAME_MAX];
        (void)std::snprintf(next, sizeof next, "node%u", i + 1);
        add_name(nodes[i]->definition.requires_names,
                 &nodes[i]->definition.requires_count, next);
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
        (void)std::snprintf(expected, sizeof expected, "node%u",
                            NX_GRAPH_MAX_DEPS - 1 - i);
        NX_CHECK_STR(ordered[i], expected);
        NX_CHECK(required[i]);
    }
}

static void test_cycle_validation_at_full_registry_depth(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *units[NX_UNIT_MAX] = {};

    for (unsigned i = 0; i < NX_UNIT_MAX; ++i) {
        char name[NX_UNIT_NAME_MAX];
        (void)std::snprintf(name, sizeof name, "unit%02u", i);
        units[i] = add_unit(&registry, name);
        if (units[i] == nullptr) {
            return;
        }
    }
    for (unsigned i = 0; i < NX_UNIT_MAX; ++i) {
        char next[NX_UNIT_NAME_MAX];
        (void)std::snprintf(next, sizeof next, "unit%02u",
                            (i + 1) % NX_UNIT_MAX);
        add_name(units[i]->definition.requires_names,
                 &units[i]->definition.requires_count, next);
    }

    char error[128] = {0};
    NX_CHECK(nx_graph_validate(&registry, error, sizeof error) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(error[0] != '\0');
}

static void test_graph_order_rejects_null_error_buffer_safely(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    if (root == nullptr) {
        return;
    }

    const char *ordered[NX_GRAPH_MAX_DEPS] = {};
    bool required[NX_GRAPH_MAX_DEPS] = {};
    unsigned count = 73;
    const nx_status status = nx_graph_order_deps(
        &registry, root, ordered, required, &count, nullptr, 1);
    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(count == 73);
}

static void test_graph_order_zero_error_capacity_is_atomic(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *root = add_unit(&registry, "root");
    if (root == nullptr) {
        return;
    }

    const char *const sentinel = "untouched";
    const char *ordered[NX_GRAPH_MAX_DEPS];
    bool required[NX_GRAPH_MAX_DEPS];
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        ordered[i] = sentinel;
        required[i] = true;
    }
    unsigned count = 91;
    char error[1] = {'X'};
    const nx_status status = nx_graph_order_deps(
        &registry, root, ordered, required, &count, error, 0);
    NX_CHECK(status == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(count == 91);
    NX_CHECK(error[0] == 'X');
    for (unsigned i = 0; i < NX_GRAPH_MAX_DEPS; ++i) {
        NX_CHECK(ordered[i] == sentinel);
        NX_CHECK(required[i]);
    }
}

static void test_graph_validate_supports_absent_optional_error_buffer(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    NX_CHECK(nx_graph_validate(&registry, nullptr, 0) == NX_STATUS_OK);
}

static void test_cycle_error_is_nul_terminated_when_truncated(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);
    nx_unit *first = add_unit(&registry, "first");
    nx_unit *second = add_unit(&registry, "second");
    if (first == nullptr || second == nullptr) {
        return;
    }
    add_name(first->definition.requires_names, &first->definition.requires_count, "second");
    add_name(second->definition.requires_names, &second->definition.requires_count, "first");

    char error[2] = {'X', 'X'};
    NX_CHECK(nx_graph_validate(&registry, error, sizeof error) ==
             NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(error[1] == '\0');
}

static void test_invalid_arguments(void)
{
    nx_unit_registry registry;
    nx_unit_registry_init(&registry);

    char error[32] = {0};
    NX_CHECK(nx_graph_validate(nullptr, error, sizeof error) == NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(nx_graph_order_deps(nullptr, nullptr, nullptr, nullptr, nullptr,
                                 error, sizeof error) == NX_ERR_INVALID_ARGUMENT);
}

int main()
{
    test_requires_and_wants_are_both_in_closure();
    test_before_and_after_edges();
    test_order_is_deterministic_without_edges();
    test_ready_queue_is_reordered_after_each_insertion();
    test_multilevel_shared_dependency_and_registration_order();
    test_dependency_closure_exactly_at_capacity();
    test_dependency_closure_over_capacity_is_rejected_atomically();
    test_dependency_promotion_reaches_shared_transitive_closure();
    test_maximum_dependency_chain_is_ordered_completely();
    test_cycle_validation_at_full_registry_depth();
    test_graph_order_rejects_null_error_buffer_safely();
    test_graph_order_zero_error_capacity_is_atomic();
    test_graph_validate_supports_absent_optional_error_buffer();
    test_cycle_error_is_nul_terminated_when_truncated();
    test_indirect_requires_cycle_is_rejected();
    test_requires_cycle_is_rejected();
    test_ordering_cycle_is_rejected();
    test_registry_rejects_unknown_dependency();
    test_invalid_arguments();
    return nx_test_result();
}
