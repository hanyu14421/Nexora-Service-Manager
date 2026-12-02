#ifndef NX_CONTROL_H
#define NX_CONTROL_H

#include <stddef.h>

#include <nx/ipc.h>
#include <nx/unit.h>

typedef struct {
    nx_unit_registry registry;
} nx_manager_control;

void nx_manager_control_init(nx_manager_control *control);

/* 周期性推进：自动重启排程等，不阻塞、不发 IPC。 */
void nx_manager_tick(nx_manager_control *control);

/* Unit 源整体加载：目录/单文件均原子，失败则 Manager 不进入服务循环。 */
nx_status nx_manager_load_units(nx_manager_control *control, const char *path,
                                char *error, size_t error_cap);

/* 管理请求处理器：唯一的状态变更入口，必须返回终态结果。 */
nx_ipc_response nx_manager_handle_request(const nx_ipc_request *request, void *context);

#endif /* NX_CONTROL_H */
