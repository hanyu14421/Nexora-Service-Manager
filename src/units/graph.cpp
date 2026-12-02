#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <nx/graph.h>

namespace {

const nx_unit *find_unit(const nx_unit_registry *registry, const std::string &name)
{
    for (unsigned i = 0; i < registry->count; ++i) {
        if (name == registry->units[i].definition.name) {
            return &registry->units[i];
        }
    }
    return nullptr;
}

nx_status fail(char *error, size_t cap, const std::string &message)
{
    if (error != nullptr && cap > 0) {
        const size_t limit = message.size() < cap - 1 ? message.size() : cap - 1;
        std::copy_n(message.begin(), limit, error);
        error[limit] = '\0';
    }
    return NX_ERR_INVALID_ARGUMENT;
}

nx_status validate_cycles(const nx_unit_registry *registry, char *error, size_t cap)
{
    std::vector<char> color(registry->count, 0);
    std::vector<std::string> stack;

    std::function<bool(unsigned)> visit = [&](unsigned index) {
        color[index] = 1;
        stack.push_back(registry->units[index].definition.name);
        const auto &definition = registry->units[index].definition;
        for (int i = 0; i < definition.requires_count; ++i) {
            const std::string dep = definition.requires_names[i];
            const nx_unit *target = find_unit(registry, dep);
            if (target == nullptr) {
                stack.pop_back();
                color[index] = 2;
                return false;
            }
            const unsigned target_index =
                static_cast<unsigned>(target - registry->units);
            if (color[target_index] == 1) {
                std::string cycle;
                auto it = std::find(stack.begin(), stack.end(), dep);
                for (; it != stack.end(); ++it) {
                    cycle += *it + " -> ";
                }
                cycle += dep;
                stack.pop_back();
                color[index] = 2;
                fail(error, cap, "Requires cycle: " + cycle);
                return true;
            }
            if (color[target_index] == 0 && visit(target_index)) {
                stack.pop_back();
                color[index] = 2;
                return true;
            }
        }
        stack.pop_back();
        color[index] = 2;
        return false;
    };

    for (unsigned i = 0; i < registry->count; ++i) {
        if (color[i] == 0) {
            if (visit(i)) {
                return NX_ERR_INVALID_ARGUMENT;
            }
            if (error != nullptr && error[0] != '\0') {
                return NX_ERR_INVALID_ARGUMENT;
            }
        }
    }
    return NX_STATUS_OK;
}

}

nx_status nx_graph_validate(const nx_unit_registry *registry, char *error, size_t error_cap)
{
    if (registry == nullptr) {
        return NX_ERR_INVALID_ARGUMENT;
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
        required == nullptr || count == nullptr || error_cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    error[0] = '\0';
    *count = 0;

    std::vector<const nx_unit *> members;
    std::vector<bool> required_flag;

    auto add = [&](const std::string &name, bool is_required) {
        if (name.empty() || members.size() >= NX_GRAPH_MAX_DEPS) {
            return;
        }
        for (const nx_unit *member : members) {
            if (name == member->definition.name) {
                return;
            }
        }
        const nx_unit *target = find_unit(registry, name);
        if (target == nullptr) {
            return;
        }
        members.push_back(target);
        required_flag.push_back(is_required);
    };

    for (int i = 0; i < unit->definition.requires_count; ++i) {
        add(unit->definition.requires_names[i], true);
    }
    for (int i = 0; i < unit->definition.wants_count; ++i) {
        add(unit->definition.wants[i], false);
    }

    const unsigned n = static_cast<unsigned>(members.size());
    std::vector<std::vector<unsigned>> edges(n);
    std::vector<unsigned> indegree(n, 0);

    for (unsigned i = 0; i < n; ++i) {
        const auto &definition = members[i]->definition;
        for (int b = 0; b < definition.before_count; ++b) {
            const std::string before = definition.before[b];
            for (unsigned j = 0; j < n; ++j) {
                if (j != i && before == members[j]->definition.name) {
                    edges[i].push_back(j);
                    indegree[j] += 1;
                    break;
                }
            }
        }
        for (int a = 0; a < definition.after_count; ++a) {
            const std::string after = definition.after[a];
            for (unsigned j = 0; j < n; ++j) {
                if (j != i && after == members[j]->definition.name) {
                    edges[j].push_back(i);
                    indegree[i] += 1;
                    break;
                }
            }
        }
    }

    std::vector<unsigned> ready;
    for (unsigned i = 0; i < n; ++i) {
        if (indegree[i] == 0) {
            ready.push_back(i);
        }
    }
    std::sort(ready.begin(), ready.end(), [&](unsigned left, unsigned right) {
        return std::string_view(members[left]->definition.name) <
               std::string_view(members[right]->definition.name);
    });

    std::vector<unsigned> visited;
    while (!ready.empty()) {
        const unsigned current = ready.front();
        ready.erase(ready.begin());
        visited.push_back(current);
        for (unsigned next : edges[current]) {
            if (indegree[next] > 0) {
                indegree[next] -= 1;
            }
            if (indegree[next] == 0) {
                ready.push_back(next);
            }
        }
    }

    if (visited.size() != n) {
        std::string stuck;
        for (unsigned i = 0; i < n; ++i) {
            if (indegree[i] > 0) {
                stuck += std::string(members[i]->definition.name) + " ";
            }
        }
        return fail(error, error_cap, "Ordering is cyclic among dependencies: " + stuck);
    }

    for (unsigned i = 0; i < n; ++i) {
        const unsigned index = visited[i];
        ordered[i] = members[index]->definition.name;
        required[i] = required_flag[index];
    }
    *count = n;
    return NX_STATUS_OK;
}
