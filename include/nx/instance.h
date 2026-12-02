#ifndef NX_INSTANCE_H
#define NX_INSTANCE_H

#include <stdbool.h>
#include <stdint.h>

#include <nx/operation.h>
#include <nx/runtime.h>
#include <nx/service.h>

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
    const nx_spawn_config *exec_start_post;
    const nx_spawn_config *exec_stop;
    const char *pid_file;
    int notify_fd;
    int ready_timeout_ms;
    bool kill_group;
} nx_start_params;

typedef struct {
    const nx_spawn_config *exec_stop;
    int stop_timeout_ms;
    int kill_signal;
} nx_stop_params;

typedef struct {
    nx_service *service;
    nx_operation operation;
    nx_process_handle process;
    uint64_t generation_counter;
    int pgid;
    bool kill_group;
    bool has_process;
} nx_service_instance;

void nx_service_instance_init(nx_service_instance *instance, nx_service *service);

nx_status nx_service_instance_start(nx_service_instance *instance,
                                   const nx_start_params *params);

nx_status nx_service_instance_stop(nx_service_instance *instance,
                                   const nx_stop_params *params);

bool nx_service_instance_poll_exit(nx_service_instance *instance,
                                   nx_reap_result *result, int32_t *code);

#endif
