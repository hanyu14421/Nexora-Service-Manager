#ifndef NX_CONTROL_H
#define NX_CONTROL_H

#include <stddef.h>

#include <nx/ipc.h>
#include <nx/unit.h>

typedef struct {
    nx_unit_registry registry;
} nx_manager_control;

void nx_manager_control_init(nx_manager_control *control);

/* 任何一行非法都拒绝整个 Unit 文件，避免半加载状态。 */
nx_status nx_manager_load_units(nx_manager_control *control, const char *path,
                                char *error, size_t error_cap);

/* 管理请求处理器：唯一的状态变更入口，必须返回终态结果。 */
nx_ipc_response nx_manager_handle_request(const nx_ipc_request *request, void *context);

#endif /* NX_CONTROL_H */
