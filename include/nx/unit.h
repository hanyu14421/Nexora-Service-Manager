#ifndef NX_UNIT_H
#define NX_UNIT_H

/* Unit 注册表：持有单元定义、状态机和实例。
 * 仲裁规则：同一 Unit 同一时刻只有一个改变生命周期的操作在飞；
 * 重复 START/STOP 走幂等路径，冲突请求返回 BUSY。
 *
 * Unit 源支持两种形式（同一目录可混合）：
 *   - systemd 风格 `*.service`（[Unit]/[Service]，严格键集，未知键直接拒绝）
 *   - 临时单行 `name=/abs/path [args...]`（仅作兼容与早期调试）
 * 加载是原子的：目录内任一文件非法则整个目录拒绝，不留下半加载状态。 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nx/instance.h>
#include <nx/service.h>

#define NX_UNIT_MAX 16
#define NX_UNIT_NAME_MAX 64
#define NX_UNIT_DESC_MAX 96
#define NX_UNIT_ARGV_MAX 8
#define NX_UNIT_ARG_MAX 128
#define NX_UNIT_LINE_MAX 512
#define NX_UNIT_ENV_MAX 8
#define NX_UNIT_DEPS_MAX 4
#define NX_UNIT_MAX_AUTO_RESTARTS 5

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
    char working_dir[NX_UNIT_ARG_MAX]; /* 空串表示不改变工作目录 */

    nx_service_type type;
    bool remain_after_exit;        /* 仅 oneshot 有效 */
    char pid_file[NX_UNIT_ARG_MAX]; /* 仅 forking 需要 */
    int ready_timeout_ms;          /* <=0 表示不等待（simple/exec 立即就绪） */
    int stop_timeout_ms;           /* TERM 到 KILL 的宽限期，必须 >0 */
    nx_restart_policy restart_policy;
    int restart_delay_ms;

    nx_unit_command exec_start;
    nx_unit_command exec_start_pre;
    nx_unit_command exec_start_post;
    nx_unit_command exec_stop;
    nx_unit_command exec_reload;

    char env[NX_UNIT_ENV_MAX][NX_UNIT_ARG_MAX];
    const char *envp[NX_UNIT_ENV_MAX + 1];
    int envc;

    char after[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    char requires[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    char wants[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    int after_count;
    int requires_count;
    int wants_count;
} nx_unit_definition;

typedef struct {
    nx_unit_definition definition;
    nx_service service;
    nx_service_instance instance;
    bool busy;
    unsigned auto_restarts;   /* 本轮连续自动重启次数，用户显式操作为 0 */
    uint64_t restart_at_ms;   /* 0 表示未排程 */
    uint64_t run_since_ms;    /* 本次成功的启动时刻，用于自动重启计数复位 */
    char notify_path[NX_UNIT_ARG_MAX]; /* notify 套接字路径，空串表示无 */
    int notify_fd;                     /* notify 服务端 fd，-1 表示未建立 */
} nx_unit;

typedef struct {
    nx_unit units[NX_UNIT_MAX];
    unsigned count;
} nx_unit_registry;

void nx_unit_registry_init(nx_unit_registry *registry);

/* 从已解析的 definition 提交一个新 Unit（做名称/重复/命令/超时校验）。 */
nx_status nx_unit_registry_add(nx_unit_registry *registry, const nx_unit_definition *definition,
                               char *error, size_t error_cap);

/* 合并一个暂存注册表（用于目录的原子加载）：失败时目标不变。 */
nx_status nx_unit_registry_merge(nx_unit_registry *dst, const nx_unit_registry *src,
                                 char *error, size_t error_cap);

/* 解析一条命令文本到 command；首个 token 必须是绝对路径。 */
nx_status nx_unit_definition_set_command(nx_unit_command *command, const char *text,
                                        char *error, size_t error_cap);

/* 旧式单行定义 `name=/abs/path [args]`。 */
nx_status nx_unit_registry_add_line(nx_unit_registry *registry, const char *line,
                                    char *error, size_t error_cap);

nx_unit *nx_unit_find(nx_unit_registry *registry, const char *name);

/* 校验依赖引用：被依赖的 Unit 必须存在，且无自引用/重名。 */
nx_status nx_unit_registry_validate_deps(nx_unit_registry *registry,
                                         char *error, size_t error_cap);

/* 自动重启排程与推进：由 Manager 主循环周期性调用。 */
void nx_unit_supervise(nx_unit *unit, uint64_t now_ms);

/* 解析单个 .service 文件（原子：失败不改变 registry）。 */
nx_status nx_unit_parse_service_file(nx_unit_registry *registry, const char *path,
                                    char *error, size_t error_cap);

/* 按路径加载：目录（*.service，原子）、*.service 文件或旧式行文件。 */
nx_status nx_unit_load_path(nx_unit_registry *registry, const char *path,
                            char *error, size_t error_cap);

/* 旧式行文件加载（保留导出供调试）。 */
nx_status nx_unit_load_file(nx_unit_registry *registry, const char *path,
                           char *error, size_t error_cap);

#endif /* NX_UNIT_H */
