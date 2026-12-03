#include <cstring>

#include <nx/graph.h>

namespace {

const nx_unit *find_unit(const nx_unit_registry *registry, const char *name)
{
    for (unsigned i = 0; i < registry->count; ++i) {
        if (std::strcmp(name, registry->units[i].definition.name) == 0) {
            return &registry->units[i];
        }
    }
    return nullptr;
}

nx_status fail(char *error, size_t cap, const char *message)
{
    if (error != nullptr && cap > 0) {
        size_t i = 0;
        while (message[i] != '\0' && i + 1 < cap) {
            error[i] = message[i];
            ++i;
        }
        error[i] = '\0';
    }
    return NX_ERR_INVALID_ARGUMENT;
}

void append_text(char *buffer, size_t cap, size_t *used, const char *text)
{
    while (*text != '\0' && *used + 1 < cap) {
        buffer[*used] = *text;
        ++*used;
        ++text;
    }
    buffer[*used] = '\0';
}

bool dependency_count_valid(int count)
{
    return count >= 0 && count <= NX_UNIT_DEPS_MAX;
}

bool registry_shape_valid(const nx_unit_registry *registry)
{
    if (registry->count > NX_UNIT_MAX) {
        return false;
    }
    for (unsigned i = 0; i < registry->count; ++i) {
        const auto &definition = registry->units[i].definition;
        if (!dependency_count_valid(definition.requires_count) ||
            !dependency_count_valid(definition.wants_count) ||
            !dependency_count_valid(definition.before_count) ||
            !dependency_count_valid(definition.after_count)) {
            return false;
        }
    }
    return true;
}

struct cycle_validator {
    const nx_unit_registry *registry;
    char color[NX_UNIT_MAX];
    unsigned stack[NX_UNIT_MAX];
    unsigned depth;
    char *error;
    size_t cap;

    bool visit(unsigned index)
    {
        color[index] = 1;
        stack[depth++] = index;
        const auto &definition = registry->units[index].definition;
        for (int i = 0; i < definition.requires_count; ++i) {
            const char *dep = definition.requires_names[i];
            const nx_unit *target = find_unit(registry, dep);
            if (target == nullptr) {
                --depth;
                color[index] = 2;
                return false;
            }
            const unsigned target_index = static_cast<unsigned>(target - registry->units);
            if (color[target_index] == 1) {
                unsigned first = 0;
                while (first < depth && std::strcmp(registry->units[stack[first]].definition.name,
                                                    dep) != 0) {
                    ++first;
                }
                char cycle[NX_UNIT_MAX * (NX_UNIT_NAME_MAX + 6)];
                size_t used = 0;
                cycle[0] = '\0';
                append_text(cycle, sizeof(cycle), &used, "Requires cycle: ");
                for (unsigned k = first; k < depth; ++k) {
                    append_text(cycle, sizeof(cycle), &used,
                                registry->units[stack[k]].definition.name);
                    append_text(cycle, sizeof(cycle), &used, " -> ");
                }
                append_text(cycle, sizeof(cycle), &used, dep);
                --depth;
                color[index] = 2;
                fail(error, cap, cycle);
                return true;
            }
            if (color[target_index] == 0 && visit(target_index)) {
                --depth;
                color[index] = 2;
                return true;
            }
        }
        --depth;
        color[index] = 2;
        return false;
    }
};

nx_status validate_cycles(const nx_unit_registry *registry, char *error, size_t cap)
{
    if (registry->count > NX_UNIT_MAX) {
        return fail(error, cap, "Unit registry exceeds capacity");
    }
    cycle_validator validator{};
    validator.registry = registry;
    validator.error = error;
    validator.cap = cap;
    for (unsigned i = 0; i < registry->count; ++i) {
        if (validator.color[i] == 0) {
            if (validator.visit(i)) {
                return NX_ERR_INVALID_ARGUMENT;
            }
            if (error != nullptr && cap > 0 && error[0] != '\0') {
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
    }
    return NX_STATUS_OK;
}

struct closure_builder {
    const nx_unit_registry *registry;
    const nx_unit *members[NX_GRAPH_MAX_DEPS];
    bool required_flag[NX_GRAPH_MAX_DEPS];
    unsigned member_count;
    bool overflow;

    int member_index(const char *name) const
    {
        for (unsigned i = 0; i < member_count; ++i) {
            if (std::strcmp(name, members[i]->definition.name) == 0) {
                return (int)i;
            }
        }
        return -1;
    }

    void add(const char *name, bool is_required)
    {
        if (overflow || name[0] == '\0') {
            return;
        }
        const int existing = member_index(name);
        if (existing >= 0) {
            if (!is_required || required_flag[static_cast<unsigned>(existing)]) {
                return;
            }
            required_flag[static_cast<unsigned>(existing)] = true;
            const auto &definition = members[static_cast<unsigned>(existing)]->definition;
            for (int i = 0; i < definition.requires_count; ++i) {
                add(definition.requires_names[i], true);
            }
            for (int i = 0; i < definition.wants_count; ++i) {
                add(definition.wants[i], false);
            }
            return;
        }
        if (member_count >= NX_GRAPH_MAX_DEPS) {
            overflow = true;
            return;
        }
        const nx_unit *target = find_unit(registry, name);
        if (target == nullptr) {
            return;
        }
        members[member_count] = target;
        required_flag[member_count] = is_required;
        ++member_count;
        for (int i = 0; i < target->definition.requires_count; ++i) {
            add(target->definition.requires_names[i], is_required);
        }
        for (int i = 0; i < target->definition.wants_count; ++i) {
            add(target->definition.wants[i], false);
        }
    }
};

}

nx_status nx_graph_validate(const nx_unit_registry *registry, char *error, size_t error_cap)
{
    if (registry == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!registry_shape_valid(registry)) {
        return fail(error, error_cap, "Unit definition dependency count exceeds capacity");
    }
    if (error != nullptr && error_cap > 0) {
        error[0] = '\0';
    }
    return validate_cycles(registry, error, error_cap);
}

nx_status nx_graph_order_deps(const nx_unit_registry *registry, const nx_unit *unit,
                              const char *ordered[NX_GRAPH_MAX_DEPS],
                              bool required[NX_GRAPH_MAX_DEPS], unsigned *count,
                              char *error, size_t error_cap)
{
    if (registry == nullptr || unit == nullptr || ordered == nullptr ||
        required == nullptr || count == nullptr || error == nullptr ||
        error_cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!registry_shape_valid(registry)) {
        return fail(error, error_cap, "Unit definition dependency count exceeds capacity");
    }
    if (!dependency_count_valid(unit->definition.requires_count) ||
        !dependency_count_valid(unit->definition.wants_count) ||
        !dependency_count_valid(unit->definition.before_count) ||
        !dependency_count_valid(unit->definition.after_count)) {
        return fail(error, error_cap, "Unit definition dependency count exceeds capacity");
    }
    error[0] = '\0';
    *count = 0;

    closure_builder builder{};
    builder.registry = registry;
    for (int i = 0; i < unit->definition.requires_count; ++i) {
        builder.add(unit->definition.requires_names[i], true);
    }
    for (int i = 0; i < unit->definition.wants_count; ++i) {
        builder.add(unit->definition.wants[i], false);
    }
    if (builder.overflow) {
        *count = 0;
        return fail(error, error_cap, "Dependency closure exceeds capacity");
    }

    const unsigned n = builder.member_count;
    unsigned edges[NX_GRAPH_MAX_DEPS][NX_GRAPH_MAX_DEPS] = {};
    unsigned edge_count[NX_GRAPH_MAX_DEPS] = {};
    bool linked[NX_GRAPH_MAX_DEPS][NX_GRAPH_MAX_DEPS] = {};
    unsigned indegree[NX_GRAPH_MAX_DEPS] = {};

    auto add_edge = [&](unsigned from, unsigned to) {
        if (from >= n || to >= n || from == to || linked[from][to]) {
            return;
        }
        linked[from][to] = true;
        edges[from][edge_count[from]] = to;
        ++edge_count[from];
        indegree[to] += 1;
    };

    for (unsigned i = 0; i < n; ++i) {
        const auto &definition = builder.members[i]->definition;
        for (int d = 0; d < definition.requires_count; ++d) {
            const int dependency = builder.member_index(definition.requires_names[d]);
            if (dependency >= 0) {
                add_edge(static_cast<unsigned>(dependency), i);
            }
        }
        for (int d = 0; d < definition.wants_count; ++d) {
            const int dependency = builder.member_index(definition.wants[d]);
            if (dependency >= 0) {
                add_edge(static_cast<unsigned>(dependency), i);
            }
        }
        for (int b = 0; b < definition.before_count; ++b) {
            const int before = builder.member_index(definition.before[b]);
            if (before >= 0) {
                add_edge(i, static_cast<unsigned>(before));
            }
        }
        for (int a = 0; a < definition.after_count; ++a) {
            const int after = builder.member_index(definition.after[a]);
            if (after >= 0) {
                add_edge(static_cast<unsigned>(after), i);
            }
        }
    }

    unsigned ready[NX_GRAPH_MAX_DEPS];
    unsigned ready_count = 0;
    auto insert_ready = [&](unsigned value) {
        unsigned position = ready_count;
        while (position > 0 &&
               std::strcmp(builder.members[ready[position - 1]]->definition.name,
                           builder.members[value]->definition.name) > 0) {
            ready[position] = ready[position - 1];
            --position;
        }
        ready[position] = value;
        ++ready_count;
    };
    for (unsigned i = 0; i < n; ++i) {
        if (indegree[i] == 0) {
            insert_ready(i);
        }
    }

    unsigned visited[NX_GRAPH_MAX_DEPS];
    unsigned visited_count = 0;
    while (ready_count > 0) {
        const unsigned current = ready[0];
        --ready_count;
        for (unsigned i = 0; i < ready_count; ++i) {
            ready[i] = ready[i + 1];
        }
        visited[visited_count++] = current;
        for (unsigned e = 0; e < edge_count[current]; ++e) {
            const unsigned next = edges[current][e];
            if (indegree[next] > 0) {
                indegree[next] -= 1;
            }
            if (indegree[next] == 0) {
                insert_ready(next);
            }
        }
    }

    if (visited_count != n) {
        char stuck[NX_UNIT_MAX * (NX_UNIT_NAME_MAX + 2)];
        size_t used = 0;
        stuck[0] = '\0';
        append_text(stuck, sizeof(stuck), &used, "Ordering is cyclic among dependencies: ");
        for (unsigned i = 0; i < n; ++i) {
            if (indegree[i] > 0) {
                append_text(stuck, sizeof(stuck), &used, builder.members[i]->definition.name);
                append_text(stuck, sizeof(stuck), &used, " ");
            }
        }
        return fail(error, error_cap, stuck);
    }

    for (unsigned i = 0; i < n; ++i) {
        const unsigned index = visited[i];
        ordered[i] = builder.members[index]->definition.name;
        required[i] = builder.required_flag[index];
    }
    *count = n;
    return NX_STATUS_OK;
}
