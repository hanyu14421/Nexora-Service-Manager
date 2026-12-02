#ifndef NX_INSTANCE_H
#define NX_INSTANCE_H

/* 服务实例：把状态机、操作相位与运行中的进程绑定在一起。
 * 同步驱动：调用时阻塞到本次启动/停止到达终态，不含事件循环。
 * 实例只持有本代次进程身份（pid + starttime），不单凭 PID 数值判断。 */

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
    bool remain_after_exit;                /* 仅 oneshot：成功退出后保持 RUNNING */
    const nx_spawn_config *exec_start;     /* 必需 */
    const nx_spawn_config *exec_start_pre; /* 可选，失败即启动失败 */
    const nx_spawn_config *exec_start_post;/* 可选，失败即启动失败 */
    const nx_spawn_config *exec_stop;      /* 可选，停止时先执行 */
    const char *pid_file;                  /* forking 必需 */
    int notify_fd;                         /* notify 使用，其余传 -1 */
    int ready_timeout_ms;                  /* <=0 表示不等待（simple/exec 立即就绪） */
} nx_start_params;

typedef struct {
    const nx_spawn_config *exec_stop;      /* 可选 */
    int stop_timeout_ms;
} nx_stop_params;

typedef struct {
    nx_service *service;
    nx_operation operation;
    nx_process_handle process;
    uint64_t generation_counter;
    bool has_process;
} nx_service_instance;

void nx_service_instance_init(nx_service_instance *instance, nx_service *service);

/* 同步启动：VALIDATE -> WAIT_DEPS -> PREPARE -> EXEC_START -> WAIT_READY -> START_COMPLETE。
 * 失败时实例状态为 FAILED，并保留失败阶段与错误码。 */
nx_status nx_service_instance_start(nx_service_instance *instance,
                                   const nx_start_params *params);

/* 同步停止：QUIESCE -> EXEC_STOP -> SEND_TERM -> WAIT_EXIT -> SEND_KILL -> REAP -> RELEASE -> STOP_COMPLETE。
 * 无进程实例（oneshot + RemainAfterExit）仍推进相位，但不发信号。 */
nx_status nx_service_instance_stop(nx_service_instance *instance,
                                   const nx_stop_params *params);

/* 非阻塞探测运行中进程是否已退出；已退出则回收并清空 has_process。
 * 返回 true 表示本次探测到退出，result/code 给出原因。 */
bool nx_service_instance_poll_exit(nx_service_instance *instance,
                                   nx_reap_result *result, int32_t *code);

#endif /* NX_INSTANCE_H */
