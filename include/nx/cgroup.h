#ifndef NX_CGROUP_H
#define NX_CGROUP_H

#include <stdbool.h>
#include <stddef.h>

#include <nx/service.h>

#ifdef __cplusplus
extern "C" {
#endif

bool nx_cgroup_available(void);
nx_status nx_cgroup_create(const char *name, char *path, size_t cap);
nx_status nx_cgroup_attach(const char *path, int pid);
nx_status nx_cgroup_kill(const char *path);
/* Fallback signaling enumerates the complete cgroup.procs snapshot; the
 * Manager may call this once per tick and re-check emptiness asynchronously. */
nx_status nx_cgroup_kill_once(const char *path);
bool nx_cgroup_empty(const char *path);
nx_status nx_cgroup_destroy(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* NX_CGROUP_H */
