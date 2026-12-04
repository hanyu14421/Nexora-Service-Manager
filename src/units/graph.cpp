#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string_view>

#include <nx/graph.h>

namespace {

constexpr std::size_t kMaxUnits = NX_UNIT_MAX;
constexpr std::size_t kMaxDeps = NX_GRAPH_MAX_DEPS;

std::optional<unsigned> find_unit_index(const nx_unit_registry *registry,
                                        std::string_view name)
{
    for (std::size_t i = 0; i < registry->count; ++i) {
        if (name == std::string_view{registry->units[i].definition.name}) {
            return static_cast<unsigned>(i);
        }
    }
    return std::nullopt;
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

void append_text(char *buffer, std::size_t cap, std::size_t *used, const char *text)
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

bool names_terminated(const char names[][NX_UNIT_NAME_MAX], int count)
{
    for (int i = 0; i < count; ++i) {
        if (std::memchr(names[i], '\0', NX_UNIT_NAME_MAX) == nullptr) {
            return false;
        }
    }
    return true;
}

bool definition_names_valid(const nx_unit_definition &definition)
{
    if (std::memchr(definition.name, '\0', NX_UNIT_NAME_MAX) == nullptr) {
        return false;
    }
    return names_terminated(definition.requires_names, definition.requires_count) &&
           names_terminated(definition.wants, definition.wants_count) &&
           names_terminated(definition.before, definition.before_count) &&
           names_terminated(definition.after, definition.after_count);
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
            !dependency_count_valid(definition.after_count) ||
            !definition_names_valid(definition)) {
            return false;
        }
    }
    return true;
}

struct cycle_validator {
    const nx_unit_registry *registry = nullptr;
    std::array<unsigned char, kMaxUnits> color{};
    std::array<unsigned, kMaxUnits> stack{};
    std::size_t depth = 0;
    char *error = nullptr;
    std::size_t cap = 0;

    bool visit(unsigned index)
    {
        color[index] = 1;
        stack[depth++] = index;
        const auto &definition = registry->units[index].definition;
        for (int i = 0; i < definition.requires_count; ++i) {
            const std::string_view dep{definition.requires_names[i]};
            const auto target_index = find_unit_index(registry, dep);
            if (!target_index) {
                --depth;
                color[index] = 2;
                return false;
            }
            if (color[*target_index] == 1) {
                std::size_t first = 0;
                while (first < depth &&
                       std::string_view{registry->units[stack[first]].definition.name} != dep) {
                    ++first;
                }
                char cycle[kMaxUnits * (NX_UNIT_NAME_MAX + 6)];
                std::size_t used = 0;
                cycle[0] = '\0';
                append_text(cycle, sizeof(cycle), &used, "Requires cycle: ");
                for (std::size_t k = first; k < depth; ++k) {
                    append_text(cycle, sizeof(cycle), &used,
                                registry->units[stack[k]].definition.name);
                    append_text(cycle, sizeof(cycle), &used, " -> ");
                }
                append_text(cycle, sizeof(cycle), &used, dep.data());
                --depth;
                color[index] = 2;
                fail(error, cap, cycle);
                return true;
            }
            if (color[*target_index] == 0 && visit(*target_index)) {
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

nx_status validate_cycles(const nx_unit_registry *registry, char *error, std::size_t cap)
{
    if (registry->count > kMaxUnits) {
        return fail(error, cap, "Unit registry exceeds capacity");
    }
    cycle_validator validator{};
    validator.registry = registry;
    validator.error = error;
    validator.cap = cap;
    for (std::size_t i = 0; i < registry->count; ++i) {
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
    const nx_unit_registry *registry = nullptr;
    std::array<const nx_unit *, kMaxDeps> members{};
    std::array<bool, kMaxDeps> required_flag{};
    std::size_t member_count = 0;
    bool overflow = false;

    std::optional<std::size_t> member_index(std::string_view name) const
    {
        for (std::size_t i = 0; i < member_count; ++i) {
            if (name == std::string_view{members[i]->definition.name}) {
                return i;
            }
        }
        return std::nullopt;
    }

    void add(std::string_view name, bool is_required)
    {
        if (overflow || name.empty()) {
            return;
        }
        const auto existing = member_index(name);
        if (existing) {
            if (!is_required || required_flag[*existing]) {
                return;
            }
            required_flag[*existing] = true;
            const auto &definition = members[*existing]->definition;
            for (int i = 0; i < definition.requires_count; ++i) {
                add(definition.requires_names[i], true);
            }
            for (int i = 0; i < definition.wants_count; ++i) {
                add(definition.wants[i], false);
            }
            return;
        }
        if (member_count >= kMaxDeps) {
            overflow = true;
            return;
        }
        const auto target_index = find_unit_index(registry, name);
        if (!target_index) {
            return;
        }
        const nx_unit *target = &registry->units[*target_index];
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
        return fail(error, error_cap, "Unit definition is malformed");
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
        return fail(error, error_cap, "Unit definition is malformed");
    }
    if (!dependency_count_valid(unit->definition.requires_count) ||
        !dependency_count_valid(unit->definition.wants_count) ||
        !dependency_count_valid(unit->definition.before_count) ||
        !dependency_count_valid(unit->definition.after_count) ||
        !definition_names_valid(unit->definition)) {
        return fail(error, error_cap, "Unit definition is malformed");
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

    const std::size_t n = builder.member_count;
    std::array<std::array<unsigned, kMaxDeps>, kMaxDeps> edges{};
    std::array<unsigned, kMaxDeps> edge_count{};
    std::array<std::array<bool, kMaxDeps>, kMaxDeps> linked{};
    std::array<unsigned, kMaxDeps> indegree{};

    auto add_edge = [&](std::size_t from, std::size_t to) {
        if (from >= n || to >= n || from == to || linked[from][to]) {
            return;
        }
        linked[from][to] = true;
        edges[from][edge_count[from]++] = static_cast<unsigned>(to);
        indegree[to] += 1;
    };

    for (std::size_t i = 0; i < n; ++i) {
        const auto &definition = builder.members[i]->definition;
        for (int d = 0; d < definition.requires_count; ++d) {
            const auto dependency = builder.member_index(definition.requires_names[d]);
            if (dependency) {
                add_edge(*dependency, i);
            }
        }
        for (int d = 0; d < definition.wants_count; ++d) {
            const auto dependency = builder.member_index(definition.wants[d]);
            if (dependency) {
                add_edge(*dependency, i);
            }
        }
        for (int b = 0; b < definition.before_count; ++b) {
            const auto before = builder.member_index(definition.before[b]);
            if (before) {
                add_edge(i, *before);
            }
        }
        for (int a = 0; a < definition.after_count; ++a) {
            const auto after = builder.member_index(definition.after[a]);
            if (after) {
                add_edge(*after, i);
            }
        }
    }

    std::array<unsigned, kMaxDeps> ready{};
    std::size_t ready_count = 0;
    auto name_of = [&](unsigned index) -> std::string_view {
        return builder.members[index]->definition.name;
    };
    auto insert_ready = [&](unsigned value) {
        const auto position = std::upper_bound(
            ready.begin(), ready.begin() + static_cast<std::ptrdiff_t>(ready_count), value,
            [&](unsigned lhs, unsigned rhs) { return name_of(lhs) < name_of(rhs); });
        std::move_backward(position, ready.begin() + static_cast<std::ptrdiff_t>(ready_count),
                           ready.begin() + static_cast<std::ptrdiff_t>(ready_count + 1));
        *position = value;
        ++ready_count;
    };
    for (std::size_t i = 0; i < n; ++i) {
        if (indegree[i] == 0) {
            insert_ready(static_cast<unsigned>(i));
        }
    }

    std::array<unsigned, kMaxDeps> visited{};
    std::size_t visited_count = 0;
    while (ready_count > 0) {
        const unsigned current = ready[0];
        --ready_count;
        std::move(ready.begin() + 1, ready.begin() + static_cast<std::ptrdiff_t>(ready_count + 1),
                  ready.begin());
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
        char stuck[kMaxUnits * (NX_UNIT_NAME_MAX + 2)];
        std::size_t used = 0;
        stuck[0] = '\0';
        append_text(stuck, sizeof(stuck), &used, "Ordering is cyclic among dependencies: ");
        for (std::size_t i = 0; i < n; ++i) {
            if (indegree[i] > 0) {
                append_text(stuck, sizeof(stuck), &used, builder.members[i]->definition.name);
                append_text(stuck, sizeof(stuck), &used, " ");
            }
        }
        return fail(error, error_cap, stuck);
    }

    for (std::size_t i = 0; i < n; ++i) {
        const unsigned index = visited[i];
        ordered[i] = builder.members[index]->definition.name;
        required[i] = builder.required_flag[index];
    }
    *count = static_cast<unsigned>(n);
    return NX_STATUS_OK;
}
