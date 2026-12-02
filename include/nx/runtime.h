#ifndef NX_RUNTIME_H
#define NX_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

#include <nx/service.h>

typedef struct {
    const char *const *argv;
    const char *const *envp;
    const char *working_dir;
    bool new_process_group;
    int target_uid;
    int target_gid;
    const char *target_user;
} nx_spawn_config;

typedef struct {
    int pid;
    uint64_t start_ticks;
    uint64_t generation;
} nx_process_handle;

typedef enum {
    NX_REAP_RUNNING = 0,
    NX_REAP_EXITED,
    NX_REAP_SIGNALED
} nx_reap_result;

nx_status nx_runtime_spawn(const nx_spawn_config *cfg, uint64_t generation,
                           nx_process_handle *out, int32_t *child_errno);

bool nx_runtime_is_alive(const nx_process_handle *handle);

nx_status nx_runtime_signal(const nx_process_handle *handle, int sig);

nx_status nx_runtime_reap(const nx_process_handle *handle, nx_reap_result *result, int32_t *exit_code);

nx_status nx_runtime_adopt(int pid, uint64_t generation, nx_process_handle *out);

nx_status nx_runtime_run_sync(const nx_spawn_config *cfg, uint64_t generation,
                              int timeout_ms, int32_t *exit_code);

nx_status nx_runtime_kill_group(int pgid, int sig);
bool nx_runtime_group_alive(int pgid);

nx_status nx_runtime_read_pidfile(const char *path, int *pid);

int nx_notify_open(const char *path);
void nx_notify_close(int fd, const char *path);

bool nx_notify_wait_ready(int fd, int pid, int timeout_ms);
bool nx_notify_poll_ready(int fd, int pid);

#endif
