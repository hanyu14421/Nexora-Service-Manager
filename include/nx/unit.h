#ifndef NX_UNIT_H
#define NX_UNIT_H

/* Unit 注册表（最小实现）：持有单元定义、状态机和实例。
 * 仲裁规则（P3）：同一 Unit 同时只允许一个改变生命周期的操作；
 * 重复 START/STOP 走幂等路径，冲突请求返回 BUSY。
 *
 * 当前 Unit 源是临时适配：一行一个 `name=/abs/path [args...]`，
 * 后续由 systemd 风格 .service 解析替换，不作为长期配置格式。 */

#include <stdbool.h>
#include <stddef.h>

#include <nx/instance.h>
#include <nx/service.h>

#define NX_UNIT_MAX 16
#define NX_UNIT_NAME_MAX 64
#define NX_UNIT_ARGV_MAX 8
#define NX_UNIT_ARG_MAX 128
#define NX_UNIT_LINE_MAX 512

typedef struct {
    char name[NX_UNIT_NAME_MAX];
    char args[NX_UNIT_ARGV_MAX][NX_UNIT_ARG_MAX];
    const char *argv[NX_UNIT_ARGV_MAX + 1];
    int argc;
    int ready_timeout_ms;
    int stop_timeout_ms;
} nx_unit_definition;

typedef struct {
    nx_unit_definition definition;
    nx_service service;
    nx_service_instance instance;
    bool busy;
} nx_unit;

typedef struct {
    nx_unit units[NX_UNIT_MAX];
    unsigned count;
} nx_unit_registry;

void nx_unit_registry_init(nx_unit_registry *registry);

/* 加入一行定义；失败时 error 给出原因，且不改变注册表。 */
nx_status nx_unit_registry_add_line(nx_unit_registry *registry, const char *line,
                                    char *error, size_t error_cap);

nx_unit *nx_unit_find(nx_unit_registry *registry, const char *name);

/* 从文件加载；任何一行非法都整体失败（拒绝部分加载）。 */
nx_status nx_unit_load_file(nx_unit_registry *registry, const char *path,
                           char *error, size_t error_cap);

#endif /* NX_UNIT_H */
