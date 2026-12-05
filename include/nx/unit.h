#ifndef NX_UNIT_H
#define NX_UNIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nx/instance.h>
#include <nx/service.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX_UNIT_MAX 16
#define NX_UNIT_NAME_MAX 64
#define NX_UNIT_DESC_MAX 96
#define NX_UNIT_ARGV_MAX 8
#define NX_UNIT_ARG_MAX 128
#define NX_UNIT_LINE_MAX 512
#define NX_UNIT_ENV_MAX 32
#define NX_UNIT_DEPS_MAX 4
#define NX_UNIT_ENVFILE_MAX 4
#define NX_UNIT_SUCCESS_EXIT_MAX 8
#define NX_UNIT_DEFAULT_START_LIMIT_BURST 5
#define NX_UNIT_DEFAULT_START_LIMIT_INTERVAL_MS 10000

typedef enum {
    NX_RESTART_NONE = 0,
    NX_RESTART_ON_FAILURE,
    NX_RESTART_ALWAYS
} nx_restart_policy;

typedef struct {
    char args[NX_UNIT_ARGV_MAX][NX_UNIT_ARG_MAX];
    const char *argv[NX_UNIT_ARGV_MAX + 1];
    int argc;
} nx_unit_command;

typedef struct {
    char name[NX_UNIT_NAME_MAX];
    char description[NX_UNIT_DESC_MAX];
    char working_dir[NX_UNIT_ARG_MAX];
    char environment_files[NX_UNIT_ENVFILE_MAX][NX_UNIT_ARG_MAX];
    int environment_file_count;
    char user[NX_UNIT_NAME_MAX];
    char group[NX_UNIT_NAME_MAX];
    int target_uid;
    int target_gid;

    nx_service_type type;
    bool remain_after_exit;
    char pid_file[NX_UNIT_ARG_MAX];
    int ready_timeout_ms;
    int stop_timeout_ms;
    int kill_signal;
    nx_kill_mode kill_mode;
    nx_restart_policy restart_policy;
    int success_exit_codes[NX_UNIT_SUCCESS_EXIT_MAX];
    int success_exit_code_count;
    int restart_delay_ms;
    int start_limit_burst;
    int start_limit_interval_ms;

    nx_unit_command exec_start;
    nx_unit_command exec_start_pre[NX_UNIT_EXEC_PRE_MAX];
    int exec_start_pre_count;
    nx_unit_command exec_start_post;
    nx_unit_command exec_stop;
    nx_unit_command exec_stop_post;
    nx_unit_command exec_reload;

    char env[NX_UNIT_ENV_MAX][NX_UNIT_ARG_MAX];
    const char *envp[NX_UNIT_ENV_MAX + 1];
    int envc;

    char after[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    char before[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    char requires_names[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    char wants[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    int after_count;
    int before_count;
    int requires_count;
    int wants_count;

    /* Append-only ABI extension: reload budget for ExecReload. */
    int reload_timeout_ms;
    /* PartOf: stop/restart propagation only; it never starts this unit. */
    char part_of[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    int part_of_count;
    /* Append-only ABI extension: BindsTo is a hard Requires edge whose
     * runtime failure also tears down the dependent. It is mirrored into
     * requires_names so graph/stop ordering stays single-sourced. */
    char binds_to[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    int binds_to_count;
    /* A .target has no process. Its [Target] section groups member units. */
    bool is_target;
    /* Append-only ABI extension: declarative membership into targets. The
     * member owns the edge; the loader flips it into target Wants/Requires. */
    char join_want[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    char join_require[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    int join_want_count;
    int join_require_count;
} nx_unit_definition;

typedef struct {
    nx_unit_definition definition;
    nx_service service;
    nx_service_instance instance;
    nx_spawn_config start_cfg;
    nx_spawn_config pre_cfg[NX_UNIT_EXEC_PRE_MAX];
    nx_spawn_config post_cfg;
    nx_spawn_config stop_cfg;
    nx_spawn_config stop_post_cfg;
    const char *start_envp[NX_UNIT_ENV_MAX + 2];
    char notify_env[NX_UNIT_ARG_MAX];
    bool start_intent;
    bool stop_intent;
    bool restart_intent;
    /* After a dependency restart, a dependent waits until that dependency
     * actually reached a new generation. */
    char reconnect_after[NX_UNIT_NAME_MAX];
    uint64_t reconnect_generation;
    /* Names of Wants dependencies that failed for the current start closure.
     * Best-effort dependencies never block the start, but the degradation is
     * reported through `status`/`inspect` instead of remaining stderr-only. */
    char wants_failed[NX_UNIT_DEPS_MAX * (NX_UNIT_NAME_MAX + 1)];
    unsigned auto_restarts;
    uint64_t restart_at_ms;
    uint64_t run_since_ms;
    uint64_t limit_window_start_ms;
    char cgroup_path[NX_UNIT_ARG_MAX];
    char degrade[64];
    bool cgroup_attached;
    char notify_path[NX_UNIT_ARG_MAX];
    int notify_fd;
} nx_unit;

typedef struct {
    nx_unit units[NX_UNIT_MAX];
    unsigned count;
} nx_unit_registry;

void nx_unit_registry_init(nx_unit_registry *registry);

nx_status nx_unit_registry_add(nx_unit_registry *registry, const nx_unit_definition *definition,
                               char *error, size_t error_cap);

nx_status nx_unit_registry_merge(nx_unit_registry *dst, const nx_unit_registry *src,
                                 char *error, size_t error_cap);

void nx_unit_definition_rebind(nx_unit_definition *definition);

nx_status nx_unit_definition_set_command(nx_unit_command *command, const char *text,
                                        char *error, size_t error_cap);

nx_status nx_unit_registry_add_line(nx_unit_registry *registry, const char *line,
                                    char *error, size_t error_cap);

nx_unit *nx_unit_find(nx_unit_registry *registry, const char *name);

nx_status nx_unit_registry_validate_deps(nx_unit_registry *registry,
                                         char *error, size_t error_cap);

void nx_unit_supervise(nx_unit_registry *registry, nx_unit *unit, uint64_t now_ms);

nx_status nx_unit_parse_service_file(nx_unit_registry *registry, const char *path,
                                    char *error, size_t error_cap);

nx_status nx_unit_load_path(nx_unit_registry *registry, const char *path,
                            char *error, size_t error_cap);

nx_status nx_unit_load_file(nx_unit_registry *registry, const char *path,
                           char *error, size_t error_cap);

#ifdef __cplusplus
}
#endif

#endif
