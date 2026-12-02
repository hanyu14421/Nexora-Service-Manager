#ifndef NX_CONTROL_H
#define NX_CONTROL_H

#include <stddef.h>

#include <nx/ipc.h>
#include <nx/unit.h>

typedef struct {
    nx_unit_registry registry;
} nx_manager_control;

void nx_manager_control_init(nx_manager_control *control);

/* 周期性推进：运行中进程退出检测、自动重启排程，不阻塞、不发 IPC。 */
void nx_manager_tick(nx_manager_control *control);

/* 收尾：关闭 notify 套接字等服务端资源（不改变服务状态）。 */
void nx_manager_shutdown(nx_manager_control *control);

/* Unit 源整体加载：目录/单文件均原子，失败则 Manager 不进入服务循环。 */
nx_status nx_manager_load_units(nx_manager_control *control, const char *path,
                                char *error, size_t error_cap);

/* 生命周期编排（唯一的状态变更入口，含依赖顺序与停止传播）：
 * Requires 失败即启动失败，Wants 失败不阻塞；After 只影响同批依赖的启动顺序。 */
nx_status nx_manager_start_unit(nx_manager_control *control, nx_unit *unit);
nx_status nx_manager_stop_unit(nx_manager_control *control, nx_unit *unit);
nx_status nx_manager_restart_unit(nx_manager_control *control, nx_unit *unit);
nx_status nx_manager_reload_unit(nx_manager_control *control, nx_unit *unit);

/* 资源账本精简版：仅当不再持有活进程时才允许宣告清理完成。 */
nx_status nx_manager_cleanup_if_idle(nx_unit *unit);

/* 管理请求处理器：唯一的状态变更入口，必须返回终态结果。 */
nx_ipc_response nx_manager_handle_request(const nx_ipc_request *request, void *context);

#endif /* NX_CONTROL_H */
