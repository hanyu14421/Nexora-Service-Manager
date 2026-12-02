#ifndef NX_CONTROL_H
#define NX_CONTROL_H

#include <nx/ipc.h>

typedef struct {
    unsigned units_loaded;
} nx_manager_control;

void nx_manager_control_init(nx_manager_control *control);

/* 管理请求处理器：只在这里提交状态变更，必须返回终态结果。 */
nx_ipc_response nx_manager_handle_request(const nx_ipc_request *request, void *context);

#endif /* NX_CONTROL_H */
