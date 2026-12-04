#ifndef NX_GRAPH_H
#define NX_GRAPH_H

#include <stdbool.h>
#include <stddef.h>

#include <nx/service.h>
#include <nx/unit.h>

#define NX_GRAPH_MAX_DEPS (2 * NX_UNIT_DEPS_MAX)

#ifdef __cplusplus
extern "C" {
#endif

[[nodiscard]] nx_status nx_graph_validate(const nx_unit_registry *registry, char *error,
                                         size_t error_cap);

[[nodiscard]] nx_status nx_graph_order_deps(const nx_unit_registry *registry,
                                            const nx_unit *unit,
                                            const char *ordered[NX_GRAPH_MAX_DEPS],
                                            bool required[NX_GRAPH_MAX_DEPS],
                                            unsigned *count, char *error, size_t error_cap);

#ifdef __cplusplus
}
#endif

#endif /* NX_GRAPH_H */
