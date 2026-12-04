#ifndef NX_CAPABILITY_H
#define NX_CAPABILITY_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_FEATURE_NONE = 0,
    NX_FEATURE_PARTIAL,
    NX_FEATURE_FULL
} nx_feature_level;

typedef struct {
    bool cgroup_v2;
    bool cgroup_writable;
    bool cgroup_kill;
    bool proc_starttime;
    bool pidfd;
    bool peer_credentials;
    bool notify_abstract;
    const char *notify_dir;
} nx_capabilities;

const nx_capabilities *nx_capabilities_get(void);
const char *nx_capabilities_cgroup_level(void);

#ifdef __cplusplus
}
#endif

#endif
