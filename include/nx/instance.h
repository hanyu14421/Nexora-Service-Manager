#ifndef NX_INSTANCE_H
#define NX_INSTANCE_H

/* 服务实例：把状态机、操作相位和一个运行中的进程绑定在一起。
 * P2 阶段为同步驱动，尚未引入事件循环与资源账本。 */

#include <stdbool.h>
#include <stdint.h>

#include <nx/operation.h>
#include <nx/runtime.h>
#include <nx/service.h>

typedef struct {
    nx_service *service;
    nx_operation operation;
    nx_process_handle process;
    uint64_t generation_counter;
    bool has_process;
} nx_service_instance;

void nx_service_instance_init(nx_service_instance *instance, nx_service *service);

/* 同步启动：VALIDATE -> WAIT_DEPS -> PREPARE -> EXEC_START -> WAIT_READY -> START_COMPLETE。
 * ready_timeout_ms <= 0 表示按 simple 语义在 exec 成功后立即就绪。 */
nx_status nx_service_instance_start(nx_service_instance *instance,
                                   const nx_spawn_config *cfg,
                                   int ready_timeout_ms);

/* 同步停止：QUIESCE -> EXEC_STOP -> SEND_TERM -> WAIT_EXIT -> SEND_KILL -> REAP -> RELEASE -> STOP_COMPLETE。
 * 已退出的服务不会收到 SIGKILL；该相位仍推进但不执行动作。 */
nx_status nx_service_instance_stop(nx_service_instance *instance, int term_timeout_ms);

#endif /* NX_INSTANCE_H */
