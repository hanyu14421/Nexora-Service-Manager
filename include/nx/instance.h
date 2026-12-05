#ifndef NX_INSTANCE_H
#define NX_INSTANCE_H

#include <stdbool.h>
#include <stdint.h>

#include <nx/operation.h>
#include <nx/runtime.h>
#include <nx/service.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX_UNIT_EXEC_PRE_MAX 4

typedef enum {
    NX_KILL_CONTROL_GROUP = 0,
    NX_KILL_MIXED,
    NX_KILL_PROCESS,
    NX_KILL_NONE
} nx_kill_mode;

typedef enum {
    NX_SVC_TYPE_SIMPLE = 0,
    NX_SVC_TYPE_EXEC,
    NX_SVC_TYPE_ONESHOT,
    NX_SVC_TYPE_FORKING,
    NX_SVC_TYPE_NOTIFY
} nx_service_type;

typedef struct {
    nx_service_type type;
    bool remain_after_exit;
    const nx_spawn_config *exec_start;
    const nx_spawn_config *exec_start_pre;
    int exec_start_pre_count;
    const nx_spawn_config *exec_start_post;
    const nx_spawn_config *exec_stop;
    const char *pid_file;
    int notify_fd;
    int ready_timeout_ms;
    nx_kill_mode kill_mode;
} nx_start_params;

typedef struct {
    const nx_spawn_config *exec_stop;
    const nx_spawn_config *exec_stop_post;
    int stop_timeout_ms;
    int kill_signal;
    nx_kill_mode kill_mode;
} nx_stop_params;

typedef struct {
    const nx_spawn_config *exec_reload;
    int timeout_ms;
} nx_reload_params;

typedef struct {
    nx_service *service;
    nx_operation operation;
    nx_process_handle process;
    uint64_t generation_counter;
    int pgid;
    /* Nonzero while an exited main process leaves a surviving process group
     * that is still inside its TERM grace window. Cleanup may not SIGKILL the
     * group before this deadline; it runs on the Manager event loop and must
     * never sleep waiting for the group. */
    uint64_t group_kill_deadline_ms;
    nx_kill_mode kill_mode;
    bool has_process;
    nx_start_params start_params;
    nx_stop_params stop_params;
    int job_stage;
    /* Generation that owns the current job. Completions and step transitions
     * may only act while this matches the live operation generation. */
    uint64_t job_generation;
    /* Monotonic identifier for each bound job edge. job_generation is the
     * operation fence; job_id is the observability token that also distinguishes
     * successive reload jobs that deliberately reuse a generation. */
    uint64_t job_counter;
    uint64_t job_id;
    uint64_t job_deadline_ms;
    nx_process_handle hook;
    bool hook_active;
    nx_status job_status;
    int32_t job_code;
    int pre_hook_index;
    nx_reload_params reload_params;
    int reload_result;
} nx_service_instance;

void nx_service_instance_init(nx_service_instance *instance, nx_service *service);

nx_status nx_service_instance_start_begin(nx_service_instance *instance,
                                          const nx_start_params *params);
bool nx_service_instance_start_step(nx_service_instance *instance);
void nx_service_instance_cancel_start(nx_service_instance *instance);
bool nx_service_instance_job_pending(const nx_service_instance *instance);

/* True while an accepted START is executing its ExecStartPost hook. The
 * derived `sub=` view uses this to distinguish start-post from start-pre. */
bool nx_service_instance_start_post_active(const nx_service_instance *instance);

nx_status nx_service_instance_stop_begin(nx_service_instance *instance,
                                         const nx_stop_params *params);
bool nx_service_instance_stop_step(nx_service_instance *instance);

nx_status nx_service_instance_reload_begin(nx_service_instance *instance,
                                           const nx_reload_params *params);
bool nx_service_instance_reload_step(nx_service_instance *instance);

bool nx_service_instance_poll_exit(nx_service_instance *instance,
                                   nx_reap_result *result, int32_t *code);

nx_status nx_service_instance_cleanup_step(nx_service_instance *instance);

/* Collect only the hook, leaving the main process alone. Needed when a
 * reload leaves an orphan hook behind while the service keeps running. */
nx_status nx_service_instance_hook_cleanup_step(nx_service_instance *instance);

/* True while the instance still holds a process, a hook or a process group.
 * Cleanup is the only path allowed to turn this false. */
bool nx_service_instance_owns_resources(const nx_service_instance *instance);

#ifdef __cplusplus
}
#endif

#endif
